# Writes a C++ header holding the UI shader as GLSL 4.10 core, for the GL renderer (G106).
#
#   cmake -DVERTEX=<slangc's vertex .glsl> -DFRAGMENT=<slangc's fragment .glsl> -DOUTPUT=<header>
#         -P embed_glsl.cmake
#
# slangc writes GLSL 4.50 and 4.60 for Vulkan, compiled with -DVUI_CLIP_Y_UP: a push-constant block,
# separate textures and a sampler, gl_VertexIndex and gl_FragCoord from the top left. This script
# turns that into what an OpenGL 4.1 core context takes, macOS's included:
#
#   - the push block is a std140 uniform block, `block_Push_0`, whose layout is the push block's;
#   - the glyph atlas is `sampler2D atlas_0`, read with texelFetch, and the image atlas is
#     `sampler2D images_0`, sampled through the texture's own filter, set by src/ui_gl.cpp; neither
#     has a binding in the source, since that takes 4.20, so the renderer sets their units;
#   - gl_VertexIndex is gl_VertexID, and gl_FragCoord counts from the top left as Vulkan's does;
#   - a varying's layout qualifier comes before `flat`, which 4.10 requires, and the vertex stage's
#     outputs take the fragment stage's names, since GL links varyings by name.
#
# Each rewrite checks it found what it rewrites and fails loudly when slangc stops writing it so.
# The header is committed, like ui_spirv.h, so a build never needs slangc.

string(ASCII 13 cr)

function(rewrite text from to what)
    string(FIND "${${text}}" "${from}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "embed_glsl: ${what} is no longer as slangc wrote it")
    endif()
    string(REPLACE "${from}" "${to}" out "${${text}}")
    set(${text} "${out}" PARENT_SCOPE)
endfunction()

foreach(stage VERTEX FRAGMENT)
    file(READ "${${stage}}" glsl)
    string(REPLACE "${cr}" "" glsl "${glsl}")
    if(NOT glsl MATCHES "^#version 4[56]0\n")
        message(FATAL_ERROR "embed_glsl: the version line is no longer as slangc wrote it")
    endif()
    string(REGEX REPLACE "^#version 4[56]0\n" "#version 410 core\n" glsl "${glsl}")
    string(REPLACE "#extension GL_EXT_samplerless_texture_functions : require\n" "" glsl "${glsl}")
    string(REPLACE "#extension GL_ARB_shader_draw_parameters : require\n" "" glsl "${glsl}")
    string(REPLACE "layout(row_major) buffer;\n" "" glsl "${glsl}")
    rewrite(glsl "layout(push_constant)\nlayout(std430) uniform block_Push_0" "layout(std140) uniform block_Push_0" "the push block")
    if(glsl MATCHES "layout\\(push_constant\\)|std430")
        message(FATAL_ERROR "embed_glsl: a push block or std430 is left")
    endif()
    # The #line directives only carry slangc's file number; they make the header longer for nothing.
    string(REGEX REPLACE "#line [0-9]+( [0-9]+)?\n" "" glsl "${glsl}")
    # Before 4.20 a layout qualifier comes before the interpolation qualifier.
    string(REGEX REPLACE "flat layout\\(location = ([0-9]+)\\)\n" "layout(location = \\1) flat\n" glsl "${glsl}")
    if(glsl MATCHES "flat layout")
        message(FATAL_ERROR "embed_glsl: a flat qualifier is still before its layout")
    endif()
    if(stage STREQUAL "VERTEX")
        # SV_VertexID is Vulkan's index less the base vertex; GL's gl_VertexID is that already.
        rewrite(glsl "gl_VertexIndex - gl_BaseVertex" "gl_VertexID" "the vertex index")
        if(glsl MATCHES "gl_VertexIndex|gl_Base|gl_InstanceIndex|texture2D|sampler|#extension")
            message(FATAL_ERROR "embed_glsl: the vertex stage reads the instance index or a texture, which the GL renderer does not give it")
        endif()
        # GL links the stages' varyings by name, not by location as Vulkan does, so each output
        # takes the name of the fragment stage's input at its location.
        string(REGEX REPLACE "entryPointParam_vertexMain_([a-z]+)_0" "v_\\1_0" glsl "${glsl}")
        if(NOT glsl MATCHES "position_[0-9]+\\[1\\] = - ")
            message(FATAL_ERROR "embed_glsl: the vertex entry does not turn y over; compile with -DVUI_CLIP_Y_UP")
        endif()
        set(vertex "${glsl}")
    else()
        rewrite(glsl "layout(binding = 0)\nuniform texture2D atlas_0;" "uniform sampler2D atlas_0;" "the glyph atlas")
        rewrite(glsl "layout(binding = 1)\nuniform texture2D images_0;" "uniform sampler2D images_0;" "the image atlas")
        rewrite(glsl "layout(binding = 2)\nuniform sampler linear_sampler_0;\n" "" "the sampler")
        rewrite(glsl "sampler2D(images_0,linear_sampler_0)" "images_0" "the image atlas's sampling")
        rewrite(glsl "#version 410 core\n" "#version 410 core\nlayout(origin_upper_left) in vec4 gl_FragCoord;\n" "the version line")
        if(glsl MATCHES "texture2D|linear_sampler|binding|#extension")
            message(FATAL_ERROR "embed_glsl: a separate texture, the sampler or a binding is left")
        endif()
        set(fragment "${glsl}")
    endif()
endforeach()

# Every input of the fragment stage is an output of the vertex stage, by name and location.
string(REGEX MATCHALL "layout\\(location = [0-9]+\\) flat\nin [a-z0-9]+ [A-Za-z0-9_]+;" inputs "${fragment}")
list(LENGTH inputs count)
if(count EQUAL 0)
    message(FATAL_ERROR "embed_glsl: the fragment stage has no inputs as slangc wrote them")
endif()
foreach(input IN LISTS inputs)
    string(REPLACE "\nin " "\nout " output "${input}")
    string(FIND "${vertex}" "${output}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "embed_glsl: the vertex stage writes no `${output}`")
    endif()
endforeach()

# MSVC takes a string literal of at most 16 KB, and longer only as adjacent pieces: each stage is
# cut into pieces of whole lines, well under that.
function(pieces glsl out)
    string(REPLACE ";" "\\;" glsl "${glsl}")
    string(REPLACE "\n" ";" lines "${glsl}")
    set(result "")
    set(piece "")
    foreach(line IN LISTS lines)
        string(LENGTH "${piece}" length)
        if(length GREATER 12000)
            string(APPEND result "  R\"glsl(${piece})glsl\"\n")
            set(piece "")
        endif()
        string(APPEND piece "${line}\n")
    endforeach()
    string(APPEND result "  R\"glsl(${piece})glsl\"")
    set(${out} "${result}" PARENT_SCOPE)
endfunction()

if(vertex MATCHES "\\)glsl\"" OR fragment MATCHES "\\)glsl\"")
    message(FATAL_ERROR "embed_glsl: the shader contains the raw string delimiter")
endif()
pieces("${vertex}" vertex_pieces)
pieces("${fragment}" fragment_pieces)

file(WRITE "${OUTPUT}" "// Generated by cmake/embed_glsl.cmake -- do not edit. Regenerate with the vui_shaders
// target (G106). Compiled by: slangc from ui.slang, -DVUI_CLIP_Y_UP -target glsl, made 4.10 core.
#pragma once

namespace vui::ui::detail::shaders
{
inline constexpr char ui_glsl_vertex[] =
${vertex_pieces};
inline constexpr char ui_glsl_fragment[] =
${fragment_pieces};
} // namespace vui::ui::detail::shaders
")
