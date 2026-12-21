/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

// The Direct3D 11 renderer (G92). It draws what the Vulkan renderer draws, with the same shader
// compiled to DXBC: one instanced quad per prim, one draw per run, each run's constants in one small
// constant buffer rewritten before its draw. The back buffers are UNORM, as a flip-model swap chain
// requires, and drawn through an sRGB view, so blending is in linear light as with Vulkan's sRGB
// swapchain and the shader does not encode. Nothing is linked: d3d11.dll is loaded at run time
// (G6, G31), and DXGI is reached through the device, so a machine without it gets a reason.

#include "ui_prim_store.h"
#include "ui_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>

#include "shaders/ui_dxbc.h"

namespace vui::ui::detail
{
namespace
{
// Owns one reference to a COM object.
template <typename T>
class com_t
{
public:
  com_t() = default;
  com_t(const com_t &) = delete;
  com_t &operator=(const com_t &) = delete;
  com_t(com_t &&other) noexcept
    : _p(std::exchange(other._p, nullptr))
  {
  }
  com_t &operator=(com_t &&other) noexcept
  {
    if (this != &other)
    {
      reset();
      _p = std::exchange(other._p, nullptr);
    }
    return *this;
  }
  ~com_t()
  {
    reset();
  }
  void reset() noexcept
  {
    if (_p)
      std::exchange(_p, nullptr)->Release();
  }
  // For an out parameter: releases what is held first.
  T **put() noexcept
  {
    reset();
    return &_p;
  }
  [[nodiscard]] T *get() const noexcept
  {
    return _p;
  }
  T *operator->() const noexcept
  {
    return _p;
  }
  explicit operator bool() const noexcept
  {
    return _p != nullptr;
  }
  template <typename U>
  com_t<U> as() const noexcept
  {
    com_t<U> out;
    if (_p)
      _p->QueryInterface(__uuidof(U), reinterpret_cast<void **>(out.put()));
    return out;
  }

private:
  T *_p = nullptr;
};

bool env_flag(const char *name)
{
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || !value)
    return false;
  const bool on = value[0] == '1';
  std::free(value);
  return on;
}

std::string hresult_text(HRESULT hr)
{
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08lx", static_cast<unsigned long>(hr));
  return text;
}

std::string narrow(const wchar_t *wide)
{
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 1)
    return {};
  std::string out(std::size_t(bytes - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), bytes, nullptr, nullptr);
  return out;
}

bool is_lost(HRESULT hr)
{
  return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

// The shader's Push block: what the Vulkan renderer pushes (ui_vulkan.cpp, push_t).
struct push_t
{
  float origin[2];
  float scale[2];
  float target[2];
  float encode_srgb;
  float zoom;
};
static_assert(sizeof(push_t) == 32);

float to_linear(float c)
{
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// d3d11.dll, opened once and never closed, as the Vulkan loader is: freeing it with the last device
// unloads the runtime and the driver while they may still have cleanup to run.
struct api_t
{
  PFN_D3D11_CREATE_DEVICE create_device = nullptr;
  const char *missing = nullptr;
};

const api_t &load_api()
{
  static const api_t api = []
  {
    api_t a;
    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    if (!d3d11)
    {
      a.missing = "d3d11.dll could not be loaded";
      return a;
    }
    a.create_device = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void (*)()>(GetProcAddress(d3d11, "D3D11CreateDevice")));
    if (!a.create_device)
      a.missing = "d3d11.dll has no D3D11CreateDevice";
    return a;
  }();
  return api;
}

// A device and its immediate context, hardware first, then WARP so it also runs where there is no
// GPU driver: a VM, a remote session, CI. VUI_D3D11_WARP=1 asks for WARP only.
struct device_t
{
  com_t<ID3D11Device> device;
  com_t<ID3D11DeviceContext> context;
  com_t<IDXGIFactory2> factory;
  com_t<ID3D11InfoQueue> messages;
  // The lock of a lent device (G107), where the system has one: see locked_t.
  com_t<ID3D11Multithread> lock;
  std::string name;
  bool warp = false;
  // The program's device (G98): only what the renderer made on it is the renderer's to undo.
  bool borrowed = false;

  device_t() = default;
  device_t(const device_t &) = delete;
  device_t &operator=(const device_t &) = delete;

  // What the debug layer said since last asked, to stderr: on its own it only tells a debugger.
  void report_messages() const
  {
    if (!messages)
      return;
    const UINT64 count = messages->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i)
    {
      SIZE_T bytes = 0;
      messages->GetMessage(i, nullptr, &bytes);
      std::vector<std::byte> storage(bytes);
      auto *message = reinterpret_cast<D3D11_MESSAGE *>(storage.data());
      if (SUCCEEDED(messages->GetMessage(i, message, &bytes)) && message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
        std::fprintf(stderr, "d3d11 debug: %.*s\n", int(message->DescriptionByteLength), message->pDescription);
    }
    messages->ClearStoredMessages();
  }

  // The program's device and its immediate context, kept for as long as the renderer lives.
  bool borrow(const d3d11_device_t &shared, std::string &why)
  {
    auto *lent = static_cast<ID3D11Device *>(shared.device);
    if (!lent)
    {
      why = "d3d11_device_t has no device";
      return false;
    }
    if (lent->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
    {
      why = "the program's device is below feature level 11_0";
      return false;
    }
    lent->AddRef();
    *device.put() = lent;
    lent->GetImmediateContext(context.put());
    lock = context.as<ID3D11Multithread>();
    borrowed = true;
    return find_factory(why);
  }

  bool create(std::string &why)
  {
    const api_t &api = load_api();
    if (api.missing)
    {
      why = api.missing;
      return false;
    }
    const auto create_device = api.create_device;
    // The shader is shader model 5.0, which needs 11_0.
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = 0;
    if (env_flag("VUI_D3D11_DEBUG"))
      flags |= D3D11_CREATE_DEVICE_DEBUG;
    std::string tried;
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
    {
      if (type == D3D_DRIVER_TYPE_HARDWARE && env_flag("VUI_D3D11_WARP"))
        continue;
      D3D_FEATURE_LEVEL level{};
      HRESULT hr = create_device(nullptr, type, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, device.put(), &level, context.put());
      // 11.0's runtime does not know 11_1 and refuses the whole list.
      if (hr == E_INVALIDARG)
        hr = create_device(nullptr, type, nullptr, flags, levels + 1, 1, D3D11_SDK_VERSION, device.put(), &level, context.put());
      // VUI_D3D11_DEBUG asks for the debug layer, which is only there with the SDK's tools.
      if (hr == DXGI_ERROR_SDK_COMPONENT_MISSING && (flags & D3D11_CREATE_DEVICE_DEBUG))
      {
        std::fprintf(stderr, "vui: VUI_D3D11_DEBUG: the Direct3D 11 debug layer is not installed\n");
        flags &= ~UINT(D3D11_CREATE_DEVICE_DEBUG);
        hr = create_device(nullptr, type, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, device.put(), &level, context.put());
      }
      if (SUCCEEDED(hr))
      {
        warp = type == D3D_DRIVER_TYPE_WARP;
        break;
      }
      tried += std::string(tried.empty() ? "" : "; ") + (type == D3D_DRIVER_TYPE_WARP ? "warp: " : "hardware: ") + hresult_text(hr);
    }
    if (!device)
    {
      why = "no device at feature level 11_0 (" + tried + ")";
      return false;
    }
    if (flags & D3D11_CREATE_DEVICE_DEBUG)
      messages = device.as<ID3D11InfoQueue>();
    return find_factory(why);
  }

  // DXGI through the device: its adapter, and the factory that made it, which a swap chain must
  // come from.
  bool find_factory(std::string &why)
  {
    auto dxgi = device.as<IDXGIDevice>();
    com_t<IDXGIAdapter> adapter;
    if (!dxgi || FAILED(dxgi->GetAdapter(adapter.put())))
    {
      why = "the device has no DXGI adapter";
      return false;
    }
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(adapter->GetDesc(&desc)))
      name = narrow(desc.Description);
    if (warp)
      name += " (WARP)";
    if (borrowed)
      name += " (the program's device)";
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(factory.put()))))
    {
      why = "DXGI 1.2 is not available";
      return false;
    }
    return true;
  }
};

// What the window and the offscreen image share: the shaders, the state, the atlases, and how a
// display list becomes draws.
// Holds the lock of a lent device that is multithread-protected for as long as it lives (G107). A
// program that draws its texture from another thread does so inside the same lock
// (ID3D11Multithread::Enter), setting its own state each time, and so takes turns with a frame
// instead of having its calls land between a frame's. Whether the device is protected is asked
// each time: the program may turn it on after lending.
class locked_t
{
public:
  explicit locked_t(const device_t &d)
    : _lock(d.lock && d.lock->GetMultithreadProtected() ? d.lock.get() : nullptr)
  {
    if (_lock)
      _lock->Enter();
  }
  locked_t(const locked_t &) = delete;
  locked_t &operator=(const locked_t &) = delete;
  ~locked_t()
  {
    if (_lock)
      _lock->Leave();
  }

private:
  ID3D11Multithread *_lock;
};

class pipeline_t
{
public:
  explicit pipeline_t(device_t &d)
    : _d(d)
  {
  }

  bool create(std::string &why)
  {
    auto *device = _d.device.get();
    if (FAILED(device->CreateVertexShader(shaders::ui_vertex_dxbc, sizeof(shaders::ui_vertex_dxbc), nullptr, _vertex.put())) ||
        FAILED(device->CreatePixelShader(shaders::ui_fragment_dxbc, sizeof(shaders::ui_fragment_dxbc), nullptr, _pixel.put())))
    {
      why = "the DXBC shaders were refused";
      return false;
    }
    // One prim per instance, as ui_vulkan.cpp binds locations 0 to 5; the corner is SV_VertexID.
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
      {"RECT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, x), D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"RADII", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, radii), D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"FILL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, fill), D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"BORDER", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, border_color), D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(prim_t, border_width), D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"KIND", 0, DXGI_FORMAT_R32_UINT, 0, offsetof(prim_t, kind), D3D11_INPUT_PER_INSTANCE_DATA, 1},
    };
    if (FAILED(device->CreateInputLayout(elements, UINT(std::size(elements)), shaders::ui_vertex_dxbc, sizeof(shaders::ui_vertex_dxbc), _layout.put())))
    {
      why = "the instance layout does not match the shader";
      return false;
    }

    // Premultiplied alpha: the shader multiplies, the blender only composites.
    D3D11_BLEND_DESC blend{};
    auto &target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = D3D11_BLEND_ONE;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    // No culling: the shader turns y over for Direct3D, which reverses every triangle's winding.
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    // As the Vulkan renderer's: bilinear, clamping, one level.
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = 0;
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(push_t);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBlendState(&blend, _blend.put())) || FAILED(device->CreateRasterizerState(&raster, _raster.put())) ||
        FAILED(device->CreateSamplerState(&sampler, _sampler.put())) || FAILED(device->CreateBuffer(&constants, nullptr, _push.put())))
    {
      why = "the pipeline state could not be made";
      return false;
    }
    _coverage.format = DXGI_FORMAT_R8_UNORM;
    _images.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    return true;
  }

  // A frame was skipped, so a dirty rectangle went by unseen: upload the whole atlases next time.
  void forget_atlas() noexcept
  {
    _coverage.current = false;
    _images.current = false;
  }

  // The prims the last draw sent to the GPU: those the buffer did not hold (G114).
  [[nodiscard]] std::size_t sent() const noexcept
  {
    return _sent;
  }

  // Draw `list` into `target`, `extent` pixels: the atlases' changes, a clear, then one instanced
  // draw per run with the run's constants written before it. False when the device fails.
  bool draw(ID3D11RenderTargetView *target, extent_t extent, const display_list_t &list)
  {
    const locked_t locked(_d);
    auto *context = _d.context.get();
    _sent = 0;
    if (!upload(_coverage, list.atlas) || !upload(_images, list.images))
      return false;
    const auto &bg = list.background;
    const float clear[4] = {to_linear(bg.r), to_linear(bg.g), to_linear(bg.b), bg.a};
    context->ClearRenderTargetView(target, clear);
    if (list.runs.empty())
      return true;
    const auto *plan = write_prims(list);
    if (!plan)
      return false;

    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(_blend.get(), nullptr, 0xFFFFFFFFu);
    context->OMSetDepthStencilState(nullptr, 0);
    const D3D11_VIEWPORT viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(_raster.get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(_layout.get());
    ID3D11Buffer *buffers[] = {_prims.get()};
    const UINT stride = sizeof(prim_t);
    const UINT offset = 0;
    context->IASetVertexBuffers(0, 1, buffers, &stride, &offset);
    context->VSSetShader(_vertex.get(), nullptr, 0);
    context->PSSetShader(_pixel.get(), nullptr, 0);
    ID3D11Buffer *push_buffer = _push.get();
    context->VSSetConstantBuffers(0, 1, &push_buffer);
    context->PSSetConstantBuffers(0, 1, &push_buffer);
    ID3D11ShaderResourceView *views[] = {_coverage.view.get(), _images.view.get()};
    context->VSSetShaderResources(0, 2, views);
    context->PSSetShaderResources(0, 2, views);
    ID3D11SamplerState *sampler = _sampler.get();
    context->PSSetSamplers(0, 1, &sampler);

    push_t push{};
    push.scale[0] = list.logical.width > 0 ? float(extent.width) / float(list.logical.width) : list.scale;
    push.scale[1] = list.logical.height > 0 ? float(extent.height) / float(list.logical.height) : list.scale;
    push.target[0] = float(extent.width);
    push.target[1] = float(extent.height);
    push.encode_srgb = 0.0f;
    for (std::size_t i = 0; i < list.runs.size(); ++i)
    {
      const auto &run = list.runs[i];
      // Where the run's prims are in the buffer; nowhere for an empty run.
      const std::uint32_t first = plan->firsts[i];
      // A clipping box's cut, in pixels and inside the framebuffer (G50).
      const float x0 = std::clamp(std::floor(run.clip[0] * push.scale[0]), 0.0f, float(extent.width));
      const float y0 = std::clamp(std::floor(run.clip[1] * push.scale[1]), 0.0f, float(extent.height));
      const float x1 = std::clamp(std::ceil(run.clip[2] * push.scale[0]), 0.0f, float(extent.width));
      const float y1 = std::clamp(std::ceil(run.clip[3] * push.scale[1]), 0.0f, float(extent.height));
      if (x1 <= x0 || y1 <= y0 || first == prim_store_t::not_drawn)
        continue;
      // A texture of the program's own takes the image atlas's place for its draw (G107). One that
      // is not this device's to read is not drawn.
      ID3D11ShaderResourceView *shown = run.texture != 0 ? program_view(list, run) : nullptr;
      if (run.texture != 0 && !shown)
        continue;
      const D3D11_RECT cut{LONG(x0), LONG(y0), LONG(x1), LONG(y1)};
      context->RSSetScissorRects(1, &cut);
      push.origin[0] = run.x;
      push.origin[1] = run.y;
      push.zoom = run.scale;
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (FAILED(context->Map(_push.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
      std::memcpy(mapped.pData, &push, sizeof(push));
      context->Unmap(_push.get(), 0);
      if (shown)
        context->PSSetShaderResources(1, 1, &shown);
      context->DrawInstanced(6, run.count, 0, first);
      // The atlas back at once: the program's texture is then bound nowhere, so the program can
      // draw into it again without Direct3D first taking it out of a slot.
      if (shown)
        context->PSSetShaderResources(1, 1, &views[1]);
    }
    // The target is let go of, so a swap chain can resize its buffers.
    context->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
  }

private:
  // The view a texture run shows, or nullptr when it is not this renderer's to draw: one made for
  // another API, or on another device, which Direct3D would refuse to bind.
  [[nodiscard]] ID3D11ShaderResourceView *program_view(const display_list_t &list, const run_t &run) const
  {
    if (run.texture == 0 || run.texture > list.textures.size())
      return nullptr;
    const auto &texture = list.textures[run.texture - 1];
    if (texture.api != render_api_t::d3d11 || !texture.handle)
      return nullptr;
    auto *view = static_cast<ID3D11ShaderResourceView *>(texture.handle);
    // One object is one IUnknown, whichever of its interfaces was asked for.
    com_t<ID3D11Device> owner;
    view->GetDevice(owner.put());
    return owner.as<IUnknown>().get() == _d.device.as<IUnknown>().get() ? view : nullptr;
  }

  struct texture_t
  {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    com_t<ID3D11Texture2D> texture;
    com_t<ID3D11ShaderResourceView> view;
    extent_t extent;
    // Holds generation `generation` with every dirty rectangle since applied.
    bool current = false;
    std::uint64_t generation = 0;
  };

  // The atlas's texture as `atlas` needs it, made again if it grew, and what changed written in.
  // The context orders the copy after every draw already recorded, so nothing waits here.
  bool upload(texture_t &t, const atlas_view_t &atlas)
  {
    const bool empty = atlas.extent.width <= 0 || atlas.extent.height <= 0 || atlas.pixels.empty();
    const extent_t wanted = empty ? extent_t{1, 1} : atlas.extent;
    bool whole = !t.current || atlas.generation != t.generation;
    if (!t.texture || wanted != t.extent)
    {
      t.view.reset();
      t.texture.reset();
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = UINT(wanted.width);
      desc.Height = UINT(wanted.height);
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = t.format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const std::uint32_t zero = 0;
      const D3D11_SUBRESOURCE_DATA initial{&zero, 4, 0};
      if (FAILED(_d.device->CreateTexture2D(&desc, empty ? &initial : nullptr, t.texture.put())) ||
          FAILED(_d.device->CreateShaderResourceView(t.texture.get(), nullptr, t.view.put())))
        return false;
      t.extent = wanted;
      whole = true;
    }
    t.current = true;
    t.generation = atlas.generation;
    if (empty)
      return true;
    const rect_t region = whole ? rect_t{0, 0, wanted.width, wanted.height} : atlas.dirty;
    if (region.width <= 0 || region.height <= 0)
      return true;
    // Straight from the atlas's own rows: UpdateSubresource takes any row pitch.
    const std::size_t texel = std::size_t(std::max(atlas.bytes_per_texel, 1));
    const std::size_t row = std::size_t(atlas.extent.width) * texel;
    const std::size_t start = std::size_t(region.y) * row + std::size_t(region.x) * texel;
    const D3D11_BOX box{UINT(region.x), UINT(region.y), 0, UINT(region.x + region.width), UINT(region.y + region.height), 1};
    _d.context->UpdateSubresource(t.texture.get(), 0, &box, atlas.pixels.data() + start, UINT(row), 0);
    return true;
  }

  // The instance buffer as `list` needs it (G114): the prims of the chunks it does not hold yet
  // are written into the ranges the store gives them, and the rest are there from the frames
  // before. The context orders a write after every draw already recorded, as it does for an atlas,
  // so a range no later list draws from can be written at once, and nothing waits for a frame to
  // finish. A plan that wants another buffer gets one; the context keeps the last alive for the
  // draws that read it. Null when the device fails.
  const prim_store_t::plan_t *write_prims(const display_list_t &list)
  {
    const auto &plan = _store.plan(list);
    if (plan.fresh || !_prims)
    {
      _prims.reset();
      D3D11_BUFFER_DESC desc{};
      desc.ByteWidth = UINT(std::size_t(plan.capacity) * sizeof(prim_t));
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      if (FAILED(_d.device->CreateBuffer(&desc, nullptr, _prims.put())))
      {
        _store.forget();
        return nullptr;
      }
    }
    for (const auto &write : plan.writes)
    {
      // A buffer's box is in bytes, one row and one slice deep.
      const std::size_t from = std::size_t(write.first) * sizeof(prim_t);
      const D3D11_BOX box{UINT(from), 0, 0, UINT(from + write.prims.size_bytes()), 1, 1};
      _d.context->UpdateSubresource(_prims.get(), 0, &box, write.prims.data(), 0, 0);
    }
    _sent = plan.sent;
    return &plan;
  }

  device_t &_d;
  com_t<ID3D11VertexShader> _vertex;
  com_t<ID3D11PixelShader> _pixel;
  com_t<ID3D11InputLayout> _layout;
  com_t<ID3D11BlendState> _blend;
  com_t<ID3D11RasterizerState> _raster;
  com_t<ID3D11SamplerState> _sampler;
  com_t<ID3D11Buffer> _push;
  com_t<ID3D11Buffer> _prims;
  prim_store_t _store;
  std::size_t _sent = 0;
  texture_t _coverage;
  texture_t _images;
};

// The back buffers' format. A flip-model swap chain may not be sRGB itself, but its buffers may be
// drawn through an sRGB view.
constexpr DXGI_FORMAT buffer_format = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr DXGI_FORMAT view_format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;

// A swap chain larger than any texture cannot be made, and a window across several large monitors
// asks for one: draw at the largest size and let the swap chain stretch it, as Vulkan does.
extent_t clamp_extent(extent_t size)
{
  constexpr int largest = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  return {std::min(size.width, largest), std::min(size.height, largest)};
}

class d3d11_renderer_t final : public renderer_t
{
public:
  d3d11_renderer_t() = default;
  d3d11_renderer_t(const d3d11_renderer_t &) = delete;
  d3d11_renderer_t &operator=(const d3d11_renderer_t &) = delete;
  ~d3d11_renderer_t() override
  {
    // Nothing bound to the context when the swap chain goes; the members then go in reverse,
    // the device last.
    _target.reset();
    if (_d.context)
    {
      const locked_t locked(_d);
      unbind();
    }
  }

  bool open(window_t &window, const std::optional<d3d11_device_t> &shared, std::string &why)
  {
    const auto native = window.native();
    if (native.platform != platform_t::win32 || !native.handle)
    {
      why = "the window has no HWND";
      return false;
    }
    _hwnd = static_cast<HWND>(native.handle);
    if (!(shared ? _d.borrow(*shared, why) : _d.create(why)))
      return false;
    _pipeline = std::make_unique<pipeline_t>(_d);
    if (!_pipeline->create(why))
      return false;
    // One frame queued at most: a frame is shown a refresh after it is drawn, not three. The
    // setting is the whole device's, so on the program's device it is the program's to make.
    if (!_d.borrowed)
    {
      if (auto dxgi = _d.device.as<IDXGIDevice1>())
        dxgi->SetMaximumFrameLatency(1);
    }
    return true;
  }

  // Nothing of the swap chain's left bound. Our own context is cleared whole; the program's keeps
  // what the program bound, less the render targets, which were ours.
  void unbind()
  {
    if (_d.borrowed)
      _d.context->OMSetRenderTargets(0, nullptr, nullptr);
    else
      _d.context->ClearState();
  }

  [[nodiscard]] std::string describe() const override
  {
    return "d3d11: " + _d.name;
  }
  [[nodiscard]] bool keeps_chunks() const noexcept override
  {
    return true;
  }
  [[nodiscard]] std::size_t sent() const noexcept override
  {
    return _pipeline ? _pipeline->sent() : 0;
  }
  [[nodiscard]] std::chrono::nanoseconds presenting() const noexcept override
  {
    return _presenting;
  }
  [[nodiscard]] bool presented() const noexcept override
  {
    return _presented;
  }

  bool render(const display_list_t &list) override
  {
    _presenting = {};
    _presented = false;
    const extent_t wanted = clamp_extent(list.framebuffer);
    if (wanted.width <= 0 || wanted.height <= 0 || IsIconic(_hwnd))
    {
      _pipeline->forget_atlas();
      return true;
    }
    if (!_swapchain)
    {
      if (!create_swapchain(wanted))
        return false;
    }
    else if (wanted != _extent)
    {
      // Every reference to the old buffers goes before they are resized. Inside the program's lock
      // where it has one, as a frame is: unbinding is a change of state like any other.
      {
        const locked_t locked(_d);
        _target.reset();
        unbind();
        _d.context->Flush();
      }
      const HRESULT hr = _swapchain->ResizeBuffers(0, UINT(wanted.width), UINT(wanted.height), DXGI_FORMAT_UNKNOWN, 0);
      if (FAILED(hr))
        return false;
      _extent = wanted;
    }
    if (!_target && !make_target())
      return false;
    if (!_pipeline->draw(_target.get(), _extent, list))
    {
      _pipeline->forget_atlas();
      return false;
    }
    // Queued for the next refresh. With one frame of latency this blocks only while the previous
    // frame has not been shown yet. Occluded is not a failure: the frame is simply not seen.
    const auto presenting = std::chrono::steady_clock::now();
    const HRESULT hr = _swapchain->Present(1, 0);
    _presenting = std::chrono::steady_clock::now() - presenting;
    _d.report_messages();
    if (hr == DXGI_STATUS_OCCLUDED)
      return true;
    if (is_lost(hr) || FAILED(hr))
      return false;
    _presented = true;
    return true;
  }

private:
  bool create_swapchain(extent_t extent)
  {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = UINT(extent.width);
    desc.Height = UINT(extent.height);
    desc.Format = buffer_format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    // An HWND swap chain cannot be translucent; that needs one for composition (G92).
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (FAILED(_d.factory->CreateSwapChainForHwnd(_d.device.get(), _hwnd, &desc, nullptr, nullptr, _swapchain.put())))
      return false;
    // The window layer owns the window: no Alt+Enter, no DXGI watching its messages.
    _d.factory->MakeWindowAssociation(_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    _extent = extent;
    return true;
  }

  bool make_target()
  {
    com_t<ID3D11Texture2D> buffer;
    if (FAILED(_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(buffer.put()))))
      return false;
    D3D11_RENDER_TARGET_VIEW_DESC desc{};
    desc.Format = view_format;
    desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    return SUCCEEDED(_d.device->CreateRenderTargetView(buffer.get(), &desc, _target.put()));
  }

  device_t _d;
  std::unique_ptr<pipeline_t> _pipeline;
  std::chrono::nanoseconds _presenting{0};
  bool _presented = false;
  HWND _hwnd = nullptr;
  com_t<IDXGISwapChain1> _swapchain;
  com_t<ID3D11RenderTargetView> _target;
  extent_t _extent;
};
} // namespace

std::unique_ptr<renderer_t> make_d3d11_renderer(window_t &window, const std::optional<d3d11_device_t> &shared, std::string &why)
{
  auto renderer = std::make_unique<d3d11_renderer_t>();
  if (!renderer->open(window, shared, why))
    return nullptr;
  return renderer;
}

std::optional<offscreen_image_t> render_offscreen_d3d11(std::span<const display_list_t> lists, std::string &why, const d3d11_device_t *shared)
{
  if (lists.empty() || lists.back().framebuffer.width <= 0 || lists.back().framebuffer.height <= 0)
  {
    why = "empty framebuffer";
    return std::nullopt;
  }
  const display_list_t &list = lists.back();
  for (const auto &each : lists)
  {
    if (each.framebuffer != list.framebuffer)
    {
      why = "the lists differ in size";
      return std::nullopt;
    }
  }
  // Refused rather than clamped: the caller compares the image against the size it asked for.
  if (list.framebuffer.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || list.framebuffer.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
  {
    why = "the framebuffer is larger than a texture can be";
    return std::nullopt;
  }
  device_t d;
  if (!(shared ? d.borrow(*shared, why) : d.create(why)))
    return std::nullopt;
  pipeline_t pipeline(d);
  if (!pipeline.create(why))
    return std::nullopt;

  const extent_t extent = list.framebuffer;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = UINT(extent.width);
  desc.Height = UINT(extent.height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  com_t<ID3D11Texture2D> image;
  com_t<ID3D11RenderTargetView> target;
  if (FAILED(d.device->CreateTexture2D(&desc, nullptr, image.put())) || FAILED(d.device->CreateRenderTargetView(image.get(), nullptr, target.put())))
  {
    why = "no memory for the offscreen image";
    return std::nullopt;
  }
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  com_t<ID3D11Texture2D> readback;
  if (FAILED(d.device->CreateTexture2D(&desc, nullptr, readback.put())))
  {
    why = "no memory for the readback image";
    return std::nullopt;
  }
  // In order, each over the last, as a window's frames are.
  for (const auto &each : lists)
  {
    if (!pipeline.draw(target.get(), extent, each))
    {
      why = "drawing failed";
      return std::nullopt;
    }
  }
  d.context->CopyResource(readback.get(), image.get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(d.context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &mapped)))
  {
    why = "the image could not be read back";
    return std::nullopt;
  }
  offscreen_image_t out;
  out.extent = extent;
  out.device = d.name;
  const std::size_t row = std::size_t(extent.width) * 4;
  out.rgba.resize(row * std::size_t(extent.height));
  for (int y = 0; y < extent.height; ++y)
    std::memcpy(out.rgba.data() + std::size_t(y) * row, static_cast<const std::uint8_t *>(mapped.pData) + std::size_t(y) * mapped.RowPitch, row);
  d.context->Unmap(readback.get(), 0);
  d.report_messages();
  return out;
}
} // namespace vui::ui::detail

namespace vui::ui
{
namespace
{
// Whether sampling `format` gives linear light: an sRGB format, which the sampler decodes, or a
// float one, which is taken to hold it. Any other holds what a screen is sent.
bool samples_linear(DXGI_FORMAT format) noexcept
{
  switch (format)
  {
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
  case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
  case DXGI_FORMAT_BC1_UNORM_SRGB:
  case DXGI_FORMAT_BC2_UNORM_SRGB:
  case DXGI_FORMAT_BC3_UNORM_SRGB:
  case DXGI_FORMAT_BC7_UNORM_SRGB:
  case DXGI_FORMAT_R32G32B32A32_FLOAT:
  case DXGI_FORMAT_R32G32B32_FLOAT:
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
  case DXGI_FORMAT_R11G11B10_FLOAT:
  case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
  case DXGI_FORMAT_R32G32_FLOAT:
  case DXGI_FORMAT_R16G16_FLOAT:
  case DXGI_FORMAT_R32_FLOAT:
  case DXGI_FORMAT_R16_FLOAT:
  case DXGI_FORMAT_BC6H_UF16:
  case DXGI_FORMAT_BC6H_SF16: return true;
  default: return false;
  }
}
} // namespace

native_texture_t d3d11_texture(void *shader_resource_view)
{
  native_texture_t out;
  auto *view = static_cast<ID3D11ShaderResourceView *>(shader_resource_view);
  if (!view)
    return out;
  // The shader samples a plain 2D texture as floats; a view of anything else, or in a format that
  // cannot be sampled so (an integer one, say), is shown as nothing.
  D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
  view->GetDesc(&desc);
  if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
    return out;
  detail::com_t<ID3D11Device> device;
  view->GetDevice(device.put());
  UINT support = 0;
  if (FAILED(device->CheckFormatSupport(desc.Format, &support)) || !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE))
    return out;
  out.api = render_api_t::d3d11;
  out.handle = view;
  out.encoded = !samples_linear(desc.Format);
  view->AddRef();
  out.keep = std::shared_ptr<const void>(view, [](const void *held) { static_cast<ID3D11ShaderResourceView *>(const_cast<void *>(held))->Release(); });
  return out;
}
} // namespace vui::ui
