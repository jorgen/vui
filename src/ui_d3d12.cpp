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

// The Direct3D 12 renderer (G93): the Vulkan renderer's pipeline on D3D12, drawing the same DXBC
// that slangc makes from ui.slang (G92). d3d12.dll and dxgi.dll are opened at run time, as the
// Vulkan loader is (G6, G31), so a machine without them is told why rather than failing to load.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "shaders/ui_dxbc.h"
#include "ui_prim_store.h"
#include "ui_renderer.h"

namespace vui::ui::detail
{
namespace
{
template <typename Interface>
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
      _p->Release();
    _p = nullptr;
  }
  Interface **put() noexcept
  {
    reset();
    return &_p;
  }
  void **put_void() noexcept
  {
    return reinterpret_cast<void **>(put());
  }
  [[nodiscard]] Interface *get() const noexcept
  {
    return _p;
  }
  Interface *operator->() const noexcept
  {
    return _p;
  }
  explicit operator bool() const noexcept
  {
    return _p != nullptr;
  }
  template <typename Other>
  com_t<Other> as() const noexcept
  {
    com_t<Other> out;
    if (_p)
      _p->QueryInterface(__uuidof(Other), out.put_void());
    return out;
  }

private:
  Interface *_p = nullptr;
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

// ---- the libraries, opened once and never closed, as the Vulkan loader is.
using create_factory_t = HRESULT(WINAPI *)(UINT, REFIID, void **);
struct api_t
{
  PFN_D3D12_CREATE_DEVICE create_device = nullptr;
  PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize_root_signature = nullptr;
  PFN_D3D12_GET_DEBUG_INTERFACE get_debug_interface = nullptr;
  create_factory_t create_factory = nullptr;
  const char *missing = nullptr;
};

const api_t &load_api()
{
  static const api_t api = []
  {
    api_t a;
    HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    if (!d3d12)
    {
      a.missing = "no d3d12.dll";
      return a;
    }
    if (!dxgi)
    {
      a.missing = "no dxgi.dll";
      return a;
    }
    auto get = [](HMODULE library, const char *name) { return reinterpret_cast<void *>(GetProcAddress(library, name)); };
    a.create_device = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(get(d3d12, "D3D12CreateDevice"));
    a.serialize_root_signature = reinterpret_cast<PFN_D3D12_SERIALIZE_ROOT_SIGNATURE>(get(d3d12, "D3D12SerializeRootSignature"));
    a.get_debug_interface = reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(get(d3d12, "D3D12GetDebugInterface"));
    a.create_factory = reinterpret_cast<create_factory_t>(get(dxgi, "CreateDXGIFactory2"));
    if (!a.create_device || !a.serialize_root_signature)
      a.missing = "d3d12.dll has no D3D12CreateDevice";
    else if (!a.create_factory)
      a.missing = "dxgi.dll has no CreateDXGIFactory2";
    return a;
  }();
  return api;
}

// The debug layer, when VUI_D3D12_DEBUG=1 and the Graphics Tools are installed. It is for the
// whole process and must be on before the first device, so it is asked for once.
bool debug_layer()
{
  static const bool on = []
  {
    const auto &api = load_api();
    if (!env_flag("VUI_D3D12_DEBUG") || !api.get_debug_interface)
      return false;
    com_t<ID3D12Debug> debug;
    if (FAILED(api.get_debug_interface(__uuidof(ID3D12Debug), debug.put_void())))
    {
      std::fprintf(stderr, "d3d12: VUI_D3D12_DEBUG is set but the debug layer is not installed\n");
      return false;
    }
    debug->EnableDebugLayer();
    return true;
  }();
  return on;
}

std::string narrow(const wchar_t *text)
{
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 1)
    return {};
  std::string out(std::size_t(bytes - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), bytes, nullptr, nullptr);
  return out;
}

bool lost(HRESULT result)
{
  return result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET || result == DXGI_ERROR_DEVICE_HUNG || result == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

// The object's identity, which is what two interface pointers are compared by.
com_t<IUnknown> identity(IUnknown *object)
{
  com_t<IUnknown> out;
  if (object)
    object->QueryInterface(__uuidof(IUnknown), out.put_void());
  return out;
}

// ---- one device and its queue, on a hardware adapter or else WARP, or the program's (G108).
struct device_t
{
  com_t<IDXGIFactory4> factory;
  com_t<ID3D12Device> device;
  com_t<ID3D12CommandQueue> queue;
  com_t<ID3D12InfoQueue> messages;
  // What a texture's GetDevice is compared with (G107).
  com_t<IUnknown> self;
  std::string name;
  bool warp = false;
  // The program's device and queue: only what the renderer made on them is the renderer's to undo.
  bool borrowed = false;

  // What the debug layer said since last asked, to stderr: there is nowhere else to show it.
  void report_messages() const
  {
    if (!messages)
      return;
    const UINT64 count = messages->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i)
    {
      SIZE_T bytes = 0;
      messages->GetMessage(i, nullptr, &bytes);
      std::vector<std::byte> storage(bytes);
      auto *message = reinterpret_cast<D3D12_MESSAGE *>(storage.data());
      // The program's device keeps the program's filter, so the clear value is passed over here.
      if (SUCCEEDED(messages->GetMessage(i, message, &bytes)) && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING &&
          message->ID != D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE)
        std::fprintf(stderr, "d3d12 debug: %.*s\n", int(message->DescriptionByteLength), message->pDescription);
    }
    messages->ClearStoredMessages();
  }
};

bool create_factory(device_t &d, bool debug, std::string &why)
{
  const auto &api = load_api();
  if (api.missing)
  {
    why = api.missing;
    return false;
  }
  if (FAILED(api.create_factory(debug ? DXGI_CREATE_FACTORY_DEBUG : 0, __uuidof(IDXGIFactory4), d.factory.put_void())) &&
      FAILED(api.create_factory(0, __uuidof(IDXGIFactory4), d.factory.put_void())))
  {
    why = "CreateDXGIFactory2 failed";
    return false;
  }
  return true;
}

// The program's device and its direct queue (G108), held for as long as the renderer lives. The
// swap chain goes on that queue and frames are submitted to it, so they run after what the program
// submitted before them.
bool borrow_device(device_t &d, const d3d12_device_t &shared, std::string &why)
{
  auto *device = static_cast<ID3D12Device *>(shared.device);
  auto *queue = static_cast<ID3D12CommandQueue *>(shared.queue);
  if (!device || !queue)
  {
    why = !device ? "d3d12_device_t has no device" : "d3d12_device_t has no queue";
    return false;
  }
  // Every Direct3D 12 device is at 11_0 or above today; asked anyway, as the shader needs it.
  const D3D_FEATURE_LEVEL wanted[] = {D3D_FEATURE_LEVEL_11_0};
  D3D12_FEATURE_DATA_FEATURE_LEVELS levels{};
  levels.NumFeatureLevels = 1;
  levels.pFeatureLevelsRequested = wanted;
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels))) || levels.MaxSupportedFeatureLevel < D3D_FEATURE_LEVEL_11_0)
  {
    why = "the program's device is below feature level 11_0";
    return false;
  }
  if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
  {
    why = "the program's queue is not a direct queue";
    return false;
  }
  com_t<ID3D12Device> owner;
  if (FAILED(queue->GetDevice(__uuidof(ID3D12Device), owner.put_void())) || identity(owner.get()).get() != identity(device).get())
  {
    why = "the program's queue is not on its device";
    return false;
  }
  // The debug layer is not turned on here: turned on after a device exists, it removes that device.
  // It is the program's to turn on; its messages are read when VUI_D3D12_DEBUG asks for them too.
  com_t<ID3D12InfoQueue> messages;
  device->QueryInterface(__uuidof(ID3D12InfoQueue), messages.put_void());
  const bool debug = messages && env_flag("VUI_D3D12_DEBUG");
  if (!create_factory(d, debug, why))
    return false;
  device->AddRef();
  *d.device.put() = device;
  queue->AddRef();
  *d.queue.put() = queue;
  d.self = identity(device);
  d.borrowed = true;
  com_t<IDXGIAdapter1> adapter;
  if (SUCCEEDED(d.factory->EnumAdapterByLuid(device->GetAdapterLuid(), __uuidof(IDXGIAdapter1), adapter.put_void())))
  {
    DXGI_ADAPTER_DESC1 description{};
    adapter->GetDesc1(&description);
    d.name = narrow(description.Description);
    d.warp = (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
  }
  if (debug)
    d.messages = std::move(messages);
  return true;
}

bool create_device(device_t &d, std::string &why)
{
  const auto &api = load_api();
  const bool debug = debug_layer();
  if (!create_factory(d, debug, why))
    return false;
  auto try_adapter = [&](IDXGIAdapter1 *adapter)
  {
    DXGI_ADAPTER_DESC1 description{};
    adapter->GetDesc1(&description);
    if (FAILED(api.create_device(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), d.device.put_void())))
      return false;
    d.name = narrow(description.Description);
    return true;
  };
  // Hardware first, the fastest first where DXGI can say which that is; WARP when there is none,
  // as in a VM, a remote session or CI. VUI_D3D12_WARP=1 asks for WARP, for tests.
  if (!env_flag("VUI_D3D12_WARP"))
  {
    auto factory6 = d.factory.as<IDXGIFactory6>();
    for (UINT i = 0; !d.device; ++i)
    {
      com_t<IDXGIAdapter1> adapter;
      const HRESULT found = factory6 ? factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), adapter.put_void()) : d.factory->EnumAdapters1(i, adapter.put());
      if (found == DXGI_ERROR_NOT_FOUND || FAILED(found))
        break;
      DXGI_ADAPTER_DESC1 description{};
      adapter->GetDesc1(&description);
      if (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        continue;
      try_adapter(adapter.get());
    }
  }
  if (!d.device)
  {
    com_t<IDXGIAdapter1> warp;
    if (SUCCEEDED(d.factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), warp.put_void())) && try_adapter(warp.get()))
      d.warp = true;
  }
  if (!d.device)
  {
    why = "no adapter makes a Direct3D 12 device at feature level 11_0";
    return false;
  }
  D3D12_COMMAND_QUEUE_DESC queue{};
  queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(d.device->CreateCommandQueue(&queue, __uuidof(ID3D12CommandQueue), d.queue.put_void())))
  {
    why = "CreateCommandQueue failed";
    return false;
  }
  d.self = identity(d.device.get());
  if (debug)
  {
    d.messages = d.device.as<ID3D12InfoQueue>();
    // The background is the list's, so no clear value given at creation can match it: that the
    // clear is slower for it is not worth hearing every frame.
    D3D12_MESSAGE_ID quiet[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE};
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumIDs = UINT(std::size(quiet));
    filter.DenyList.pIDList = quiet;
    if (d.messages)
      d.messages->AddStorageFilterEntries(&filter);
  }
  return true;
}

// ---- GPU work and waiting for it: one fence, counting up.
class fence_t
{
public:
  fence_t() = default;
  fence_t(const fence_t &) = delete;
  fence_t &operator=(const fence_t &) = delete;
  ~fence_t()
  {
    if (_event)
      CloseHandle(_event);
  }
  bool create(ID3D12Device *device)
  {
    _event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return _event && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), _fence.put_void()));
  }
  // False until create() has succeeded: a renderer whose open() failed early has no fence.
  explicit operator bool() const
  {
    return bool(_fence);
  }
  // The value the queue reaches once everything submitted so far is done; 0 if it cannot say.
  UINT64 signal(ID3D12CommandQueue *queue)
  {
    // Signal with no fence is an access violation, not an error code.
    if (!_fence)
      return 0;
    const UINT64 value = ++_next;
    return SUCCEEDED(queue->Signal(_fence.get(), value)) ? value : 0;
  }
  // False when the device is gone: a removed device's fence reads UINT64_MAX, never the value.
  bool wait(UINT64 value, ID3D12Device *device)
  {
    if (_fence->GetCompletedValue() < value)
    {
      if (FAILED(_fence->SetEventOnCompletion(value, _event)))
        return false;
      WaitForSingleObject(_event, INFINITE);
    }
    return device->GetDeviceRemovedReason() == S_OK;
  }
  bool idle(ID3D12CommandQueue *queue, ID3D12Device *device)
  {
    const UINT64 value = signal(queue);
    return value != 0 && wait(value, device);
  }

private:
  com_t<ID3D12Fence> _fence;
  HANDLE _event = nullptr;
  UINT64 _next = 0;
};

// ---- the pipeline, the same for a window and offscreen.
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

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment)
{
  return (value + alignment - 1) & ~(alignment - 1);
}

// A buffer in an upload or readback heap, mapped for as long as it lives.
struct buffer_t
{
  com_t<ID3D12Resource> resource;
  void *mapped = nullptr;
  std::uint64_t capacity = 0;
};

bool make_buffer(ID3D12Device *device, buffer_t &buffer, std::uint64_t size, D3D12_HEAP_TYPE heap)
{
  buffer = {};
  D3D12_HEAP_PROPERTIES properties{};
  properties.Type = heap;
  D3D12_RESOURCE_DESC description{};
  description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  description.Width = size;
  description.Height = 1;
  description.DepthOrArraySize = 1;
  description.MipLevels = 1;
  description.SampleDesc.Count = 1;
  description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  const auto state = heap == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ;
  if (FAILED(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &description, state, nullptr, __uuidof(ID3D12Resource), buffer.resource.put_void())))
    return false;
  const D3D12_RANGE nothing{0, 0};
  if (FAILED(buffer.resource->Map(0, heap == D3D12_HEAP_TYPE_READBACK ? nullptr : &nothing, &buffer.mapped)))
  {
    buffer = {};
    return false;
  }
  buffer.capacity = size;
  return true;
}

void transition(ID3D12GraphicsCommandList *cmd, ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = resource;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = before;
  barrier.Transition.StateAfter = after;
  cmd->ResourceBarrier(1, &barrier);
}

class pipeline_t
{
public:
  explicit pipeline_t(device_t &d)
    : _d(d)
  {
  }
  pipeline_t(const pipeline_t &) = delete;
  pipeline_t &operator=(const pipeline_t &) = delete;

  // `frames` is how many frames can be in flight at once, each recorded with its own index.
  bool create(DXGI_FORMAT target_format, fence_t &fence, UINT frames, std::string &why)
  {
    _fence = &fence;
    _held.resize(frames);
    // The push block as root constants, which both stages read (b0); the two atlases (t0, t1) in
    // one table; the bilinear clamping sampler images are read with (s0), static, as Vulkan's is
    // fixed at creation.
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 2;
    range.BaseShaderRegister = 0;
    range.OffsetInDescriptorsFromTableStart = 0;
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.ShaderRegister = 0;
    parameters[0].Constants.Num32BitValues = sizeof(push_t) / 4;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable.NumDescriptorRanges = 1;
    parameters[1].DescriptorTable.pDescriptorRanges = &range;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MinLOD = 0;
    sampler.MaxLOD = 0;
    sampler.ShaderRegister = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 2;
    signature.pParameters = parameters;
    signature.NumStaticSamplers = 1;
    signature.pStaticSamplers = &sampler;
    signature.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    com_t<ID3DBlob> blob;
    com_t<ID3DBlob> error;
    if (FAILED(load_api().serialize_root_signature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, blob.put(), error.put())) ||
        FAILED(_d.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), __uuidof(ID3D12RootSignature), _signature.put_void())))
    {
      why = "the root signature could not be made";
      return false;
    }

    const D3D12_INPUT_ELEMENT_DESC attributes[] = {
      {"RECT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, x), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"RADII", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, radii), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"FILL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, fill), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"BORDER", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(prim_t, border_color), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(prim_t, border_width), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"KIND", 0, DXGI_FORMAT_R32_UINT, 0, offsetof(prim_t, kind), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
    info.pRootSignature = _signature.get();
    info.VS = {shaders::ui_vertex_dxbc, sizeof(shaders::ui_vertex_dxbc)};
    info.PS = {shaders::ui_fragment_dxbc, sizeof(shaders::ui_fragment_dxbc)};
    // Premultiplied alpha: the shader multiplies, the blender only composites.
    auto &blend = info.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    info.SampleMask = UINT_MAX;
    // The vertex shader turns y over for Direct3D's clip space, which reverses the winding: no
    // culling, as with Vulkan.
    info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    info.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    info.RasterizerState.DepthClipEnable = TRUE;
    info.DepthStencilState.DepthEnable = FALSE;
    info.DepthStencilState.StencilEnable = FALSE;
    info.InputLayout = {attributes, UINT(std::size(attributes))};
    info.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    info.NumRenderTargets = 1;
    info.RTVFormats[0] = target_format;
    info.SampleDesc.Count = 1;
    if (FAILED(_d.device->CreateGraphicsPipelineState(&info, __uuidof(ID3D12PipelineState), _pipeline.put_void())))
    {
      why = "the UI pipeline did not build";
      return false;
    }

    _descriptor_size = _d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    _coverage.format = DXGI_FORMAT_R8_UNORM;
    _coverage.slot = 0;
    _images.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    _images.slot = 1;
    _target_format = target_format;
    if (!make_heap(initial_pairs))
    {
      why = "the atlas descriptors could not be made";
      return false;
    }
    return true;
  }

  // The instance buffer as `list` needs it (G114): the prims of the chunks it does not hold yet
  // are copied into the ranges the store gives them, and the rest are there from the frames
  // before. One buffer for every frame in flight, in an upload heap and mapped for good. The GPU
  // may be reading it for a frame not yet finished, so the store gives out a range again only once
  // the frames that drew from it are done, which finished() tells it; and a buffer the store has
  // replaced is kept until the frames that drew from it are. Null when a buffer cannot be made.
  const prim_store_t::plan_t *write_prims(const display_list_t &list)
  {
    const auto &plan = _store.plan(list, _completed);
    std::erase_if(_retired, [&](const retired_t &old) { return old.last <= _completed; });
    if (plan.fresh || !_prims.resource)
    {
      if (_prims.resource)
        _retired.push_back({std::move(_prims), plan.frame - 1});
      if (!make_buffer(_d.device.get(), _prims, std::uint64_t(plan.capacity) * sizeof(prim_t), D3D12_HEAP_TYPE_UPLOAD))
      {
        _store.forget();
        return nullptr;
      }
    }
    for (const auto &write : plan.writes)
      std::memcpy(static_cast<std::byte *>(_prims.mapped) + std::size_t(write.first) * sizeof(prim_t), write.prims.data(), write.prims.size_bytes());
    _sent = plan.sent;
    return &plan;
  }

  // Which plan of the store's the last record() was, for the caller to hand to finished() once
  // the GPU is done with the frame it submitted for it. A frame that was not submitted has nothing
  // to report: its plan counts as finished with the next that is.
  [[nodiscard]] std::uint64_t planned() const noexcept
  {
    return _store.frame();
  }
  void finished(std::uint64_t plan) noexcept
  {
    _completed = std::max(_completed, plan);
  }
  // The prims the last record() copied into the buffer.
  [[nodiscard]] std::size_t sent() const noexcept
  {
    return _sent;
  }

  // A frame was skipped, so a dirty rectangle went by unseen: upload the whole atlases next time.
  void forget_atlas() noexcept
  {
    _coverage.current = false;
    _images.current = false;
  }

  // Record one frame into `target`, which is in RENDER_TARGET: the atlases' changes, a clear, then
  // one instanced draw per run with the run's origin as root constants. `frame` is the frame slot,
  // whose last use the caller has waited for: its descriptors and what it held are free again.
  bool record(ID3D12GraphicsCommandList *cmd, UINT frame, D3D12_CPU_DESCRIPTOR_HANDLE target, extent_t extent, buffer_t &staging, const display_list_t &list)
  {
    _sent = 0;
    const auto *plan = write_prims(list);
    if (!plan)
      return false;
    _held[frame].clear();
    if (!prepare_atlases(cmd, staging, list))
      return false;
    const auto tables = texture_tables(frame, list);
    const bool encode_srgb = _target_format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && _target_format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    const auto &bg = list.background;
    const float clear[4] = {encode_srgb ? bg.r : to_linear(bg.r), encode_srgb ? bg.g : to_linear(bg.g), encode_srgb ? bg.b : to_linear(bg.b), bg.a};
    cmd->OMSetRenderTargets(1, &target, FALSE, nullptr);
    cmd->ClearRenderTargetView(target, clear, 0, nullptr);
    if (list.runs.empty())
      return true;
    cmd->SetGraphicsRootSignature(_signature.get());
    ID3D12DescriptorHeap *heaps[] = {_descriptors.get()};
    cmd->SetDescriptorHeaps(1, heaps);
    const D3D12_GPU_DESCRIPTOR_HANDLE atlases = _descriptors->GetGPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE table = atlases;
    cmd->SetGraphicsRootDescriptorTable(1, table);
    cmd->SetPipelineState(_pipeline.get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vertices{};
    vertices.BufferLocation = _prims.resource->GetGPUVirtualAddress();
    vertices.SizeInBytes = UINT(_prims.capacity);
    vertices.StrideInBytes = sizeof(prim_t);
    cmd->IASetVertexBuffers(0, 1, &vertices);
    const D3D12_VIEWPORT viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
    cmd->RSSetViewports(1, &viewport);
    const D3D12_RECT whole{0, 0, LONG(extent.width), LONG(extent.height)};
    cmd->RSSetScissorRects(1, &whole);
    push_t push{};
    push.scale[0] = list.logical.width > 0 ? float(extent.width) / float(list.logical.width) : list.scale;
    push.scale[1] = list.logical.height > 0 ? float(extent.height) / float(list.logical.height) : list.scale;
    push.target[0] = float(extent.width);
    push.target[1] = float(extent.height);
    push.encode_srgb = encode_srgb ? 1.0f : 0.0f;
    D3D12_RECT current = whole;
    for (std::size_t i = 0; i < list.runs.size(); ++i)
    {
      const auto &run = list.runs[i];
      // Where the run's prims are in the buffer; nowhere for an empty run.
      const std::uint32_t first = plan->firsts[i];
      // A clipping box's cut, in pixels and inside the framebuffer (G50), as Vulkan rounds it.
      const float x0 = std::clamp(std::floor(run.clip[0] * push.scale[0]), 0.0f, float(extent.width));
      const float y0 = std::clamp(std::floor(run.clip[1] * push.scale[1]), 0.0f, float(extent.height));
      const float x1 = std::clamp(std::ceil(run.clip[2] * push.scale[0]), 0.0f, float(extent.width));
      const float y1 = std::clamp(std::ceil(run.clip[3] * push.scale[1]), 0.0f, float(extent.height));
      if (x1 <= x0 || y1 <= y0 || first == prim_store_t::not_drawn)
        continue;
      // A texture of the program's own is read through its own table, the glyph atlas and then the
      // texture (G107); one that is not this renderer's to read has none and is not drawn.
      const D3D12_GPU_DESCRIPTOR_HANDLE wanted = run.texture != 0 ? tables[i] : atlases;
      if (wanted.ptr == 0)
        continue;
      if (wanted.ptr != table.ptr)
      {
        cmd->SetGraphicsRootDescriptorTable(1, wanted);
        table = wanted;
      }
      const D3D12_RECT cut{LONG(x0), LONG(y0), LONG(x1), LONG(y1)};
      if (cut.left != current.left || cut.top != current.top || cut.right != current.right || cut.bottom != current.bottom)
      {
        cmd->RSSetScissorRects(1, &cut);
        current = cut;
      }
      push.origin[0] = run.x;
      push.origin[1] = run.y;
      push.zoom = run.scale;
      cmd->SetGraphicsRoot32BitConstants(0, sizeof(push) / 4, &push, 0);
      cmd->DrawInstanced(6, run.count, 0, first);
    }
    return true;
  }

private:
  // Descriptors (G107). The heap starts with the two atlases, which change only after the GPU is
  // idled (plan). After them each frame slot has a region of `_pairs` tables, two descriptors each:
  // the glyph atlas, then a texture of the program's. A slot's region is written only while
  // recording that slot, after the caller waited on the fence for the slot's last frame, so no
  // queued frame reads a descriptor that is being written. The heap grows when a frame shows more
  // textures than it has tables for, the GPU idled first, as for an atlas that grows.
  static constexpr UINT initial_pairs = 4;

  bool make_heap(UINT pairs)
  {
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = 2 + UINT(_held.size()) * 2 * pairs;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    com_t<ID3D12DescriptorHeap> made;
    if (FAILED(_d.device->CreateDescriptorHeap(&heap, __uuidof(ID3D12DescriptorHeap), made.put_void())))
      return false;
    _descriptors = std::move(made);
    _pairs = pairs;
    for (texture_t *t : {&_coverage, &_images})
    {
      if (t->resource)
        write_view(t->resource.get(), t->format, t->slot);
    }
    return true;
  }

  void write_view(ID3D12Resource *resource, DXGI_FORMAT format, UINT index)
  {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    auto slot = _descriptors->GetCPUDescriptorHandleForHeapStart();
    slot.ptr += SIZE_T(index) * _descriptor_size;
    _d.device->CreateShaderResourceView(resource, &view, slot);
  }

  // A program's texture that this renderer can read, and the format to read it as.
  struct shown_t
  {
    ID3D12Resource *resource = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };

  // The texture a run shows, or nothing when it is not this renderer's to draw: one made for
  // another API, on another device, or that is not a plain 2D texture a shader can sample.
  [[nodiscard]] shown_t program_texture(const display_list_t &list, const run_t &run) const
  {
    if (run.texture == 0 || run.texture > list.textures.size())
      return {};
    const auto &texture = list.textures[run.texture - 1];
    if (texture.api != render_api_t::d3d12 || !texture.handle)
      return {};
    auto *resource = static_cast<ID3D12Resource *>(texture.handle);
    com_t<ID3D12Device> owner;
    if (FAILED(resource->GetDevice(__uuidof(ID3D12Device), owner.put_void())) || identity(owner.get()).get() != _d.self.get())
      return {};
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
      return {};
    // A typeless picture is read as plain UNORM, which is what d3d12_texture took it for.
    DXGI_FORMAT format = desc.Format;
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: format = DXGI_FORMAT_B8G8R8X8_UNORM; break;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: format = DXGI_FORMAT_R10G10B10A2_UNORM; break;
    default: break;
    }
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format, {}, {}};
    D3D12_FEATURE_DATA_FORMAT_INFO info{format, 0};
    if (FAILED(_d.device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) || !(support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) ||
        FAILED(_d.device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &info, sizeof(info))) || info.PlaneCount != 1)
      return {};
    return {resource, format};
  }

  // For each run, the table its texture is read through, or a null handle when it shows none this
  // renderer can draw. The textures shown are held until the slot is recorded again, which is after
  // the fence said this frame is done.
  std::vector<D3D12_GPU_DESCRIPTOR_HANDLE> texture_tables(UINT frame, const display_list_t &list)
  {
    std::vector<D3D12_GPU_DESCRIPTOR_HANDLE> out(list.runs.size());
    std::vector<std::pair<std::size_t, shown_t>> shown;
    for (std::size_t i = 0; i < list.runs.size(); ++i)
    {
      if (list.runs[i].texture == 0)
        continue;
      if (const auto texture = program_texture(list, list.runs[i]); texture.resource)
        shown.emplace_back(i, texture);
    }
    if (shown.size() > _pairs)
    {
      // Up to the largest heap every device has; textures past that, a quarter of a million in a
      // frame, are not drawn.
      constexpr UINT largest = D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_1;
      const UINT most = (largest - 2) / (2 * UINT(_held.size()));
      UINT pairs = _pairs;
      while (pairs < shown.size() && pairs < most)
        pairs = std::min(pairs * 2, most);
      if (pairs != _pairs && _fence->idle(_d.queue.get(), _d.device.get()))
        make_heap(pairs);
      if (shown.size() > _pairs)
        shown.resize(_pairs);
    }
    const UINT region = 2 + frame * 2 * _pairs;
    for (std::size_t k = 0; k < shown.size(); ++k)
    {
      const auto [run, texture] = shown[k];
      const UINT index = region + UINT(2 * k);
      write_view(_coverage.resource.get(), _coverage.format, index);
      write_view(texture.resource, texture.format, index + 1);
      out[run] = _descriptors->GetGPUDescriptorHandleForHeapStart();
      out[run].ptr += UINT64(index) * _descriptor_size;
      _held[frame].push_back(list.textures[list.runs[run].texture - 1].keep);
    }
    return out;
  }

  // One of the two atlases on the GPU: the glyph atlas (one byte a texel) or the image atlas (four).
  struct texture_t
  {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT slot = 0;
    com_t<ID3D12Resource> resource;
    extent_t extent;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    // Holds generation `generation` with every dirty rectangle since applied.
    bool current = false;
    std::uint64_t generation = 0;
  };

  // What of an atlas the next frame must upload, and from where in the staging buffer. Rows in an
  // upload buffer are 256-byte aligned for a texture copy.
  struct upload_t
  {
    rect_t region;
    std::uint64_t offset = 0;
    std::uint64_t pitch = 0;
    std::uint64_t bytes = 0;
    bool empty = false;
  };

  bool plan(texture_t &t, const atlas_view_t &view, upload_t &up)
  {
    up.empty = view.extent.width <= 0 || view.extent.height <= 0 || view.pixels.empty();
    const extent_t wanted = up.empty ? extent_t{1, 1} : view.extent;
    bool whole = !t.current || view.generation != t.generation;
    if (!t.resource || wanted != t.extent)
    {
      // Replaced only when it grows, which is rare: waiting for the GPU to finish with the old one,
      // and with its descriptor, is simpler than keeping both alive per frame.
      if (t.resource && !_fence->idle(_d.queue.get(), _d.device.get()))
        return false;
      if (!create(t, wanted))
        return false;
      whole = true;
    }
    up.region = whole ? rect_t{0, 0, wanted.width, wanted.height} : view.dirty;
    const auto texel = std::uint64_t(std::max(view.bytes_per_texel, 1));
    if (up.region.width > 0 && up.region.height > 0)
    {
      up.pitch = align_up(std::uint64_t(up.region.width) * texel, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
      up.bytes = up.pitch * std::uint64_t(up.region.height);
    }
    return true;
  }

  // Records the copy of what changed, through `staging`, which belongs to the frame and is free once
  // its fence is. The texture's earlier reads are on this queue, so the transition orders after them.
  void upload(texture_t &t, ID3D12GraphicsCommandList *cmd, buffer_t &staging, const atlas_view_t &view, const upload_t &up)
  {
    if (up.bytes == 0)
      return;
    const auto texel = std::size_t(std::max(view.bytes_per_texel, 1));
    auto *out = static_cast<std::uint8_t *>(staging.mapped) + up.offset;
    const auto &region = up.region;
    for (int row = 0; row < region.height; ++row)
    {
      auto *line = out + std::size_t(row) * up.pitch;
      if (up.empty)
        std::memset(line, 0, std::size_t(region.width) * texel);
      else
        std::memcpy(line, &view.pixels[(std::size_t(region.y + row) * view.extent.width + region.x) * texel], std::size_t(region.width) * texel);
    }
    if (t.state != D3D12_RESOURCE_STATE_COPY_DEST)
      transition(cmd, t.resource.get(), t.state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = t.resource.get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = staging.resource.get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint.Offset = up.offset;
    from.PlacedFootprint.Footprint = {t.format, UINT(region.width), UINT(region.height), 1, UINT(up.pitch)};
    cmd->CopyTextureRegion(&to, UINT(region.x), UINT(region.y), 0, &from, nullptr);
    transition(cmd, t.resource.get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    t.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    t.current = true;
    t.generation = view.generation;
  }

  // Both atlases as the next frame needs them, through one staging buffer, each upload in its own
  // part of it.
  bool prepare_atlases(ID3D12GraphicsCommandList *cmd, buffer_t &staging, const display_list_t &list)
  {
    upload_t coverage, images;
    if (!plan(_coverage, list.atlas, coverage) || !plan(_images, list.images, images))
      return false;
    images.offset = align_up(coverage.bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    const std::uint64_t bytes = images.offset + images.bytes;
    if (bytes > 0 && staging.capacity < bytes)
    {
      std::uint64_t capacity = 64 * 1024;
      while (capacity < bytes)
        capacity *= 2;
      if (!make_buffer(_d.device.get(), staging, capacity, D3D12_HEAP_TYPE_UPLOAD))
        return false;
    }
    upload(_coverage, cmd, staging, list.atlas, coverage);
    upload(_images, cmd, staging, list.images, images);
    return true;
  }

  bool create(texture_t &t, extent_t extent)
  {
    t.resource.reset();
    t.extent = {};
    t.current = false;
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = UINT64(extent.width);
    description.Height = UINT(extent.height);
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.Format = t.format;
    description.SampleDesc.Count = 1;
    description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(_d.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, __uuidof(ID3D12Resource), t.resource.put_void())))
      return false;
    t.state = D3D12_RESOURCE_STATE_COPY_DEST;
    write_view(t.resource.get(), t.format, t.slot);
    t.extent = extent;
    return true;
  }

  device_t &_d;
  fence_t *_fence = nullptr;
  com_t<ID3D12RootSignature> _signature;
  com_t<ID3D12PipelineState> _pipeline;
  com_t<ID3D12DescriptorHeap> _descriptors;
  UINT _descriptor_size = 0;
  // Tables for the program's textures in each frame slot's region of the heap.
  UINT _pairs = 0;
  // Per frame slot, the program's textures its last frame showed (native_texture_t::keep).
  std::vector<std::vector<std::shared_ptr<const void>>> _held;
  // The prims, and where each chunk's are in them (G114).
  prim_store_t _store;
  buffer_t _prims;
  // The last plan of the store's whose frame the GPU has finished.
  std::uint64_t _completed = 0;
  std::size_t _sent = 0;
  // Buffers the store has replaced, each until the last plan that drew from it has finished.
  struct retired_t
  {
    buffer_t buffer;
    std::uint64_t last = 0;
  };
  std::vector<retired_t> _retired;
  DXGI_FORMAT _target_format = DXGI_FORMAT_UNKNOWN;
  texture_t _coverage;
  texture_t _images;
};

std::string describe_device(const device_t &d)
{
  return d.name + (d.warp ? " (WARP)" : "") + (d.borrowed ? " (the program's device)" : "");
}

// A swap chain larger than any texture cannot be made, and a window across several large monitors
// asks for one: draw at the largest size and let the swap chain stretch it, as Vulkan does.
extent_t clamp_extent(extent_t size)
{
  constexpr int largest = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
  return {std::clamp(size.width, 1, largest), std::clamp(size.height, 1, largest)};
}

// ---- the window renderer: a flip-model swap chain of two buffers, one frame queued.
class d3d12_renderer_t final : public renderer_t
{
public:
  d3d12_renderer_t() = default;
  d3d12_renderer_t(const d3d12_renderer_t &) = delete;
  d3d12_renderer_t &operator=(const d3d12_renderer_t &) = delete;
  ~d3d12_renderer_t() override
  {
    if (_d.queue && _fence)
      _fence.idle(_d.queue.get(), _d.device.get());
    if (_latency)
      CloseHandle(_latency);
  }

  bool open(window_t &window, const std::optional<d3d12_device_t> &shared, std::string &why)
  {
    const auto native = window.native();
    if (native.platform != platform_t::win32 || !native.handle)
    {
      why = "the window has no HWND";
      return false;
    }
    _hwnd = static_cast<HWND>(native.handle);
    if (!(shared ? borrow_device(_d, *shared, why) : create_device(_d, why)))
      return false;
    if (!_fence.create(_d.device.get()))
    {
      why = "CreateFence failed";
      return false;
    }

    // The swap chain's buffers are UNORM and drawn through _SRGB views, so blending is in linear
    // light, as with Vulkan's sRGB swap chain; flip model cannot have _SRGB buffers themselves.
    const auto size = clamp_extent(window.framebuffer_size());
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = UINT(size.width);
    description.Height = UINT(size.height);
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = frame_count;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    description.Flags = swap_flags;
    com_t<IDXGISwapChain1> chain;
    if (FAILED(_d.factory->CreateSwapChainForHwnd(_d.queue.get(), _hwnd, &description, nullptr, nullptr, chain.put())))
    {
      why = "CreateSwapChainForHwnd failed";
      return false;
    }
    // The window layer owns the window: no Alt+Enter, no watching its messages.
    _d.factory->MakeWindowAssociation(_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    _swap = chain.as<IDXGISwapChain3>();
    if (!_swap)
    {
      why = "the swap chain has no IDXGISwapChain3";
      return false;
    }
    // One frame queued, not DXGI's default three: a UI answers input, and each queued frame is a
    // refresh of latency. render() waits on this before drawing.
    _swap->SetMaximumFrameLatency(1);
    _latency = _swap->GetFrameLatencyWaitableObject();
    _extent = {int(description.Width), int(description.Height)};

    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = frame_count;
    if (FAILED(_d.device->CreateDescriptorHeap(&heap, __uuidof(ID3D12DescriptorHeap), _targets.put_void())))
    {
      why = "the render target descriptors could not be made";
      return false;
    }
    _target_size = _d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (auto &frame : _frames)
    {
      if (FAILED(_d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), frame.allocator.put_void())))
      {
        why = "CreateCommandAllocator failed";
        return false;
      }
    }
    if (FAILED(_d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _frames[0].allocator.get(), nullptr, __uuidof(ID3D12GraphicsCommandList), _cmd.put_void())))
    {
      why = "CreateCommandList failed";
      return false;
    }
    _cmd->Close();
    _pipeline = std::make_unique<pipeline_t>(_d);
    if (!_pipeline->create(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, _fence, frame_count, why))
      return false;
    if (!take_buffers())
    {
      why = "the swap chain's buffers could not be had";
      return false;
    }
    return true;
  }

  [[nodiscard]] std::string describe() const override
  {
    return "d3d12: " + describe_device(_d);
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
    // Whatever path leaves without submitting a frame has not uploaded the atlas's changes.
    struct skipped_t
    {
      d3d12_renderer_t &self;
      bool recorded = false;
      ~skipped_t()
      {
        if (!recorded && self._pipeline)
          self._pipeline->forget_atlas();
      }
    } skipped{*this};
    // A minimised or zero-sized window: nothing to draw into.
    if (list.framebuffer.width <= 0 || list.framebuffer.height <= 0)
      return true;
    if (const extent_t size = clamp_extent(list.framebuffer); size != _extent && !resize(size))
      return false;
    // Until the one queued frame has been shown. Bounded, so a window that is never shown (hidden,
    // occluded, on a display that went to sleep) cannot hold the loop; the fence below still keeps
    // a buffer the GPU uses from being written.
    const auto waiting = std::chrono::steady_clock::now();
    if (_latency)
      WaitForSingleObjectEx(_latency, 100, TRUE);

    const UINT index = _swap->GetCurrentBackBufferIndex();
    auto &frame = _frames[index];
    if (!_fence.wait(frame.done, _d.device.get()))
      return false;
    _presenting = std::chrono::steady_clock::now() - waiting;
    // The frame this slot was last submitted for is done, and with it every range of the prim
    // buffer that it and the frames before it were the last to draw from.
    _pipeline->finished(frame.planned);
    if (FAILED(frame.allocator->Reset()) || FAILED(_cmd->Reset(frame.allocator.get(), nullptr)))
      return false;
    ID3D12Resource *buffer = _buffers[index].get();
    transition(_cmd.get(), buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto target = _targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += SIZE_T(index) * _target_size;
    const bool recorded = _pipeline->record(_cmd.get(), index, target, _extent, frame.staging, list);
    transition(_cmd.get(), buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    if (FAILED(_cmd->Close()) || !recorded)
      return false;
    ID3D12CommandList *lists[] = {_cmd.get()};
    _d.queue->ExecuteCommandLists(1, lists);
    skipped.recorded = true;
    frame.planned = _pipeline->planned();
    // Vsync. With the waitable swap chain Present does not block; the wait above does.
    const auto presenting = std::chrono::steady_clock::now();
    const HRESULT presented = _swap->Present(1, 0);
    _presenting += std::chrono::steady_clock::now() - presenting;
    frame.done = _fence.signal(_d.queue.get());
    _d.report_messages();
    // Occluded is not an error: the frame was simply not shown.
    if (FAILED(presented) || frame.done == 0)
      return false;
    _presented = presented != DXGI_STATUS_OCCLUDED;
    return _d.device->GetDeviceRemovedReason() == S_OK;
  }

private:
  static constexpr UINT frame_count = 2;
  static constexpr UINT swap_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

  struct frame_slot_t
  {
    com_t<ID3D12CommandAllocator> allocator;
    UINT64 done = 0;
    buffer_t staging;
    // The plan of the prim store's that the frame last submitted from this slot drew (G114).
    std::uint64_t planned = 0;
  };

  bool take_buffers()
  {
    auto target = _targets->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    for (UINT i = 0; i < frame_count; ++i)
    {
      if (FAILED(_swap->GetBuffer(i, __uuidof(ID3D12Resource), _buffers[i].put_void())))
        return false;
      _d.device->CreateRenderTargetView(_buffers[i].get(), &view, target);
      target.ptr += _target_size;
    }
    return true;
  }

  // The swap chain at the window's new size. Inside a modal size loop the frame for that size
  // must be presented before WM_SIZE returns (G47), which render() does right after this.
  bool resize(extent_t size)
  {
    if (!_fence.idle(_d.queue.get(), _d.device.get()))
      return false;
    if (_pipeline)
      _pipeline->finished(_pipeline->planned());
    for (auto &buffer : _buffers)
      buffer.reset();
    const HRESULT resized = _swap->ResizeBuffers(frame_count, UINT(size.width), UINT(size.height), DXGI_FORMAT_UNKNOWN, swap_flags);
    if (FAILED(resized))
      return false;
    _extent = size;
    return take_buffers();
  }

  // Declared first, destroyed last: everything below is made from it.
  device_t _d;
  fence_t _fence;
  HWND _hwnd = nullptr;
  com_t<IDXGISwapChain3> _swap;
  HANDLE _latency = nullptr;
  extent_t _extent;
  com_t<ID3D12DescriptorHeap> _targets;
  UINT _target_size = 0;
  std::array<com_t<ID3D12Resource>, frame_count> _buffers;
  std::array<frame_slot_t, frame_count> _frames;
  com_t<ID3D12GraphicsCommandList> _cmd;
  std::unique_ptr<pipeline_t> _pipeline;
  std::chrono::nanoseconds _presenting{0};
  bool _presented = false;
};
} // namespace

std::unique_ptr<renderer_t> make_d3d12_renderer(window_t &window, const std::optional<d3d12_device_t> &shared, std::string &why)
{
  auto renderer = std::make_unique<d3d12_renderer_t>();
  if (!renderer->open(window, shared, why))
    return nullptr;
  return renderer;
}

// Render display lists one after another into a texture of our own, through the window's pipeline,
// and read back the last: what lets the pipeline be tested without a window, and against Vulkan.
// With `shared` it draws on the program's device and queue, so a list can show its textures (G107).
std::optional<offscreen_image_t> render_offscreen_d3d12(std::span<const display_list_t> lists, std::string &why, const d3d12_device_t *shared)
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
  if (list.framebuffer.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || list.framebuffer.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
  {
    why = "the framebuffer is larger than a texture can be";
    return std::nullopt;
  }
  device_t d;
  if (!(shared ? borrow_device(d, *shared, why) : create_device(d, why)))
    return std::nullopt;
  fence_t fence;
  if (!fence.create(d.device.get()))
  {
    why = "CreateFence failed";
    return std::nullopt;
  }
  const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  pipeline_t pipeline(d);
  if (!pipeline.create(format, fence, 1, why))
    return std::nullopt;

  const extent_t extent = list.framebuffer;
  D3D12_HEAP_PROPERTIES properties{};
  properties.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC description{};
  description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  description.Width = UINT64(extent.width);
  description.Height = UINT(extent.height);
  description.DepthOrArraySize = 1;
  description.MipLevels = 1;
  description.Format = format;
  description.SampleDesc.Count = 1;
  description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  com_t<ID3D12Resource> image;
  if (FAILED(d.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, __uuidof(ID3D12Resource), image.put_void())))
  {
    why = "the offscreen image could not be made";
    return std::nullopt;
  }
  com_t<ID3D12DescriptorHeap> targets;
  D3D12_DESCRIPTOR_HEAP_DESC heap{};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  heap.NumDescriptors = 1;
  if (FAILED(d.device->CreateDescriptorHeap(&heap, __uuidof(ID3D12DescriptorHeap), targets.put_void())))
  {
    why = "the render target descriptor could not be made";
    return std::nullopt;
  }
  const auto target = targets->GetCPUDescriptorHandleForHeapStart();
  d.device->CreateRenderTargetView(image.get(), nullptr, target);

  const std::uint64_t pitch = align_up(std::uint64_t(extent.width) * 4, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
  buffer_t readback;
  buffer_t staging;
  if (!make_buffer(d.device.get(), readback, pitch * std::uint64_t(extent.height), D3D12_HEAP_TYPE_READBACK))
  {
    why = "the readback buffer could not be made";
    return std::nullopt;
  }
  com_t<ID3D12CommandAllocator> allocator;
  com_t<ID3D12GraphicsCommandList> cmd;
  if (FAILED(d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), allocator.put_void())) ||
      FAILED(d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.get(), nullptr, __uuidof(ID3D12GraphicsCommandList), cmd.put_void())))
  {
    why = "the command list could not be made";
    return std::nullopt;
  }
  cmd->Close();
  // Every list is drawn and waited for in turn, so the atlases see each one's dirty rectangle.
  for (std::size_t i = 0; i < lists.size(); ++i)
  {
    const bool last = i + 1 == lists.size();
    allocator->Reset();
    cmd->Reset(allocator.get(), nullptr);
    if (!pipeline.record(cmd.get(), 0, target, extent, staging, lists[i]))
    {
      why = "a frame could not be recorded";
      cmd->Close();
      return std::nullopt;
    }
    if (last)
    {
      transition(cmd.get(), image.get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION to{};
      to.pResource = readback.resource.get();
      to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      to.PlacedFootprint.Footprint = {format, UINT(extent.width), UINT(extent.height), 1, UINT(pitch)};
      D3D12_TEXTURE_COPY_LOCATION from{};
      from.pResource = image.get();
      from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    if (FAILED(cmd->Close()))
    {
      why = "the command list did not close";
      return std::nullopt;
    }
    ID3D12CommandList *submit[] = {cmd.get()};
    d.queue->ExecuteCommandLists(1, submit);
    if (!fence.idle(d.queue.get(), d.device.get()))
    {
      why = "the device was lost";
      return std::nullopt;
    }
    // Done, so the next list may write over what only this one drew from.
    pipeline.finished(pipeline.planned());
    d.report_messages();
  }
  offscreen_image_t out;
  out.extent = extent;
  out.device = "d3d12: " + describe_device(d);
  out.rgba.resize(std::size_t(extent.width) * std::size_t(extent.height) * 4);
  const auto *rows = static_cast<const std::uint8_t *>(readback.mapped);
  for (int y = 0; y < extent.height; ++y)
    std::memcpy(out.rgba.data() + std::size_t(y) * std::size_t(extent.width) * 4, rows + std::uint64_t(y) * pitch, std::size_t(extent.width) * 4);
  return out;
}
} // namespace vui::ui::detail

namespace vui::ui
{
namespace
{
// Whether sampling `format` gives linear light: an sRGB format, which the sampler decodes, or a
// float one, which is taken to hold it. Any other holds what a screen is sent. As ui_d3d11.cpp's.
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

native_texture_t d3d12_texture(void *resource)
{
  native_texture_t out;
  auto *texture = static_cast<ID3D12Resource *>(resource);
  if (!texture)
    return out;
  // The shader reads a plain 2D texture; anything else is shown as nothing.
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D)
    return out;
  out.api = render_api_t::d3d12;
  out.handle = texture;
  out.encoded = !samples_linear(desc.Format);
  texture->AddRef();
  out.keep = std::shared_ptr<const void>(texture, [](const void *held) { static_cast<ID3D12Resource *>(const_cast<void *>(held))->Release(); });
  return out;
}
} // namespace vui::ui
