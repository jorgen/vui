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

// The GL renderer (G106). It draws what the Vulkan renderer draws, with the same shader as GLSL
// 4.10 core (src/shaders/ui_glsl.h), so it runs on macOS's GL as well as everywhere else: one
// instanced quad per prim, one draw per run, the run's constants in a uniform buffer, a slice of
// it per run. It replaces the stopgap that cleared a rectangle per prim and drew no text (G23).
//
// GL 4.1 has no base instance, so each run points the attributes at its first prim instead. The
// frame is drawn into an sRGB texture with GL_FRAMEBUFFER_SRGB on, so blending happens in linear
// space as on the other APIs, and is then copied to the window as it stands: whether the window's
// own framebuffer encodes is the system's to say, and differs.
//
// The context is the renderer's own, made on the window, or the program's, lent (G109). In a lent
// one the renderer shows the program's textures (G107), and it takes nothing about the context's
// state for granted: what a frame depends on it sets, every frame, and leaves as it set it.

#include "ui_prim_store.h"
#include "ui_renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include <vui/context.h>

#include "shaders/ui_glsl.h"

namespace vui::ui::detail
{
namespace
{
using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLintptr = std::intptr_t;
using GLsizeiptr = std::intptr_t;
using GLchar = char;

constexpr GLenum gl_no_error = 0;
constexpr GLenum gl_out_of_memory = 0x0505;
constexpr GLenum gl_triangles = 0x0004;
constexpr GLenum gl_float = 0x1406;
constexpr GLenum gl_unsigned_int = 0x1405;
constexpr GLenum gl_unsigned_byte = 0x1401;
constexpr GLenum gl_red = 0x1903;
constexpr GLenum gl_rgba = 0x1908;
constexpr GLenum gl_r8 = 0x8229;
constexpr GLenum gl_srgb8_alpha8 = 0x8C43;
constexpr GLenum gl_texture_2d = 0x0DE1;
constexpr GLenum gl_texture0 = 0x84C0;
constexpr GLenum gl_texture_min_filter = 0x2801;
constexpr GLenum gl_texture_mag_filter = 0x2800;
constexpr GLenum gl_texture_wrap_s = 0x2802;
constexpr GLenum gl_texture_wrap_t = 0x2803;
constexpr GLint gl_nearest = 0x2600;
constexpr GLint gl_linear = 0x2601;
constexpr GLint gl_clamp_to_edge = 0x812F;
constexpr GLenum gl_unpack_alignment = 0x0CF5;
constexpr GLenum gl_unpack_row_length = 0x0CF2;
constexpr GLenum gl_unpack_skip_rows = 0x0CF3;
constexpr GLenum gl_unpack_skip_pixels = 0x0CF4;
constexpr GLenum gl_pack_alignment = 0x0D05;
constexpr GLenum gl_array_buffer = 0x8892;
constexpr GLenum gl_uniform_buffer = 0x8A11;
constexpr GLenum gl_stream_draw = 0x88E0;
constexpr GLenum gl_dynamic_draw = 0x88E8;
constexpr GLenum gl_copy_read_buffer = 0x8F36;
constexpr GLenum gl_uniform_buffer_offset_alignment = 0x8A34;
constexpr GLenum gl_framebuffer = 0x8D40;
constexpr GLenum gl_read_framebuffer = 0x8CA8;
constexpr GLenum gl_draw_framebuffer = 0x8CA9;
constexpr GLenum gl_color_attachment0 = 0x8CE0;
constexpr GLenum gl_framebuffer_complete = 0x8CD5;
constexpr GLenum gl_framebuffer_srgb = 0x8DB9;
constexpr GLbitfield gl_color_buffer_bit = 0x4000;
constexpr GLenum gl_scissor_test = 0x0C11;
constexpr GLenum gl_blend = 0x0BE2;
constexpr GLenum gl_depth_test = 0x0B71;
constexpr GLenum gl_cull_face = 0x0B44;
constexpr GLenum gl_stencil_test = 0x0B90;
constexpr GLenum gl_rasterizer_discard = 0x8C89;
constexpr GLenum gl_front_and_back = 0x0408;
constexpr GLenum gl_fill = 0x1B02;
constexpr GLenum gl_pixel_unpack_buffer = 0x88EC;
constexpr GLenum gl_major_version = 0x821B;
constexpr GLenum gl_minor_version = 0x821C;
constexpr GLenum gl_one = 1;
constexpr GLenum gl_one_minus_src_alpha = 0x0303;
constexpr GLenum gl_func_add = 0x8006;
constexpr GLenum gl_vertex_shader = 0x8B31;
constexpr GLenum gl_fragment_shader = 0x8B30;
constexpr GLenum gl_compile_status = 0x8B81;
constexpr GLenum gl_link_status = 0x8B82;
constexpr GLenum gl_info_log_length = 0x8B84;
constexpr GLenum gl_renderer = 0x1F01;
constexpr GLenum gl_version = 0x1F02;
constexpr GLuint gl_invalid_index = 0xFFFFFFFFu;

// The shader's Push block: what the Vulkan renderer pushes (ui_vulkan.cpp, push_t). Its std140
// layout is the same 32 bytes.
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

// The entry points the renderer uses, from the context. All of them are GL 4.1 core.
struct gl_t
{
  GLenum (*GetError)() = nullptr;
  const unsigned char *(*GetString)(GLenum) = nullptr;
  void (*GetIntegerv)(GLenum, GLint *) = nullptr;
  void (*Enable)(GLenum) = nullptr;
  void (*Disable)(GLenum) = nullptr;
  void (*Viewport)(GLint, GLint, GLsizei, GLsizei) = nullptr;
  void (*Scissor)(GLint, GLint, GLsizei, GLsizei) = nullptr;
  void (*ClearColor)(float, float, float, float) = nullptr;
  void (*Clear)(GLbitfield) = nullptr;
  void (*BlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum) = nullptr;
  void (*BlendEquation)(GLenum) = nullptr;
  void (*ColorMask)(GLboolean, GLboolean, GLboolean, GLboolean) = nullptr;
  void (*PolygonMode)(GLenum, GLenum) = nullptr;
  GLuint (*CreateShader)(GLenum) = nullptr;
  void (*ShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *) = nullptr;
  void (*CompileShader)(GLuint) = nullptr;
  void (*GetShaderiv)(GLuint, GLenum, GLint *) = nullptr;
  void (*GetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = nullptr;
  void (*DeleteShader)(GLuint) = nullptr;
  GLuint (*CreateProgram)() = nullptr;
  void (*AttachShader)(GLuint, GLuint) = nullptr;
  void (*LinkProgram)(GLuint) = nullptr;
  void (*GetProgramiv)(GLuint, GLenum, GLint *) = nullptr;
  void (*GetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = nullptr;
  void (*DeleteProgram)(GLuint) = nullptr;
  void (*UseProgram)(GLuint) = nullptr;
  GLint (*GetUniformLocation)(GLuint, const GLchar *) = nullptr;
  void (*Uniform1i)(GLint, GLint) = nullptr;
  GLuint (*GetUniformBlockIndex)(GLuint, const GLchar *) = nullptr;
  void (*UniformBlockBinding)(GLuint, GLuint, GLuint) = nullptr;
  void (*GenVertexArrays)(GLsizei, GLuint *) = nullptr;
  void (*BindVertexArray)(GLuint) = nullptr;
  void (*DeleteVertexArrays)(GLsizei, const GLuint *) = nullptr;
  void (*GenBuffers)(GLsizei, GLuint *) = nullptr;
  void (*BindBuffer)(GLenum, GLuint) = nullptr;
  void (*BufferData)(GLenum, GLsizeiptr, const void *, GLenum) = nullptr;
  void (*BufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *) = nullptr;
  void (*CopyBufferSubData)(GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr) = nullptr;
  void (*BindBufferRange)(GLenum, GLuint, GLuint, GLintptr, GLsizeiptr) = nullptr;
  void (*DeleteBuffers)(GLsizei, const GLuint *) = nullptr;
  void (*VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) = nullptr;
  void (*VertexAttribIPointer)(GLuint, GLint, GLenum, GLsizei, const void *) = nullptr;
  void (*EnableVertexAttribArray)(GLuint) = nullptr;
  void (*VertexAttribDivisor)(GLuint, GLuint) = nullptr;
  void (*GenTextures)(GLsizei, GLuint *) = nullptr;
  void (*BindTexture)(GLenum, GLuint) = nullptr;
  void (*ActiveTexture)(GLenum) = nullptr;
  void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *) = nullptr;
  void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *) = nullptr;
  void (*TexParameteri)(GLenum, GLenum, GLint) = nullptr;
  void (*PixelStorei)(GLenum, GLint) = nullptr;
  void (*DeleteTextures)(GLsizei, const GLuint *) = nullptr;
  GLboolean (*IsTexture)(GLuint) = nullptr;
  void (*GenSamplers)(GLsizei, GLuint *) = nullptr;
  void (*SamplerParameteri)(GLuint, GLenum, GLint) = nullptr;
  void (*BindSampler)(GLuint, GLuint) = nullptr;
  void (*DeleteSamplers)(GLsizei, const GLuint *) = nullptr;
  void (*GenFramebuffers)(GLsizei, GLuint *) = nullptr;
  void (*BindFramebuffer)(GLenum, GLuint) = nullptr;
  void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
  GLenum (*CheckFramebufferStatus)(GLenum) = nullptr;
  void (*DeleteFramebuffers)(GLsizei, const GLuint *) = nullptr;
  void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;
  void (*DrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei) = nullptr;
  void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = nullptr;
  void (*Finish)() = nullptr;

  // False, with the first name missing in `why`, if the context lacks any of them.
  bool load(const gl_context_t &context, std::string &why)
  {
    bool all = true;
    const auto get = [&](auto &fn, const char *name) {
      fn = context.proc<std::remove_reference_t<decltype(fn)>>(name);
      if (!fn && all)
      {
        why = std::string("GL has no ") + name;
        all = false;
      }
    };
    get(GetError, "glGetError");
    get(GetString, "glGetString");
    get(GetIntegerv, "glGetIntegerv");
    get(Enable, "glEnable");
    get(Disable, "glDisable");
    get(Viewport, "glViewport");
    get(Scissor, "glScissor");
    get(ClearColor, "glClearColor");
    get(Clear, "glClear");
    get(BlendFuncSeparate, "glBlendFuncSeparate");
    get(BlendEquation, "glBlendEquation");
    get(ColorMask, "glColorMask");
    get(PolygonMode, "glPolygonMode");
    get(CreateShader, "glCreateShader");
    get(ShaderSource, "glShaderSource");
    get(CompileShader, "glCompileShader");
    get(GetShaderiv, "glGetShaderiv");
    get(GetShaderInfoLog, "glGetShaderInfoLog");
    get(DeleteShader, "glDeleteShader");
    get(CreateProgram, "glCreateProgram");
    get(AttachShader, "glAttachShader");
    get(LinkProgram, "glLinkProgram");
    get(GetProgramiv, "glGetProgramiv");
    get(GetProgramInfoLog, "glGetProgramInfoLog");
    get(DeleteProgram, "glDeleteProgram");
    get(UseProgram, "glUseProgram");
    get(GetUniformLocation, "glGetUniformLocation");
    get(Uniform1i, "glUniform1i");
    get(GetUniformBlockIndex, "glGetUniformBlockIndex");
    get(UniformBlockBinding, "glUniformBlockBinding");
    get(GenVertexArrays, "glGenVertexArrays");
    get(BindVertexArray, "glBindVertexArray");
    get(DeleteVertexArrays, "glDeleteVertexArrays");
    get(GenBuffers, "glGenBuffers");
    get(BindBuffer, "glBindBuffer");
    get(BufferData, "glBufferData");
    get(BufferSubData, "glBufferSubData");
    get(CopyBufferSubData, "glCopyBufferSubData");
    get(BindBufferRange, "glBindBufferRange");
    get(DeleteBuffers, "glDeleteBuffers");
    get(VertexAttribPointer, "glVertexAttribPointer");
    get(VertexAttribIPointer, "glVertexAttribIPointer");
    get(EnableVertexAttribArray, "glEnableVertexAttribArray");
    get(VertexAttribDivisor, "glVertexAttribDivisor");
    get(GenTextures, "glGenTextures");
    get(BindTexture, "glBindTexture");
    get(ActiveTexture, "glActiveTexture");
    get(TexImage2D, "glTexImage2D");
    get(TexSubImage2D, "glTexSubImage2D");
    get(TexParameteri, "glTexParameteri");
    get(PixelStorei, "glPixelStorei");
    get(DeleteTextures, "glDeleteTextures");
    get(IsTexture, "glIsTexture");
    get(GenSamplers, "glGenSamplers");
    get(SamplerParameteri, "glSamplerParameteri");
    get(BindSampler, "glBindSampler");
    get(DeleteSamplers, "glDeleteSamplers");
    get(GenFramebuffers, "glGenFramebuffers");
    get(BindFramebuffer, "glBindFramebuffer");
    get(FramebufferTexture2D, "glFramebufferTexture2D");
    get(CheckFramebufferStatus, "glCheckFramebufferStatus");
    get(DeleteFramebuffers, "glDeleteFramebuffers");
    get(BlitFramebuffer, "glBlitFramebuffer");
    get(DrawArraysInstanced, "glDrawArraysInstanced");
    get(ReadPixels, "glReadPixels");
    get(Finish, "glFinish");
    return all;
  }
};

std::string text_of(const unsigned char *text)
{
  return text ? std::string(reinterpret_cast<const char *>(text)) : std::string();
}

// The program, the vertex array, the buffers, the atlases and the frame's own texture: everything
// the window and the offscreen image share. It lives in one context and is deleted in it. `lent`
// says the context is the program's (G109): only there does a texture name of the program's mean
// anything, so only there is a texture run drawn.
class pipeline_t
{
public:
  explicit pipeline_t(const gl_t &gl, bool lent = false)
    : gl(gl)
    , _lent(lent)
  {
  }
  pipeline_t(const pipeline_t &) = delete;
  pipeline_t &operator=(const pipeline_t &) = delete;
  ~pipeline_t()
  {
    if (_program)
      gl.DeleteProgram(_program);
    if (_vertex_array)
      gl.DeleteVertexArrays(1, &_vertex_array);
    const GLuint buffers[] = {_prims, _pushes, _staged};
    gl.DeleteBuffers(3, buffers);
    const GLuint textures[] = {_coverage.texture, _images.texture, _frame};
    gl.DeleteTextures(3, textures);
    if (_sampler)
      gl.DeleteSamplers(1, &_sampler);
    if (_framebuffer)
      gl.DeleteFramebuffers(1, &_framebuffer);
  }

  bool create(std::string &why)
  {
    // An error the program left unread in its context would be taken for one made here.
    for (int unread = 0; unread < 16 && gl.GetError() != gl_no_error; ++unread)
    {
    }
    const GLuint vertex = compile(gl_vertex_shader, shaders::ui_glsl_vertex, why);
    const GLuint fragment = vertex ? compile(gl_fragment_shader, shaders::ui_glsl_fragment, why) : 0;
    if (!fragment)
    {
      if (vertex)
        gl.DeleteShader(vertex);
      return false;
    }
    _program = gl.CreateProgram();
    gl.AttachShader(_program, vertex);
    gl.AttachShader(_program, fragment);
    gl.LinkProgram(_program);
    gl.DeleteShader(vertex);
    gl.DeleteShader(fragment);
    GLint linked = 0;
    gl.GetProgramiv(_program, gl_link_status, &linked);
    if (!linked)
    {
      why = "the GL program did not link: " + program_log();
      return false;
    }
    // The units and the binding a 4.20 shader would name itself.
    const GLuint block = gl.GetUniformBlockIndex(_program, "block_Push_0");
    if (block == gl_invalid_index)
    {
      why = "the GL program has no push block";
      return false;
    }
    gl.UniformBlockBinding(_program, block, 0);
    gl.UseProgram(_program);
    gl.Uniform1i(gl.GetUniformLocation(_program, "atlas_0"), 0);
    gl.Uniform1i(gl.GetUniformLocation(_program, "images_0"), 1);
    gl.GetIntegerv(gl_uniform_buffer_offset_alignment, &_push_alignment);
    _push_alignment = std::max<GLint>(_push_alignment, GLint(sizeof(push_t)));

    gl.GenVertexArrays(1, &_vertex_array);
    gl.GenBuffers(1, &_prims);
    gl.GenBuffers(1, &_pushes);
    gl.GenBuffers(1, &_staged);
    gl.GenTextures(1, &_coverage.texture);
    gl.GenTextures(1, &_images.texture);
    gl.GenTextures(1, &_frame);
    gl.GenFramebuffers(1, &_framebuffer);
    // What a texture of the program's own is read through (G107): bilinear from its first level
    // and clamped, whatever the texture's own parameters say, so one without mipmaps is complete.
    gl.GenSamplers(1, &_sampler);
    gl.SamplerParameteri(_sampler, gl_texture_min_filter, gl_linear);
    gl.SamplerParameteri(_sampler, gl_texture_mag_filter, gl_linear);
    gl.SamplerParameteri(_sampler, gl_texture_wrap_s, gl_clamp_to_edge);
    gl.SamplerParameteri(_sampler, gl_texture_wrap_t, gl_clamp_to_edge);
    _coverage.internal = gl_r8;
    _coverage.format = gl_red;
    _coverage.texel = 1;
    // The glyph atlas is read with texelFetch; the filter only has to make it complete.
    _coverage.filter = gl_nearest;
    // The image atlas is read bilinearly and clamped (G55), and sRGB, so a sample is linear.
    _images.internal = gl_srgb8_alpha8;
    _images.format = gl_rgba;
    _images.texel = 4;
    _images.filter = gl_linear;
    for (auto *t : {&_coverage, &_images, &_frame_texture})
    {
      gl.BindTexture(gl_texture_2d, t == &_frame_texture ? _frame : t->texture);
      gl.TexParameteri(gl_texture_2d, gl_texture_min_filter, t->filter);
      gl.TexParameteri(gl_texture_2d, gl_texture_mag_filter, t->filter);
      gl.TexParameteri(gl_texture_2d, gl_texture_wrap_s, gl_clamp_to_edge);
      gl.TexParameteri(gl_texture_2d, gl_texture_wrap_t, gl_clamp_to_edge);
    }
    if (const GLenum error = gl.GetError(); error != gl_no_error)
    {
      why = "GL error " + std::to_string(error) + " making the pipeline";
      return false;
    }
    return true;
  }

  // Both atlases as `list` needs them: whatever changed is written into the textures.
  void upload_atlases(const display_list_t &list)
  {
    // With a buffer bound here GL reads texels from it, at the address given as an offset; and
    // rows or pixels a program left to be skipped would be skipped in an atlas of one texel.
    gl.BindBuffer(gl_pixel_unpack_buffer, 0);
    gl.PixelStorei(gl_unpack_alignment, 1);
    gl.PixelStorei(gl_unpack_row_length, 0);
    gl.PixelStorei(gl_unpack_skip_rows, 0);
    gl.PixelStorei(gl_unpack_skip_pixels, 0);
    upload(_coverage, list.atlas, gl_texture0);
    upload(_images, list.images, gl_texture0 + 1);
    gl.PixelStorei(gl_unpack_row_length, 0);
    gl.PixelStorei(gl_unpack_skip_rows, 0);
    gl.PixelStorei(gl_unpack_skip_pixels, 0);
  }

  // A clear, then one instanced draw per run with the run's constants, into the frame's own
  // texture, which is made list.framebuffer in size. False if that texture cannot be made.
  bool draw(const display_list_t &list)
  {
    const extent_t extent = list.framebuffer;
    gl.BindBuffer(gl_pixel_unpack_buffer, 0);
    if (extent != _frame_extent)
    {
      gl.BindTexture(gl_texture_2d, _frame);
      gl.TexImage2D(gl_texture_2d, 0, GLint(gl_srgb8_alpha8), extent.width, extent.height, 0, gl_rgba, gl_unsigned_byte, nullptr);
      gl.BindFramebuffer(gl_framebuffer, _framebuffer);
      gl.FramebufferTexture2D(gl_framebuffer, gl_color_attachment0, gl_texture_2d, _frame, 0);
      if (gl.CheckFramebufferStatus(gl_framebuffer) != gl_framebuffer_complete)
        return false;
      _frame_extent = extent;
    }
    gl.BindFramebuffer(gl_framebuffer, _framebuffer);
    gl.Enable(gl_framebuffer_srgb);
    gl.Disable(gl_depth_test);
    gl.Disable(gl_cull_face);
    gl.Disable(gl_scissor_test);
    // What a program may have left in a context it lent (G109), and a quad or the clear would be
    // lost to: no colour written, lines for triangles, nothing rasterised, a stencil test, a
    // sampler of its own over an atlas.
    gl.Disable(gl_stencil_test);
    gl.Disable(gl_rasterizer_discard);
    gl.ColorMask(1, 1, 1, 1);
    gl.PolygonMode(gl_front_and_back, gl_fill);
    gl.BindSampler(0, 0);
    gl.BindSampler(1, 0);
    gl.Viewport(0, 0, extent.width, extent.height);
    // The target encodes, so the clear colour is linear, as Vulkan's is.
    const auto &bg = list.background;
    gl.ClearColor(to_linear(bg.r), to_linear(bg.g), to_linear(bg.b), bg.a);
    gl.Clear(gl_color_buffer_bit);
    _sent = 0;
    if (!list.runs.empty())
    {
      gl.UseProgram(_program);
      gl.BindVertexArray(_vertex_array);
      gl.ActiveTexture(gl_texture0);
      gl.BindTexture(gl_texture_2d, _coverage.texture);
      gl.ActiveTexture(gl_texture0 + 1);
      gl.BindTexture(gl_texture_2d, _images.texture);
      // Premultiplied alpha: the shader multiplies, the blender only composites.
      gl.Enable(gl_blend);
      gl.BlendEquation(gl_func_add);
      gl.BlendFuncSeparate(gl_one, gl_one_minus_src_alpha, gl_one, gl_one_minus_src_alpha);
      gl.Enable(gl_scissor_test);
      gl.BindBuffer(gl_array_buffer, _prims);
      const auto &plan = write_prims(list);

      push_t push{};
      push.scale[0] = list.logical.width > 0 ? float(extent.width) / float(list.logical.width) : list.scale;
      push.scale[1] = list.logical.height > 0 ? float(extent.height) / float(list.logical.height) : list.scale;
      push.target[0] = float(extent.width);
      push.target[1] = float(extent.height);
      push.encode_srgb = 0;
      // Every run's constants in one buffer, a slice each, so no run waits on the last's.
      const std::size_t stride = std::size_t(_push_alignment);
      _push_bytes.assign(stride * list.runs.size(), 0);
      for (std::size_t i = 0; i < list.runs.size(); ++i)
      {
        push.origin[0] = list.runs[i].x;
        push.origin[1] = list.runs[i].y;
        push.zoom = list.runs[i].scale;
        std::memcpy(&_push_bytes[i * stride], &push, sizeof(push));
      }
      gl.BindBuffer(gl_uniform_buffer, _pushes);
      gl.BufferData(gl_uniform_buffer, GLsizeiptr(_push_bytes.size()), _push_bytes.data(), gl_stream_draw);

      for (std::size_t i = 0; i < list.runs.size(); ++i)
      {
        const auto &run = list.runs[i];
        // A clipping box's cut, in pixels and inside the framebuffer (G50); GL counts its rows
        // from the bottom.
        const float x0 = std::clamp(std::floor(run.clip[0] * push.scale[0]), 0.0f, float(extent.width));
        const float y0 = std::clamp(std::floor(run.clip[1] * push.scale[1]), 0.0f, float(extent.height));
        const float x1 = std::clamp(std::ceil(run.clip[2] * push.scale[0]), 0.0f, float(extent.width));
        const float y1 = std::clamp(std::ceil(run.clip[3] * push.scale[1]), 0.0f, float(extent.height));
        // A texture of the program's own takes the image atlas's place for its draw (G107), read
        // through the renderer's sampler. One that is not this context's to read is not drawn.
        const GLuint shown = run.texture != 0 ? program_texture(list, run) : 0;
        // Where the run's prims are in the buffer; nowhere for an empty run.
        const std::uint32_t first = plan.firsts[i];
        if (x1 <= x0 || y1 <= y0 || first == prim_store_t::not_drawn || (run.texture != 0 && !shown))
          continue;
        gl.Scissor(GLint(x0), extent.height - GLint(y1), GLsizei(x1 - x0), GLsizei(y1 - y0));
        gl.BindBufferRange(gl_uniform_buffer, 0, _pushes, GLintptr(i * stride), GLsizeiptr(sizeof(push_t)));
        point_attributes(first);
        // The image atlas's unit is the active one since the atlases were bound above.
        if (shown)
        {
          gl.BindTexture(gl_texture_2d, shown);
          gl.BindSampler(1, _sampler);
        }
        gl.DrawArraysInstanced(gl_triangles, 0, 6, GLsizei(run.count));
        // The atlas back at once: the program's texture is then bound nowhere of the renderer's.
        if (shown)
        {
          gl.BindSampler(1, 0);
          gl.BindTexture(gl_texture_2d, _images.texture);
        }
      }
      gl.Disable(gl_scissor_test);
      gl.Disable(gl_blend);
    }
    gl.Disable(gl_framebuffer_srgb);
    return true;
  }

  // The prims the last draw sent to the GPU: those the buffer did not hold (G114).
  [[nodiscard]] std::size_t sent() const noexcept
  {
    return _sent;
  }

  // The instance buffer as `list` needs it (G114), bound as the array buffer: the prims of the
  // chunks it does not hold yet are put in the ranges the store gives them, and the rest are there
  // from the frames before. GL orders what is asked of it, so a range no later list draws from can
  // be given out at once. The prims go by way of a second buffer, made afresh each time, and from
  // there in copies the GPU makes: glBufferSubData straight into a buffer that is being drawn from
  // is a write some drivers wait for the GPU before making. On the one driver this was measured
  // with (a Radeon's, on Windows) the two cost the same.
  const prim_store_t::plan_t &write_prims(const display_list_t &list)
  {
    const auto &plan = _store.plan(list);
    // Another store of the same name: draws already asked for keep the one they read.
    if (plan.fresh)
      gl.BufferData(gl_array_buffer, GLsizeiptr(std::size_t(plan.capacity) * sizeof(prim_t)), nullptr, gl_dynamic_draw);
    if (plan.sent > 0)
    {
      gl.BindBuffer(gl_copy_read_buffer, _staged);
      gl.BufferData(gl_copy_read_buffer, GLsizeiptr(plan.sent * sizeof(prim_t)), nullptr, gl_stream_draw);
      std::size_t at = 0;
      for (const auto &write : plan.writes)
      {
        gl.BufferSubData(gl_copy_read_buffer, GLintptr(at), GLsizeiptr(write.prims.size_bytes()), write.prims.data());
        at += write.prims.size_bytes();
      }
      at = 0;
      for (const auto &write : plan.writes)
      {
        gl.CopyBufferSubData(gl_copy_read_buffer, gl_array_buffer, GLintptr(at), GLintptr(std::size_t(write.first) * sizeof(prim_t)), GLsizeiptr(write.prims.size_bytes()));
        at += write.prims.size_bytes();
      }
      gl.BindBuffer(gl_copy_read_buffer, 0);
    }
    _sent = plan.sent;
    return plan;
  }

  // The frame's texture onto the window's framebuffer, as it stands.
  void present(extent_t extent)
  {
    gl.BindFramebuffer(gl_read_framebuffer, _framebuffer);
    gl.BindFramebuffer(gl_draw_framebuffer, 0);
    gl.BlitFramebuffer(0, 0, extent.width, extent.height, 0, 0, extent.width, extent.height, gl_color_buffer_bit, GLenum(gl_nearest));
    gl.BindFramebuffer(gl_framebuffer, 0);
  }

  // The frame's texture, sRGB-encoded RGBA8, rows top to bottom.
  std::vector<std::uint8_t> read(extent_t extent)
  {
    std::vector<std::uint8_t> bottom_up(std::size_t(extent.width) * std::size_t(extent.height) * 4);
    gl.BindFramebuffer(gl_read_framebuffer, _framebuffer);
    gl.PixelStorei(gl_pack_alignment, 1);
    gl.ReadPixels(0, 0, extent.width, extent.height, gl_rgba, gl_unsigned_byte, bottom_up.data());
    gl.BindFramebuffer(gl_framebuffer, 0);
    std::vector<std::uint8_t> out(bottom_up.size());
    const std::size_t row = std::size_t(extent.width) * 4;
    for (int y = 0; y < extent.height; ++y)
      std::memcpy(&out[std::size_t(y) * row], &bottom_up[std::size_t(extent.height - 1 - y) * row], row);
    return out;
  }

private:
  // One of the two atlases on the GPU: the glyph atlas (one byte a texel) or the image atlas (four).
  struct texture_t
  {
    GLuint texture = 0;
    GLenum internal = 0;
    GLenum format = 0;
    std::size_t texel = 1;
    GLint filter = gl_nearest;
    extent_t extent;
    // Holds generation `generation` with every dirty rectangle since applied.
    bool current = false;
    std::uint64_t generation = 0;
  };

  GLuint compile(GLenum stage, const char *source, std::string &why)
  {
    const GLuint shader = gl.CreateShader(stage);
    gl.ShaderSource(shader, 1, &source, nullptr);
    gl.CompileShader(shader);
    GLint compiled = 0;
    gl.GetShaderiv(shader, gl_compile_status, &compiled);
    if (compiled)
      return shader;
    GLint length = 0;
    gl.GetShaderiv(shader, gl_info_log_length, &length);
    std::string log(std::size_t(std::max(length, 1)), '\0');
    gl.GetShaderInfoLog(shader, GLsizei(log.size()), nullptr, log.data());
    gl.DeleteShader(shader);
    why = std::string("the GL ") + (stage == gl_vertex_shader ? "vertex" : "fragment") + " shader did not compile: " + log.c_str();
    return 0;
  }

  // The name a texture run shows, or 0 when it is not this renderer's to draw: one made for
  // another API, any at all in a context of the renderer's own, where a name of the program's
  // means nothing or something else, and a name that is no texture in this one.
  [[nodiscard]] GLuint program_texture(const display_list_t &list, const run_t &run) const
  {
    if (!_lent || run.texture == 0 || run.texture > list.textures.size())
      return 0;
    const auto &texture = list.textures[run.texture - 1];
    if (texture.api != render_api_t::gl || !texture.handle)
      return 0;
    const auto name = GLuint(reinterpret_cast<std::uintptr_t>(texture.handle));
    return gl.IsTexture(name) ? name : 0;
  }

  std::string program_log()
  {
    GLint length = 0;
    gl.GetProgramiv(_program, gl_info_log_length, &length);
    std::string log(std::size_t(std::max(length, 1)), '\0');
    gl.GetProgramInfoLog(_program, GLsizei(log.size()), nullptr, log.data());
    return log.c_str();
  }

  // The prim attributes, read from prim `first` on: GL 4.1 has no base instance.
  void point_attributes(std::uint32_t first)
  {
    const auto at = [first](std::size_t offset) { return reinterpret_cast<const void *>(std::size_t(first) * sizeof(prim_t) + offset); };
    constexpr GLsizei stride = sizeof(prim_t);
    const struct
    {
      GLint size;
      std::size_t offset;
    } floats[5] = {{4, offsetof(prim_t, x)}, {4, offsetof(prim_t, radii)}, {4, offsetof(prim_t, fill)}, {4, offsetof(prim_t, border_color)}, {2, offsetof(prim_t, border_width)}};
    for (GLuint i = 0; i < 5; ++i)
    {
      gl.EnableVertexAttribArray(i);
      gl.VertexAttribPointer(i, floats[i].size, gl_float, 0, stride, at(floats[i].offset));
      gl.VertexAttribDivisor(i, 1);
    }
    gl.EnableVertexAttribArray(5);
    gl.VertexAttribIPointer(5, 1, gl_unsigned_int, stride, at(offsetof(prim_t, kind)));
    gl.VertexAttribDivisor(5, 1);
  }

  // The atlas's texture as `view` needs it: made again if it changed size, else the dirty
  // rectangle written, or the whole of it for a new generation. An empty atlas is a texel of zeros.
  void upload(texture_t &t, const atlas_view_t &view, GLenum unit)
  {
    const bool empty = view.extent.width <= 0 || view.extent.height <= 0 || view.pixels.empty();
    const extent_t wanted = empty ? extent_t{1, 1} : view.extent;
    gl.ActiveTexture(unit);
    gl.BindTexture(gl_texture_2d, t.texture);
    if (wanted != t.extent)
    {
      const std::vector<std::uint8_t> zeros(empty ? t.texel : 0, 0);
      gl.TexImage2D(gl_texture_2d, 0, GLint(t.internal), wanted.width, wanted.height, 0, t.format, gl_unsigned_byte, empty ? zeros.data() : nullptr);
      t.extent = wanted;
      t.current = false;
    }
    if (empty)
    {
      t.current = true;
      t.generation = view.generation;
      return;
    }
    const bool whole = !t.current || view.generation != t.generation;
    const rect_t region = whole ? rect_t{0, 0, wanted.width, wanted.height} : view.dirty;
    t.current = true;
    t.generation = view.generation;
    if (region.width <= 0 || region.height <= 0)
      return;
    gl.PixelStorei(gl_unpack_row_length, view.extent.width);
    gl.PixelStorei(gl_unpack_skip_pixels, region.x);
    gl.PixelStorei(gl_unpack_skip_rows, region.y);
    gl.TexSubImage2D(gl_texture_2d, 0, region.x, region.y, region.width, region.height, t.format, gl_unsigned_byte, view.pixels.data());
  }

  const gl_t &gl;
  bool _lent = false;
  GLuint _sampler = 0;
  GLuint _program = 0;
  GLuint _vertex_array = 0;
  GLuint _prims = 0;
  GLuint _pushes = 0;
  // Where each chunk's prims are in `_prims`, and what new ones are sent through (G114).
  prim_store_t _store;
  GLuint _staged = 0;
  std::size_t _sent = 0;
  GLint _push_alignment = 256;
  std::vector<std::uint8_t> _push_bytes;
  texture_t _coverage;
  texture_t _images;
  // Only its filter is used: the frame's texture is made to the framebuffer's size in draw().
  texture_t _frame_texture{.filter = gl_nearest};
  GLuint _frame = 0;
  GLuint _framebuffer = 0;
  extent_t _frame_extent;
};

// ---- the window renderer: the window's GL context, the frame drawn and copied to it.
class gl_renderer_t final : public renderer_t
{
public:
  // Draws with `lent`, the program's context on the window (G109), or else with `own`, made for it.
  gl_renderer_t(gl_context_t own, gl_context_t *lent)
    : _own(std::move(own))
    , _context(lent ? *lent : _own)
    , _lent(lent != nullptr)
  {
  }
  ~gl_renderer_t() override
  {
    // The pipeline's objects are deleted in their own context.
    if (_context.make_current())
      _pipeline.reset();
  }

  bool open(std::string &why)
  {
    if (!_context.make_current() || !_gl.load(_context, why))
    {
      if (why.empty())
        why = "the GL context could not be made current";
      return false;
    }
    // The renderer makes its own context 4.1; a lent one is whatever the program asked for, and
    // the shader's own complaint about its version would say less.
    GLint major = 0;
    GLint minor = 0;
    _gl.GetIntegerv(gl_major_version, &major);
    _gl.GetIntegerv(gl_minor_version, &minor);
    if (_lent && (major < 4 || (major == 4 && minor < 1)))
    {
      why = "the lent GL context is " + std::to_string(major) + "." + std::to_string(minor) + ", and the renderer needs 4.1";
      return false;
    }
    _name = text_of(_gl.GetString(gl_renderer)) + ", " + text_of(_gl.GetString(gl_version));
    _pipeline = std::make_unique<pipeline_t>(_gl, _lent);
    return _pipeline->create(why);
  }

  [[nodiscard]] std::string describe() const override
  {
    return "gl: " + _name + (_lent ? " (the program's context)" : "");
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
    if (!_context.make_current())
      return false;
    if (list.framebuffer.width <= 0 || list.framebuffer.height <= 0)
      return true;
    _pipeline->upload_atlases(list);
    if (!_pipeline->draw(list))
      return false;
    _pipeline->present(list.framebuffer);
    // GL reports a context it can no longer draw with only as out of memory.
    if (_gl.GetError() == gl_out_of_memory)
      return false;
    const auto presenting = std::chrono::steady_clock::now();
    const bool swapped = bool(_context.swap_buffers());
    _presenting = std::chrono::steady_clock::now() - presenting;
    _presented = swapped;
    return swapped;
  }

private:
  gl_context_t _own;
  gl_context_t &_context;
  bool _lent = false;
  gl_t _gl;
  std::unique_ptr<pipeline_t> _pipeline;
  std::string _name;
  std::chrono::nanoseconds _presenting{0};
  bool _presented = false;
};

// GL 4.1 core, which the shader is: macOS has no more, and every desktop driver has it.
constexpr gl_config_t renderer_config{.major = 4, .minor = 1, .core_profile = true, .depth_bits = 0, .stencil_bits = 0};
} // namespace

std::unique_ptr<renderer_t> make_gl_renderer(window_t &window, gl_context_t *lent, std::string &why)
{
  gl_context_t own;
  if (!lent)
  {
    auto made = gl_context_t::create(window, renderer_config);
    if (!made)
    {
      why = made.error().msg;
      return nullptr;
    }
    own = std::move(*made);
  }
  auto renderer = std::make_unique<gl_renderer_t>(std::move(own), lent);
  if (!renderer->open(why))
    return nullptr;
  return renderer;
}

std::optional<offscreen_image_t> render_offscreen_gl(window_t &window, std::span<const display_list_t> lists, std::string &why, gl_context_t *lent)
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
  gl_context_t own;
  if (!lent)
  {
    auto made = gl_context_t::create(window, renderer_config);
    if (!made)
    {
      why = made.error().msg;
      return std::nullopt;
    }
    own = std::move(*made);
  }
  gl_context_t &context = lent ? *lent : own;
  gl_t gl;
  if (!context.make_current() || !gl.load(context, why))
  {
    if (why.empty())
      why = "the GL context could not be made current";
    return std::nullopt;
  }
  offscreen_image_t out;
  {
    pipeline_t pipeline(gl, lent != nullptr);
    if (!pipeline.create(why))
      return std::nullopt;
    // Each list is drawn in turn, so the atlas sees each one's dirty rectangle.
    for (const auto &each : lists)
    {
      pipeline.upload_atlases(each);
      if (!pipeline.draw(each))
      {
        why = "the frame's texture could not be made";
        return std::nullopt;
      }
    }
    gl.Finish();
    out.extent = list.framebuffer;
    out.device = text_of(gl.GetString(gl_renderer));
    out.rgba = pipeline.read(list.framebuffer);
    if (const GLenum error = gl.GetError(); error != gl_no_error)
    {
      why = "GL error " + std::to_string(error);
      return std::nullopt;
    }
  }
  return out;
}
} // namespace vui::ui::detail

namespace vui::ui
{
namespace
{
// What the shader's float sampler gets from a texture of a GL internal format.
enum class sample_t : std::uint8_t
{
  // Nothing it can read: integers, depth, stencil.
  none,
  // Linear light: an sRGB format, which the sampler decodes, or a float one, taken to hold it.
  linear,
  // Still sRGB-encoded: every other format, which is what a picture for the screen is drawn into.
  encoded,
};

sample_t sample_of(std::uint32_t internal_format) noexcept
{
  // GL_R8I to GL_RG32UI, the GL_RGBA32UI to GL_RGB8I block, and GL_RGB10_A2UI.
  if ((internal_format >= 0x8231 && internal_format <= 0x823C) || (internal_format >= 0x8D70 && internal_format <= 0x8D8F) || internal_format == 0x906F)
    return sample_t::none;
  switch (internal_format)
  {
  case 0x1901: // GL_STENCIL_INDEX
  case 0x1902: // GL_DEPTH_COMPONENT
  case 0x81A5: // GL_DEPTH_COMPONENT16
  case 0x81A6: // GL_DEPTH_COMPONENT24
  case 0x81A7: // GL_DEPTH_COMPONENT32
  case 0x84F9: // GL_DEPTH_STENCIL
  case 0x88F0: // GL_DEPTH24_STENCIL8
  case 0x8CAC: // GL_DEPTH_COMPONENT32F
  case 0x8CAD: // GL_DEPTH32F_STENCIL8
  case 0x8D48: // GL_STENCIL_INDEX8
    return sample_t::none;
  case 0x8C40: // GL_SRGB
  case 0x8C41: // GL_SRGB8
  case 0x8C42: // GL_SRGB_ALPHA
  case 0x8C43: // GL_SRGB8_ALPHA8
  case 0x8C48: // GL_COMPRESSED_SRGB
  case 0x8C49: // GL_COMPRESSED_SRGB_ALPHA
  case 0x822D: // GL_R16F
  case 0x822E: // GL_R32F
  case 0x822F: // GL_RG16F
  case 0x8230: // GL_RG32F
  case 0x881A: // GL_RGBA16F
  case 0x881B: // GL_RGB16F
  case 0x8814: // GL_RGBA32F
  case 0x8815: // GL_RGB32F
  case 0x8C3A: // GL_R11F_G11F_B10F
  case 0x8C3D: // GL_RGB9_E5
    return sample_t::linear;
  default:
    return sample_t::encoded;
  }
}
} // namespace

native_texture_t gl_texture(std::uint32_t name, std::uint32_t internal_format)
{
  native_texture_t out;
  const sample_t sample = sample_of(internal_format);
  if (!name || sample == sample_t::none)
    return out;
  out.api = render_api_t::gl;
  out.handle = reinterpret_cast<void *>(std::uintptr_t(name));
  out.encoded = sample == sample_t::encoded;
  return out;
}
} // namespace vui::ui
