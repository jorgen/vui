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

// A picture the program draws with its own Direct3D 11 code, shown in a view (G107): what a video
// program does with the frame it composited. The program makes a device, lends it to the toolkit
// (G98), and draws a moving test picture into a texture with a shader of its own; vui::texture_t
// shows that texture between ordinary widgets, rounded, with a caption drawn over it.
//
// The picture is drawn at the size its box has in pixels, and again when the box or the window's
// scale changes (vui::bounds_event_t), so it stays sharp while the window is resized, playing or
// paused. "Half size" draws it at half that instead, which the toolkit then stretches: the texture
// need not match the box.
//
// vui_ui_texture [milliseconds]: with a number it closes by itself, as the other examples do.

#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vui/vui.h>

#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;

namespace
{
// ---- the program's own drawing. Nothing here knows of the toolkit but the last line of draw().

// A triangle over the whole target, and a picture that moves: colour that drifts, a ring that
// breathes, hairlines every 64 pixels and a white line sweeping across, so both motion and
// sharpness show. Or colour bars. The colours are written as a screen is sent them, which is what
// a plain UNORM target holds; vui::d3d11_texture reads that off the format.
constexpr std::string_view shader_source = R"(
cbuffer frame : register(b0)
{
    float2 size;
    float seconds;
    float bars;
};

float4 vertex(uint id : SV_VertexID) : SV_Position
{
    const float2 corner = float2(float((id << 1) & 2), float(id & 2));
    return float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 hue(float h)
{
    return saturate(abs(frac(h + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
}

float4 pixel(float4 position : SV_Position) : SV_Target
{
    const float2 p = position.xy;
    const float2 uv = p / size;
    float3 colour;
    if (bars > 0.5)
    {
        const int bar = 7 - int(uv.x * 8.0);
        colour = 0.75 * float3(float((bar >> 1) & 1), float((bar >> 2) & 1), float(bar & 1));
        if (uv.y > 0.75)
            colour = float3(uv.x, uv.x, uv.x);
    }
    else
    {
        const float2 c = (p - 0.5 * size) / size.y;
        const float r = length(c);
        colour = 0.15 + 0.7 * hue(0.07 * seconds + 0.3 * r + 0.1 * sin(4.0 * uv.x + seconds));
        colour *= 0.3 + 0.7 * smoothstep(0.0, 0.015, abs(r - (0.28 + 0.08 * sin(1.3 * seconds))));
        const float2 line_distance = abs(frac(p / 64.0 + 0.5) - 0.5) * 64.0;
        colour = lerp(colour, float3(1.0, 1.0, 1.0), 0.25 * saturate(1.0 - min(line_distance.x, line_distance.y)));
    }
    const float sweep = frac(0.15 * seconds) * size.x;
    colour = lerp(colour, float3(1.0, 1.0, 1.0), saturate(1.5 - abs(p.x - sweep)));
    return float4(colour, 1.0);
}
)";

struct frame_constants_t
{
  float size[2];
  float seconds;
  float bars;
};

class painter_t
{
public:
  // A device of the program's own: the GPU's, or else Windows' software one.
  bool create(std::string &why)
  {
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT made = E_FAIL;
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
    {
      made = D3D11CreateDevice(nullptr, type, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &_device, nullptr, &_context);
      if (SUCCEEDED(made))
        break;
    }
    if (FAILED(made))
    {
      why = "no Direct3D 11 device";
      return false;
    }
    ComPtr<ID3DBlob> vertex, pixel, errors;
    if (FAILED(D3DCompile(shader_source.data(), shader_source.size(), "ui_texture", nullptr, nullptr, "vertex", "vs_5_0", 0, 0, &vertex, &errors)) ||
        FAILED(D3DCompile(shader_source.data(), shader_source.size(), "ui_texture", nullptr, nullptr, "pixel", "ps_5_0", 0, 0, &pixel, &errors)))
    {
      why = errors ? std::string(static_cast<const char *>(errors->GetBufferPointer()), errors->GetBufferSize()) : "the shader did not compile";
      return false;
    }
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(frame_constants_t);
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(_device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &_vertex)) ||
        FAILED(_device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &_pixel)) || FAILED(_device->CreateBuffer(&constants, nullptr, &_constants)))
    {
      why = "the pipeline could not be made";
      return false;
    }
    return true;
  }

  [[nodiscard]] ID3D11Device *device() const
  {
    return _device.Get();
  }
  [[nodiscard]] vui::extent_t size() const
  {
    return _size;
  }

  // The picture as it is at `seconds`, `pixels` large, and the texture it is in. Called on the loop
  // thread, which is where the toolkit draws: the two take turns with the one immediate context.
  vui::native_texture_t draw(vui::extent_t pixels, float seconds, bool bars)
  {
    if (pixels.width <= 0 || pixels.height <= 0)
      return _shown;
    if (pixels != _size)
    {
      // A new size is a new texture. The one before lives until no view shows it: the toolkit
      // holds what vui::d3d11_texture took a reference to.
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = UINT(pixels.width);
      desc.Height = UINT(pixels.height);
      desc.MipLevels = desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> target;
      ComPtr<ID3D11ShaderResourceView> view;
      if (FAILED(_device->CreateTexture2D(&desc, nullptr, &texture)) || FAILED(_device->CreateRenderTargetView(texture.Get(), nullptr, &target)) ||
          FAILED(_device->CreateShaderResourceView(texture.Get(), nullptr, &view)))
        return _shown;
      _target = target;
      _size = pixels;
      _shown = vui::d3d11_texture(view.Get());
    }
    // Every piece of state the draw depends on, each time: the toolkit drew with this context
    // since, and left it as it had it.
    const D3D11_VIEWPORT viewport{0, 0, float(_size.width), float(_size.height), 0, 1};
    const frame_constants_t frame{{float(_size.width), float(_size.height)}, seconds, bars ? 1.0f : 0.0f};
    _context->UpdateSubresource(_constants.Get(), 0, nullptr, &frame, 0, 0);
    _context->OMSetRenderTargets(1, _target.GetAddressOf(), nullptr);
    _context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    _context->OMSetDepthStencilState(nullptr, 0);
    _context->RSSetState(nullptr);
    _context->RSSetViewports(1, &viewport);
    _context->IASetInputLayout(nullptr);
    _context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    _context->VSSetShader(_vertex.Get(), nullptr, 0);
    _context->PSSetShader(_pixel.Get(), nullptr, 0);
    _context->PSSetConstantBuffers(0, 1, _constants.GetAddressOf());
    _context->Draw(3, 0);
    // The target is let go of, so the texture is free to be read when the toolkit draws.
    _context->OMSetRenderTargets(0, nullptr, nullptr);
    return _shown;
  }

private:
  ComPtr<ID3D11Device> _device;
  ComPtr<ID3D11DeviceContext> _context;
  ComPtr<ID3D11VertexShader> _vertex;
  ComPtr<ID3D11PixelShader> _pixel;
  ComPtr<ID3D11Buffer> _constants;
  ComPtr<ID3D11RenderTargetView> _target;
  vui::extent_t _size;
  vui::native_texture_t _shown;
};

// ---- the view.

constexpr vui::color_t ink{0.92f, 0.92f, 0.95f, 1};
constexpr vui::color_t faint{0.75f, 0.76f, 0.8f, 1};
constexpr vui::color_t black{0, 0, 0, 1};

struct viewer_t
{
  painter_t *painter = nullptr;

  bool playing = true;
  bool rounded = true;
  bool half = false;
  bool bars = false;
  double seconds = 0;
  // Which run of play() is the one that draws: a pause and a play inside one wait start another.
  int run = 0;
  int drawn = 0;
  std::string status = "starting";
  vui::native_texture_t picture;

  vui::button_t play_button;
  vui::checkbox_t round_box, half_box, bars_box;
  // The box the picture fills. Its bounds are what the picture is drawn to fit.
  vui::input_source_t area;

  vui::node_t view() const
  {
    const auto room = area.laid_out();
    return vui::column_t{.gap = 10,
                         .align = vui::align_t::stretch,
                         .padding = 12,
                         .children = {
                           vui::row_t{.gap = 14,
                                      .align = vui::align_t::center,
                                      .children = {
                                        vui::mount(play_button, {.label = playing ? "Pause" : "Play", .primary = true}),
                                        vui::mount(round_box, {.label = "Round corners", .checked = rounded}),
                                        vui::mount(half_box, {.label = "Half size", .checked = half}),
                                        vui::mount(bars_box, {.label = "Colour bars", .checked = bars}),
                                      }},
                           // Clipping and with a size of its own, however small, so the box is as
                           // large as the column makes it and never as large as what is in it: the
                           // picture follows the box, and the box can shrink again.
                           vui::box_t{.size = {1, 1},
                                      .color = black,
                                      .radius = rounded ? 18.0f : 0.0f,
                                      .events = area,
                                      .grow = 1,
                                      .align_x = vui::align_t::start,
                                      .align_y = vui::align_t::start,
                                      .clip = true,
                                      .children = {
                                        vui::texture_t{.size = {room.width, room.height}, .texture = picture, .radius = rounded ? 18.0f : 0.0f},
                                        // Ordinary nodes over the picture, drawn after it. Here, so
                                        // that a long line cannot widen the layout the picture
                                        // fills.
                                        vui::at_t{.x = 14,
                                                  .y = 14,
                                                  .children = {vui::box_t{.color = {0, 0, 0, 0.55f},
                                                                          .radius = 6,
                                                                          .padding = {10, 6},
                                                                          .align_x = vui::align_t::start,
                                                                          .children = {vui::column_t{.gap = 2,
                                                                                                     .children = {
                                                                                                       vui::text_t{.text = "drawn by the program's own Direct3D 11 code", .size = 13, .color = ink},
                                                                                                       vui::text_t{.text = status, .size = 12, .color = faint},
                                                                                                     }}}}}},
                                      }},
                         }};
  }

  // The picture at the size its box has in pixels, or half of it. The whole box, laid_out(), not
  // bounds(), which is only the part of it a clipping box around it leaves.
  void draw(vui::scope_t &scope)
  {
    const auto room = area.laid_out();
    const float pixels = scope.scale() * (half ? 0.5f : 1.0f);
    picture = painter->draw({int(std::lround(float(room.width) * pixels)), int(std::lround(float(room.height) * pixels))}, float(seconds), bars);
    ++drawn;
  }

  // A picture every 16 ms for as long as it plays. Resuming is what makes the toolkit draw a frame,
  // so nothing runs, and nothing is drawn, while it is paused.
  vui::behaviour_t play(vui::scope_t &scope)
  {
    const int mine = ++run;
    auto before = std::chrono::steady_clock::now();
    auto counted = before;
    while (co_await vio::sleep(scope.loop(), 16ms, scope.token()))
    {
      if (!playing || run != mine)
        break;
      const auto now = std::chrono::steady_clock::now();
      seconds += std::chrono::duration<double>(now - before).count();
      before = now;
      draw(scope);
      if (now - counted >= 1s)
      {
        const auto size = painter->size();
        status = std::to_string(size.width) + " x " + std::to_string(size.height) + " texels, " + std::to_string(drawn) + " pictures a second";
        drawn = 0;
        counted = now;
      }
    }
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    scope.spawn(play(scope));
    auto presses = vui::subscribe<vui::press_event_t>(play_button.press);
    auto toggles = vui::subscribe<vui::toggle_event_t>(round_box.changed, half_box.changed, bars_box.changed);
    auto resizes = vui::subscribe<vui::bounds_event_t>(area);
    auto events = vui::merge(scope, presses, toggles, resizes);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
      {
        playing = !playing;
        if (playing)
          scope.spawn(play(scope));
        continue;
      }
      if (event->index() == 1)
      {
        const auto &toggle = std::get<1>(*event);
        if (toggle.source == &round_box)
          rounded = toggle.checked;
        else if (toggle.source == &half_box)
          half = toggle.checked;
        else
          bars = toggle.checked;
      }
      // A new size or another picture: drawn now, playing or not, and shown by the next frame.
      draw(scope);
    }
  }
};
} // namespace

int main(int argc, char **argv)
{
  const auto limit = std::chrono::milliseconds(argc > 1 ? std::atoi(argv[1]) : 0);
  painter_t painter;
  std::string why;
  if (!painter.create(why))
  {
    std::fprintf(stderr, "%s\n", why.c_str());
    return 1;
  }
  return vio::run(
    [limit, &painter](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      auto window = vui::window_t::create(*display, {.title = "vui: a texture of the program's own", .size = {960, 640}});
      if (!window)
        co_return 1;
      auto closing = [](vui::window_t &window, std::chrono::milliseconds limit) -> vio::task_t<void>
      {
        auto requests = window.subscribe<vui::close_request_t>();
        if (limit.count() > 0)
          (void)co_await vio::sleep(*window.impl()->display.loop, limit);
        else
          co_await requests;
        window.close();
      }(*window, limit);
      vui::run_config_t config;
      // The device the picture is drawn with is the one the toolkit draws with: lending it is what
      // makes the texture the toolkit's to read. Lending selects Direct3D 11; it is named as well,
      // so the environment's VUI_RENDER_API cannot pick a renderer that shows an empty box.
      config.api = vui::render_api_t::d3d11;
      config.d3d11_device = vui::d3d11_device_t{painter.device()};
      bool ours = false;
      config.on_renderer = [&ours](std::string_view what)
      {
        std::fprintf(stderr, "renderer: %.*s\n", int(what.size()), what.data());
        ours = what.starts_with("d3d11:");
      };
      viewer_t viewer;
      viewer.painter = &painter;
      co_await vui::run(*window, viewer, std::move(config));
      co_await std::move(closing);
      // Another renderer would have shown an empty box: say so rather than pass for working.
      co_return ours ? 0 : 1;
    });
}
