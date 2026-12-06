// The toolkit's primitive pipeline (PLAN.md, "Rendering"; G26, G39). One instanced quad per
// primitive. A shape is computed analytically per pixel: a rounded rectangle with per-corner radii
// and an optional border, or with blur > 0 a Gaussian-blurred one, which is a shadow. Coverage --
// glyphs and icons -- is read from the atlas texel for texel, one texel per pixel. A segment is a
// line, by its distance, mitred against its neighbours or round at its ends; an area is the region
// under one, for a filled plot (G41, G44); a heatmap is a grid of atlas values through viridis; an
// image is the image atlas sampled bilinearly, with rounded corners if asked (G55); a pixels prim is
// a solid rectangle on whole pixels from a rounded anchor, as coverage is placed (G74).
//
// The compiled SPIR-V is committed as ui_spirv.h (G25); `cmake --build <dir> --target
// vui_shaders` regenerates it, and needs slangc only then. The interface below -- attribute
// locations, the push constant block and its offsets -- is what src/ui_vulkan.cpp binds, so a change
// here is a change there.

struct Prim
{
    [[vk::location(0)]] float4 rect : RECT;          // x, y, width, height; logical units
    [[vk::location(1)]] float4 radii : RADII;        // top-left, top-right, bottom-right, bottom-left
    [[vk::location(2)]] float4 fill : FILL;          // sRGB, straight alpha
    [[vk::location(3)]] float4 border_color : BORDER;
    [[vk::location(4)]] float2 params : PARAMS;      // border width, blur sigma
    [[vk::location(5)]] uint kind : KIND;            // 0 shape, 1 coverage, 2 segment, 3 area, 4 heatmap, 5 image, 6 pixels, 7 texture (prim_kind_t)
};

struct Push
{
    float2 origin;      // the run's origin, logical units
    float2 scale;       // framebuffer pixels per logical unit
    float2 target;      // framebuffer size in pixels
    float encode_srgb;  // 1 when the target is UNORM and the shader must encode
    float zoom;         // the run's own scale: what is drawn is this many times its layout size
};

[[vk::push_constant]] ConstantBuffer<Push> push;
// A point of a prim, logical units in its run, to framebuffer pixels.
float2 at(float2 p)
{
    return (push.origin + p * push.zoom) * push.scale;
}

// The glyph atlas: one channel of coverage, read with Load, so no sampler.
[[vk::binding(0, 0)]] Texture2D<float> atlas;
// The image atlas: sRGB RGBA with straight alpha, so a sample is linear; read through a bilinear,
// clamping sampler (G55). For a texture prim's draw the renderer binds the program's own texture
// here instead (G107).
[[vk::binding(1, 0)]] Texture2D<float4> images;
[[vk::binding(2, 0)]] SamplerState linear_sampler;

struct Varyings
{
    float4 position : SV_Position;
    nointerpolation float4 box : BOX;        // centre and half size, pixels
    nointerpolation float4 radii : RADII;    // pixels
    nointerpolation float4 fill : FILL;      // linear, premultiplied
    nointerpolation float4 border : BORDER;  // linear, premultiplied
    nointerpolation float2 params : PARAMS;  // border width and blur, pixels
    nointerpolation float4 glyph : GLYPH;    // atlas texel minus pixel (xy); the kind (z)
};

float3 to_linear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float3 to_srgb(float3 c)
{
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float4 premultiplied_linear(float4 c)
{
    return float4(to_linear(c.rgb) * c.a, c.a);
}

[shader("vertex")]
#if defined(VUI_CLIP_Y_UP)
// Direct3D and Metal (G92): clip space's y points up there, while the framebuffer's origin, which
// scissors and the fragment shader's position use, stays at the top left. The entry point turns y
// over around the body below, which is left exactly as Vulkan compiles it; without the define not
// a token of this file changes, so the SPIR-V and the WGSL stay as they are.
Varyings vertexMain(Prim prim, uint vertex : SV_VertexID)
{
    Varyings out = vertex_of(prim, vertex);
    out.position.y = -out.position.y;
#if defined(VUI_QUADS_IN_TARGET)
    // GL (G106): no corner lies outside the target. Every quad but a segment's is an upright
    // rectangle and nothing is interpolated across a prim, so cut to the target it covers the same
    // pixels and gives them the same colour, and no triangle is left for the driver to clip. Apple's
    // software GL, which CI draws with, lost one of the two triangles of a quad that it had to clip.
    if (prim.kind != 2)
        out.position.xy = clamp(out.position.xy, -1.0, 1.0);
#endif
    return out;
}

Varyings vertex_of(Prim prim, uint vertex)
#else
// SV_VulkanVertexID, not SV_VertexID: Slang makes the latter zero-based by subtracting BaseVertex,
// which needs DrawParameters and so SPIR-V 1.3, and the renderer asks for Vulkan 1.0. Every draw
// starts at vertex 0, so the two are the same number.
Varyings vertexMain(Prim prim, uint vertex : SV_VulkanVertexID)
#endif
{
    // Two triangles: 0 1 2, 2 1 3 over the corners (0,0) (1,0) (0,1) (1,1).
    const uint corner_index = vertex < 3 ? vertex : (vertex == 3 ? 2 : (vertex == 4 ? 1 : 3));
    const float2 corner = float2(float(corner_index & 1), float(corner_index >> 1));

    const float2 scale = push.scale;
    Varyings out;
    if (prim.kind == 1 || prim.kind == 6)
    {
        // Coverage: the anchor on a whole pixel, the rectangle at its offset from it, one texel per
        // pixel. Rounding the shared anchor rather than each glyph keeps the spacing.
        // A glyph keeps its pixel size in a scaled run; only its anchor moves (G45). A pixels prim is
        // placed the same way and filled solid, so its edges are whole pixels (G74).
        const float2 anchor = floor(at(prim.rect.xy) + 0.5);
        const float2 top_left = anchor + prim.radii.zw;
        out.position = float4((top_left + corner * prim.rect.zw) / push.target * 2.0 - 1.0, 0.0, 1.0);
        out.box = float4(0.0);
        out.radii = float4(0.0);
        out.fill = premultiplied_linear(prim.fill);
        out.border = float4(0.0);
        out.params = float2(0.0);
        out.glyph = float4(prim.radii.xy - top_left, float(prim.kind), 0.0);
        return out;
    }
    if (prim.kind == 2)
    {
        // A segment: a quad along it, reaching a pixel past its sides, past a round end, and past
        // a mitred end as far as the join plane can lean -- which the mitre limit bounds.
        const float2 a = at(prim.rect.xy);
        const float2 b = at(prim.radii.xy);
        const float half_width = 0.5 * prim.params.x * push.zoom * scale.x;
        const float2 d = b - a;
        const float len = length(d);
        const float2 along = len > 1e-4 ? d / len : float2(1.0, 0.0);
        const float2 side = float2(-along.y, along.x);
        const float reach = max(half_width, 0.5) + 1.0;
        const float2 n0 = prim.radii.zw;
        const float2 n1 = prim.border_color.xy;
        const float c0 = abs(dot(n0, along));
        const float c1 = abs(dot(n1, along));
        const float end0 = dot(n0, n0) > 0.0 ? reach * sqrt(max(1.0 - c0 * c0, 0.0)) / max(c0, 0.2) + 1.0 : reach;
        const float end1 = dot(n1, n1) > 0.0 ? reach * sqrt(max(1.0 - c1 * c1, 0.0)) / max(c1, 0.2) + 1.0 : reach;
        const float2 pixel = (corner.x < 0.5 ? a - along * end0 : b + along * end1) + side * (corner.y < 0.5 ? -reach : reach);
        out.position = float4(pixel / push.target * 2.0 - 1.0, 0.0, 1.0);
        out.box = float4(a, b);
        out.radii = float4(n0, n1);
        out.fill = premultiplied_linear(prim.fill);
        // The ends as given, in logical units: what the join planes are tested against.
        out.border = float4(prim.rect.xy, prim.radii.xy);
        out.params = float2(half_width, 0.0);
        out.glyph = float4(0.0, 0.0, 2.0, 0.0);
        return out;
    }
    if (prim.kind == 3)
    {
        // An area: a pixel wider than x0 to x1 on either side, and a pixel above the line's higher
        // end for its antialiased edge. Which pixels are its own the fragment shader decides.
        const float x0 = at(prim.rect.xy).x;
        const float x1 = at(prim.radii.xy).x;
        const float y0 = at(prim.rect.xy).y;
        const float y1 = at(prim.radii.xy).y;
        const float bottom = at(float2(0.0, prim.radii.z)).y;
        const float2 pixel = float2(corner.x < 0.5 ? x0 - 1.0 : x1 + 1.0, corner.y < 0.5 ? min(y0, y1) - 1.0 : bottom);
        out.position = float4(pixel / push.target * 2.0 - 1.0, 0.0, 1.0);
        out.box = float4(x0, y0, x1, y1);
        // The ends across as given, in logical units and untouched by arithmetic: what the
        // fragment shader tests a pixel against, so neighbours test against the same number.
        out.radii = float4(bottom, prim.rect.x, prim.radii.x, 0.0);
        out.fill = premultiplied_linear(prim.fill);
        out.border = float4(0.0);
        out.params = float2(0.0);
        out.glyph = float4(0.0, 0.0, 3.0, 0.0);
        return out;
    }
    if (prim.kind == 5 || prim.kind == 7)
    {
        // An image: its rectangle, the box it rounds, and where its texels are. A texture of the
        // program's own is placed the same way; its texels are named in texture coordinates, and
        // it says how its alpha is read and whether its colour is still encoded (G107).
        const float2 low = at(prim.rect.xy);
        const float2 size = prim.rect.zw * push.zoom * scale;
        const float2 pixel = low + corner * size;
        out.position = float4(pixel / push.target * 2.0 - 1.0, 0.0, 1.0);
        const float2 half_size = size * 0.5;
        out.box = float4(low + half_size, half_size);
        out.radii = float4(min(prim.params.x * push.zoom * scale.x, min(half_size.x, half_size.y)));
        out.fill = float4(1.0, 1.0, 1.0, prim.fill.a);
        out.border = prim.radii;
        out.params = prim.kind == 7 ? prim.border_color.xy : float2(0.0);
        out.glyph = float4(0.0, 0.0, float(prim.kind), 0.0);
        return out;
    }
    if (prim.kind == 4)
    {
        // A heatmap: its rectangle, and where its cells are in the atlas.
        const float2 low = at(prim.rect.xy);
        const float2 pixel = low + corner * prim.rect.zw * push.zoom * scale;
        out.position = float4(pixel / push.target * 2.0 - 1.0, 0.0, 1.0);
        out.box = float4(0.0);
        out.radii = prim.radii;
        out.fill = premultiplied_linear(prim.fill);
        out.border = prim.rect;
        out.params = float2(0.0);
        out.glyph = float4(0.0, 0.0, 4.0, 0.0);
        return out;
    }
    const float sigma = prim.params.y * push.zoom * scale.x;
    // A pixel of room for the antialiased edge, three sigmas for a shadow's tail.
    const float pad = 1.0 + 3.0 * sigma;
    const float2 low = at(prim.rect.xy);
    const float2 size = prim.rect.zw * push.zoom * scale;
    const float2 pixel = low - pad + corner * (size + 2.0 * pad);

    out.position = float4(pixel / push.target * 2.0 - 1.0, 0.0, 1.0);
    const float2 half_size = size * 0.5;
    out.box = float4(low + half_size, half_size);
    out.radii = min(prim.radii * push.zoom * scale.x, min(half_size.x, half_size.y));
    out.fill = premultiplied_linear(prim.fill);
    out.border = premultiplied_linear(prim.border_color);
    out.params = float2(prim.params.x * push.zoom * scale.x, sigma);
    out.glyph = float4(0.0);
    return out;
}

// Signed distance to a rounded box centred on the origin, y down, a radius per corner.
float rounded_box(float2 p, float2 half_size, float4 radii)
{
    const float r = p.x > 0.0 ? (p.y > 0.0 ? radii.z : radii.y) : (p.y > 0.0 ? radii.w : radii.x);
    const float2 q = abs(p) - half_size + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

// Which side of a join plane a pixel is on: through `at`, normal `n`, all in logical units. Both
// segments meeting at a joint carry the same numbers, and with nothing fused or reordered the same
// pixel gives the same answer in both, so exactly one of them draws it (G44).
float plane_side(float2 q, float2 at, float2 n)
{
    precise float dx = q.x - at.x;
    precise float dy = q.y - at.y;
    precise float side = dx * n.x + dy * n.y;
    return side;
}

// Viridis, as a polynomial fit (Matt Zucker's), sRGB out.
float3 viridis(float t)
{
    const float3 c0 = float3(0.2777273272234177, 0.005407344544966578, 0.3340998053353061);
    const float3 c1 = float3(0.1050930431085774, 1.404613529898575, 1.384590162594685);
    const float3 c2 = float3(-0.3308618287255563, 0.214847559468213, 0.09509516302823659);
    const float3 c3 = float3(-4.634230498983486, -5.799100973351585, -19.33244095627987);
    const float3 c4 = float3(6.228269936347081, 14.17993336680509, 56.69055260068105);
    const float3 c5 = float3(4.776384997670288, -13.74514537774601, -65.35303263337234);
    const float3 c6 = float3(-5.435455855934631, 4.645852612178535, 26.3124352495832);
    return c0 + t * (c1 + t * (c2 + t * (c3 + t * (c4 + t * (c5 + t * c6)))));
}

float erf_approx(float x)
{
    const float s = sign(x);
    const float a = abs(x);
    float t = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    t *= t;
    return s - s / (t * t);
}

[shader("fragment")]
float4 fragmentMain(Varyings v) : SV_Target
{
    float4 color;
    if (v.glyph.z > 6.5)
    {
        // A texture of the program's own, bound where the image atlas is for this draw (G107). The
        // part shown is in texture coordinates and may run backwards; a sample is kept half a texel
        // inside it, so the filter never reads past the part's own edge.
        const float2 p = v.position.xy;
        const float2 uv = (p - (v.box.xy - v.box.zw)) / (2.0 * v.box.zw);
        uint width, height;
        images.GetDimensions(width, height);
        const float2 half_texel = 0.5 / float2(float(width), float(height));
        const float2 first = v.border.xy;
        const float2 last = v.border.xy + v.border.zw;
        // A part narrower than a texel has no such inside: it is read at its middle.
        const float2 middle = 0.5 * (first + last);
        const float2 low = min(min(first, last) + half_texel, middle);
        const float2 high = max(max(first, last) - half_texel, middle);
        const float4 c = images.SampleLevel(linear_sampler, clamp(first + uv * v.border.zw, low, high), 0.0);
        // params.x is how alpha is read: 0 opaque, 1 premultiplied, 2 straight. params.y is 1 when
        // the colour is still sRGB-encoded, which is decoded with alpha taken out of it.
        float alpha = c.a;
        float3 rgb = c.rgb;
        if (v.params.x < 0.5)
            alpha = 1.0;
        else if (v.params.x < 1.5)
            rgb = alpha > 0.0 ? rgb / alpha : float3(0.0);
        if (v.params.y > 0.5)
            rgb = to_linear(rgb);
        float mask = 1.0;
        if (v.radii.x > 0.0)
            mask = saturate(0.5 - rounded_box(p - v.box.xy, v.box.zw, v.radii));
        color = float4(rgb * alpha, alpha) * (v.fill.a * mask);
    }
    else if (v.glyph.z > 5.5)
    {
        // Pixels: the rasterizer's own edges are whole pixels, so every covered pixel is wholly in.
        color = v.fill;
    }
    else if (v.glyph.z > 4.5)
    {
        // The texel this pixel's centre maps to, kept half a texel inside the image so the filter
        // reads its own border and never a neighbour's.
        const float2 p = v.position.xy;
        const float2 uv = (p - (v.box.xy - v.box.zw)) / (2.0 * v.box.zw);
        const float2 texel = clamp(v.border.xy + uv * v.border.zw, v.border.xy + 0.5, v.border.xy + v.border.zw - 0.5);
        uint width, height;
        images.GetDimensions(width, height);
        const float4 c = images.SampleLevel(linear_sampler, texel / float2(float(width), float(height)), 0.0);
        float mask = 1.0;
        if (v.radii.x > 0.0)
            mask = saturate(0.5 - rounded_box(p - v.box.xy, v.box.zw, v.radii));
        color = float4(c.rgb * c.a, c.a) * (v.fill.a * mask);
    }
    else if (v.glyph.z > 3.5)
    {
        // A heatmap cell, nearest-sampled: which cell this pixel's centre is in, in logical units.
        const float2 q = (v.position.xy / push.scale - push.origin) / push.zoom;
        const float2 cell = clamp(floor((q - v.border.xy) / v.border.zw * v.radii.zw), float2(0.0), v.radii.zw - 1.0);
        const float t = atlas.Load(int3(int2(v.radii.xy + cell), 0));
        color = float4(to_linear(saturate(viridis(t))), 1.0) * v.fill.a;
    }
    else if (v.glyph.z > 2.5)
    {
        // Under the line from (x0, y0) to (x1, y1), above the bottom. Across, a pixel is this
        // area's when its centre, in the run's logical units, is in [x0, x1): neighbours share that
        // x exactly, and this pixel's x is the same arithmetic in both, so each pixel is drawn by
        // exactly one of them. The rasterizer's own edges cannot promise that -- the driver may
        // fuse the vertex arithmetic differently for two vertices meant to coincide (G41). Along
        // the line the distance is measured square to it, so a steep stretch is as soft as a flat
        // one.
        const float2 p = v.position.xy;
        const float across = (p.x / push.scale.x - push.origin.x) / push.zoom;
        if (across < v.radii.y || across >= v.radii.z)
            discard;
        const float run = v.box.z - v.box.x;
        const float slope = (v.box.w - v.box.y) / run;
        const float line_y = v.box.y + slope * (p.x - v.box.x);
        const float below = (p.y - line_y) * rsqrt(1.0 + slope * slope);
        color = v.fill * saturate(below + 0.5) * saturate(v.radii.x - p.y + 0.5);
    }
    else if (v.glyph.z > 1.5)
    {
        // A mitred end owns what is past its join plane on its own side, and its neighbour the
        // rest; there the distance is square to the line, which makes the mitre. A round end is
        // the distance to the end point. Thinner than a pixel, the line is drawn a pixel wide and
        // faded by how much thinner.
        const float2 p = v.position.xy;
        const bool has_start = v.radii.x != 0.0 || v.radii.y != 0.0;
        const bool has_end = v.radii.z != 0.0 || v.radii.w != 0.0;
        if (has_start || has_end)
        {
            precise float qx = (p.x / push.scale.x - push.origin.x) / push.zoom;
            precise float qy = (p.y / push.scale.y - push.origin.y) / push.zoom;
            const float2 q = float2(qx, qy);
            if (has_start && plane_side(q, v.border.xy, v.radii.xy) < 0.0)
                discard;
            if (has_end && plane_side(q, v.border.zw, v.radii.zw) >= 0.0)
                discard;
        }
        const float2 pa = p - v.box.xy;
        const float2 ba = v.box.zw - v.box.xy;
        const float length2 = dot(ba, ba);
        const float t = length2 > 1e-6 ? dot(pa, ba) / length2 : 0.0;
        float distance;
        if (length2 <= 1e-6 || (t < 0.0 && !has_start))
            distance = length(pa);
        else if (t > 1.0 && !has_end)
            distance = length(p - v.box.zw);
        else
            distance = abs(pa.x * ba.y - pa.y * ba.x) * rsqrt(length2);
        const float half_width = max(v.params.x, 0.5);
        color = v.fill * (saturate(half_width + 0.5 - distance) * (v.params.x / half_width));
    }
    else if (v.glyph.z > 0.5)
    {
        // Coverage blended in linear space (G27).
        const int2 texel = int2(floor(v.position.xy) + v.glyph.xy);
        color = v.fill * atlas.Load(int3(texel, 0));
    }
    else if (v.params.y > 0.0)
    {
        // A shadow: the box's coverage convolved with a Gaussian, approximated through the distance.
        const float d = rounded_box(v.position.xy - v.box.xy, v.box.zw, v.radii);
        color = v.fill * (0.5 - 0.5 * erf_approx(d / (1.41421356 * v.params.y)));
    }
    else
    {
        const float d = rounded_box(v.position.xy - v.box.xy, v.box.zw, v.radii);
        const float outer = saturate(0.5 - d);
        const float inner = v.params.x > 0.0 ? saturate(0.5 - (d + v.params.x)) : 1.0;
        color = lerp(v.border, v.fill, inner) * outer;
    }
    if (push.encode_srgb > 0.5 && color.a > 0.0)
        color.rgb = to_srgb(color.rgb / color.a) * color.a;
    return color;
}
