#version 450

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec4 in_color;
layout(location = 3) in vec4 in_uv01;
layout(location = 4) in vec4 in_uv23;
layout(location = 5) in vec4 in_uv45;
layout(location = 6) in vec4 in_uv67;

struct GxLightGpu {
    vec4 color;
    vec4 pos;
    vec4 dir;
    vec4 cos_att;
    vec4 dist_att;
};

layout(set = 0, binding = 0) uniform GxCameraUbo {
    mat4 mvp;
    mat4 modelview;
    mat4 normal_mat;
    vec4 light_dir_intensity; // xyz = view-space light dir, w = intensity (viewer fallback)
    vec4 ambient_color[2];
    vec4 mat_color[2];
    uvec4 draw_flags;         // x: has_vtx_color, y: env_map_uv1, z: debug_mode, w: flags/dst_alpha
    uvec4 chan_ctrl;          // x: COLOR0CNTRL, y: COLOR1CNTRL, z: ALPHA0CNTRL, w: ALPHA1CNTRL
    GxLightGpu lights[8];
} u_cam;

layout(location = 0) out vec3 v_view_normal;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_uv01;
layout(location = 3) out vec4 v_uv23;
layout(location = 4) out vec4 v_uv45;
layout(location = 5) out vec4 v_uv67;
layout(location = 6) out float v_view_depth;
layout(location = 7) out vec3 v_view_pos;

void main() {
    vec4 view_pos = u_cam.modelview * vec4(in_pos, 1.0);
    gl_Position = u_cam.mvp * vec4(in_pos, 1.0);

    vec3 n = mat3(u_cam.normal_mat) * in_normal;
    float nlen = length(n);
    v_view_normal = nlen > 1e-5 ? (n / nlen) : vec3(0.0, 1.0, 0.0);
    v_color = in_color;
    v_uv01 = vec4(in_uv01.xy, (u_cam.draw_flags.y != 0u) ? (v_view_normal.xy * 0.5 + 0.5) : in_uv01.zw);
    v_uv23 = in_uv23;
    v_uv45 = in_uv45;
    v_uv67 = in_uv67;
    v_view_depth = -view_pos.z;
    v_view_pos = view_pos.xyz;
}
