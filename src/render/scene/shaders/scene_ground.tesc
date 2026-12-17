#version 450
// Ground relief (RENDER.md section 7.17): one patch per piece of a floor triangle. The control points are the whole
// triangle's corners, as scene.vert lit them, so a cut never shows in the light; the piece is in the patch's record.
// An edge is cut by its own length on screen, a function of its two ends only, so two pieces cut a shared edge alike.
#extension GL_GOOGLE_include_directive : require

layout(vertices = 3) out;

#define SH_SCENE_LIB 1
#include "scene_lib.glsl"
#include "scene_ground.glsl"

layout(location = 0) centroid in vec2 v_uv[];
layout(location = 1) in vec4 v_color[];
layout(location = 2) in vec3 v_viewpos[];
layout(location = 3) in float v_fog[];
layout(location = 4) flat in vec4 v_box[];
layout(location = 6) flat in vec2 v_setback[];
layout(location = 11) in vec4 v_lamp[];

layout(location = 0) out vec2 c_uv[];
layout(location = 1) out vec4 c_color[];
layout(location = 2) out vec3 c_pos[];
layout(location = 3) out float c_fog[];
layout(location = 4) out vec4 c_box[];
layout(location = 6) out vec2 c_setback[];
layout(location = 11) out vec4 c_lamp[];

const float kNearest = 16.0;  // the depth an edge reaching behind the eye is measured at

float EdgeLevel(vec3 a, vec3 b) {
    if (max(a.z, b.z) < kNearest) return 1.0;
    float len = length(a - b);
    // Past the fade the floor is flat.
    if (length((a + b) * 0.5) - 0.5 * len > u_gDepth.z) return 1.0;
    float z = max(min(a.z, b.z), kNearest);
    return clamp(min(len * u_gCut.x / z * u_gCut.y, len / u_gCut.z), 1.0, 64.0);
}

// Whether the piece, flat or pressed in as far as it goes, lies outside one side of the view.
bool Outside(vec3 p[3]) {
    vec3 down = mat3(u_modelView) * vec3(0.0, u_gDepth.x, 0.0);
    bvec4 allOut = bvec4(true);
    bool allNear = true;
    for (int k = 0; k < 6; ++k) {
        float unused;
        vec4 c = SceneProject(p[k % 3] + (k < 3 ? vec3(0.0) : down), unused);
        allOut = bvec4(allOut.x && c.x < -c.w, allOut.y && c.x > c.w, allOut.z && c.y < -c.w, allOut.w && c.y > c.w);
        allNear = allNear && c.z < 0.0;
    }
    return any(allOut) || allNear;
}

void main() {
    c_uv[gl_InvocationID] = v_uv[gl_InvocationID];
    c_color[gl_InvocationID] = v_color[gl_InvocationID];
    c_pos[gl_InvocationID] = v_viewpos[gl_InvocationID];
    c_fog[gl_InvocationID] = v_fog[gl_InvocationID];
    c_box[gl_InvocationID] = v_box[gl_InvocationID];
    c_setback[gl_InvocationID] = v_setback[gl_InvocationID];
    c_lamp[gl_InvocationID] = v_lamp[gl_InvocationID];
    if (gl_InvocationID == 0) {
        GroundPatch g = g_patch[gl_PrimitiveID + int(u_gCut.w + 0.5)];
        vec3 p[3];
        p[0] = GroundMix(GroundShares(g.a.yz), v_viewpos[0], v_viewpos[1], v_viewpos[2]);
        p[1] = GroundMix(GroundShares(g.b.xy), v_viewpos[0], v_viewpos[1], v_viewpos[2]);
        p[2] = GroundMix(GroundShares(g.b.zw), v_viewpos[0], v_viewpos[1], v_viewpos[2]);
        if (Outside(p)) {
            gl_TessLevelOuter[0] = 0.0;
            gl_TessLevelOuter[1] = 0.0;
            gl_TessLevelOuter[2] = 0.0;
            gl_TessLevelInner[0] = 0.0;
            return;
        }
        // Outer level i is the edge facing corner i.
        gl_TessLevelOuter[0] = EdgeLevel(p[1], p[2]);
        gl_TessLevelOuter[1] = EdgeLevel(p[2], p[0]);
        gl_TessLevelOuter[2] = EdgeLevel(p[0], p[1]);
        gl_TessLevelInner[0] = max(max(gl_TessLevelOuter[0], gl_TessLevelOuter[1]), gl_TessLevelOuter[2]);
    }
}
