#version 450
// Ground relief (RENDER.md section 7.17): a point of a floor, pressed in along the world's down by the height its picture
// shows there. Colour, fog and UV are the whole triangle's, interpolated as the plain triangle interpolates them.
#extension GL_GOOGLE_include_directive : require

// Fractional: the pieces grow and shrink smoothly as the camera moves instead of jumping.
layout(triangles, fractional_odd_spacing, ccw) in;

#define SH_SCENE_LIB 1
#include "scene_lib.glsl"
#include "scene_ground.glsl"

// The draw's own picture, as the fragment shader samples it.
layout(set = 2, binding = 0) uniform sampler2D s_tex;

layout(location = 0) in vec2 c_uv[];
layout(location = 1) in vec4 c_color[];
layout(location = 2) in vec3 c_pos[];
layout(location = 3) in float c_fog[];
layout(location = 4) in vec4 c_box[];
layout(location = 6) in vec2 c_setback[];
layout(location = 11) in vec4 c_lamp[];

layout(location = 0) centroid out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec3 v_viewpos;  // on the flat floor: the light and the shadows are worked out there
layout(location = 3) out float v_fog;
layout(location = 4) flat out vec4 v_box;
layout(location = 5) out float v_depth;
layout(location = 6) flat out vec2 v_setback;
layout(location = 10) flat out vec4 v_seam;  // scene.vert: never a seam line
layout(location = 11) out vec4 v_lamp;
layout(location = 12) out vec4 v_ground;  // xyz: from there to the drawn point, w: how much the lights see of the relief

// The texels around the point that its own luminance is measured against (read-level texels between taps): about
// 8 texels across, wider than a joint, a crack or a groove, narrower than a lid or a painted highlight.
const float kGroundLocalStep = 3.0;

// The luminance at `q` (read-level texel units), bilinear, inside the box or repeated.
float GroundLuma(vec2 q, bool boxed, vec2 lo, vec2 hi, ivec2 isz, int level) {
    if (boxed) q = clamp(q - 0.5, lo + 0.5, hi + 0.5);
    vec2 p = q - 0.5;
    ivec2 b = ivec2(floor(p));
    vec2 f = p - vec2(b);
    precise float l = 0.0;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        float w = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
        ivec2 t = boxed ? clamp(b + o, ivec2(0), isz - 1) : (((b + o) % isz) + isz) % isz;
        l += dot(texelFetch(s_tex, t, level).rgb, vec3(0.2126, 0.7152, 0.0722)) * w;
    }
    return l;
}

// The share of the depth the picture asks for at `uv`.
float GroundSink(vec2 uv, vec4 box, vec4 relief) {
    if (relief.z <= 0.0) return 0.0;
    // Read at about twice the original's resolution: a finer texel is smaller than a piece and would only flicker.
    int top = textureQueryLevels(s_tex) - 1;
    int level = clamp(int(floor(log2(max(float(textureSize(s_tex, 0).x), 1.0) / 512.0) + 0.5)), 0, max(top, 0));
    ivec2 isz = textureSize(s_tex, level);
    vec2 size = vec2(isz);
    bool boxed = box.z >= box.x;
    vec2 lo = boxed ? floor(box.xy * size) : vec2(0.0);
    vec2 hi = boxed ? max(lo, floor(box.zw * size) - 1.0) : vec2(0.0);
    precise vec2 q = uv * size;
    precise float l = GroundLuma(q, boxed, lo, hi, isz, level);
    // Measured against its surroundings, not the picture's mean: only small things (joints, cracks, a lid's rim)
    // sink, while a broad light or dark patch (a manhole lid, the shading an upscaled picture paints on it, a
    // puddle's stain) stays at one level instead of standing up from the floor around it as a blob.
    precise float around = 0.0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i)
            around += GroundLuma(q + vec2(float(i), float(j)) * kGroundLocalStep, boxed, lo, hi, isz, level);
    around /= 9.0;
    return relief.z * (1.0 - clamp(0.5 + (l - around) * relief.y, 0.0, 1.0));
}

// The share of the depth at the point `at` with the shares `t` of the face's corners.
float GroundShareAt(GroundFace f, vec3 t, vec3 at, vec2 uv) {
    precise float h = GroundSink(uv, f.box, f.relief);
    float area2 = length(cross(c_pos[1] - c_pos[0], c_pos[2] - c_pos[0]));
    for (int k = 0; k < 3; ++k) {
        int next = (k + 1) % 3, far = (k + 2) % 3;
        float off = t[far] * area2 / max(length(c_pos[next] - c_pos[k]), 1e-3);
        if (off >= kGroundRim) continue;
        precise float s = t[k] + t[next];
        precise float a = t[k] / s, b = t[next] / s;
        precise float edge = 0.0;
        int kind = int(f.edgeRelief[k].w + 0.5);
        if (kind == 1) {
            precise vec2 own = a * c_uv[k] + b * c_uv[next];
            precise vec2 other = a * f.edgeUv[k].xy + b * f.edgeUv[k].zw;
            edge = 0.5 * (GroundSink(own, f.box, f.relief) + GroundSink(other, f.edgeBox[k], f.edgeRelief[k]));
        } else if (kind == 2) {
            edge = a * f.level[k] + b * f.level[next];
        }
        float w = 1.0 - smoothstep(0.0, kGroundRim, off);
        h = h * (1.0 - w) + edge * w;
    }
    // Last, so that around a corner only the corner counts: several edges meet there.
    for (int k = 0; k < 3; ++k) {
        precise vec3 d = at - c_pos[k];
        precise float r = sqrt((d.x * d.x + d.y * d.y) + d.z * d.z);
        float w = 1.0 - smoothstep(f.reach[k], 2.0 * f.reach[k], r);
        if (w > 0.0) h = h * (1.0 - w) + f.level[k] * w;
    }
    return h;
}

void main() {
    GroundPatch g = g_patch[gl_PrimitiveID + int(u_gCut.w + 0.5)];
    vec3 t = GroundMix(gl_TessCoord, GroundShares(g.a.yz), GroundShares(g.b.xy), GroundShares(g.b.zw));
    vec3 at = GroundMix(t, c_pos[0], c_pos[1], c_pos[2]);
    precise vec2 uv = (t.x * c_uv[0] + t.y * c_uv[1]) + t.z * c_uv[2];

    precise float away = sqrt((at.x * at.x + at.y * at.y) + at.z * at.z);
    precise float fade = 1.0 - smoothstep(u_gDepth.y, u_gDepth.z, away);
    precise float sink = 0.0;
    if (fade > 0.0) sink = GroundShareAt(g_face[int(g.a.x + 0.5)], t, at, uv) * fade * u_gDepth.x;
    // The world's down (y) in view space.
    vec3 down = mat3(u_modelView) * vec3(0.0, 1.0, 0.0);
    precise vec3 drawn = at + down * sink;

    v_viewpos = at;
    v_ground = vec4(down * sink, u_gDepth.w * fade);
    v_uv = uv;
    v_color = (t.x * c_color[0] + t.y * c_color[1]) + t.z * c_color[2];
    v_lamp = (t.x * c_lamp[0] + t.y * c_lamp[1]) + t.z * c_lamp[2];
    v_fog = (t.x * c_fog[0] + t.y * c_fog[1]) + t.z * c_fog[2];
    v_box = c_box[0];
    v_setback = c_setback[0];
    v_seam = vec4(0.0);
    gl_Position = SceneProject(drawn, v_depth);
}
