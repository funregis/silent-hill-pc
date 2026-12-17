// Ground relief (RENDER.md section 7.17): what the two tessellation stages of a floor share. Included after #version and
// scene_lib.glsl. The data comes from scene/ground_relief.h, made once per map cell.
//
// The height of a point must come out the same in both faces of an edge. On an edge the third corner's share is
// exactly 0, every sum below then has two terms whose order does not matter, and nothing is read that only one of
// the faces knows; `precise` keeps the compiler from regrouping.

layout(std140, set = 1, binding = 2) uniform SceneGround {
    vec4 u_gDepth;  // x: the depth of the lowest texel (view units), yz: the distances it fades between, w: how much
                    // the lights see of it
    vec4 u_gCut;    // x: window pixels per view unit at depth 1, y: 1 / the pixels of a piece, z: a piece's least
                    // length (view units), w: the draw's first patch
};

struct GroundPatch {
    vec4 a;  // x: the face, yz: the first corner as shares of the face's corners 1 and 2
    vec4 b;  // xy: the second corner, zw: the third
};
struct GroundFace {
    vec4 box;            // the UV box; hi < lo = the picture repeats
    vec4 relief;         // mean luminance, gain, amount
    vec4 edgeUv[3];      // per edge k -> k + 1: the neighbour's UV at corner k and at corner k + 1
    vec4 edgeBox[3];
    vec4 edgeRelief[3];  // w: 0 the edge stays up, 1 the same picture goes on, 2 another picture
    vec4 level;          // per corner: the share of the depth it lies at
    vec4 reach;          // per corner: how far around it that holds
};
layout(std430, set = 4, binding = 0) readonly buffer GroundPatches { GroundPatch g_patch[]; };
layout(std430, set = 4, binding = 1) readonly buffer GroundFaces { GroundFace g_face[]; };

const float kGroundRim = 6.0;  // scene/ground_relief.h kGroundEdge

vec3 GroundShares(vec2 vw) { return vec3(1.0 - vw.x - vw.y, vw); }

vec3 GroundMix(vec3 t, vec3 a, vec3 b, vec3 c) {
    precise vec3 r = (t.x * a + t.y * b) + t.z * c;
    return r;
}
