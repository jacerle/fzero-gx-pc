#version 450

layout(location = 0) in vec3 v_view_normal;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_uv01;
layout(location = 3) in vec4 v_uv23;
layout(location = 4) in vec4 v_uv45;
layout(location = 5) in vec4 v_uv67;
layout(location = 6) in float v_view_depth;
layout(location = 7) in vec3 v_view_pos;

layout(location = 0) out vec4 out_color;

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
    vec4 light_dir_intensity;
    vec4 ambient_color[2];
    vec4 mat_color[2];
    uvec4 draw_flags;         // x: has_vtx_color, y: env_map_uv1, z: debug_mode, w: flags/dst_alpha
    uvec4 chan_ctrl;          // x: COLOR0CNTRL, y: COLOR1CNTRL, z: ALPHA0CNTRL, w: ALPHA1CNTRL
    GxLightGpu lights[8];
} u_cam;

layout(set = 0, binding = 1) uniform GxTevUbo {
    uvec4 counts_and_alpha;   // x: num_stages, y: comp0 | (comp1<<4) | (alpha_op<<8), z: fog_type, w: flags (b0:tex, b1:lit, b2:fog)
    vec4 alpha_refs_fog;      // x: ref0, y: ref1, z: fog_start_z, w: fog_end_z
    vec4 fog_color;
    vec4 tev_regs[4];
    vec4 konst_regs[4];
    uvec4 swap_tables[4];
    uvec4 stage_color[16];    // x: a|(b<<8)|(c<<16)|(d<<24), y: op|(bias<<4)|(scale<<8)|(clamp<<12)|(out_reg<<16), z: tex_map|(tex_coord<<8)|(ras_chan<<16)|(kcolor_sel<<24), w: ras_swap|(tex_swap<<8)
    uvec4 stage_alpha[16];    // x: a|(b<<8)|(c<<16)|(d<<24), y: op|(bias<<4)|(scale<<8)|(clamp<<12)|(out_reg<<16), z: kalpha_sel, w: 0
    uvec4 ind_counts;         // x: num_ind_stages, y: iref, z: ss0, w: ss1
    vec4 ind_mtx[6];          // 3 matrices x 2 rows: [m00, m01, m02, scale_factor], [m10, m11, m12, 0]
    uvec4 stage_ind[4];       // 16 raw 21-bit IND_CMD words packed 4 per uvec4
    vec4 fog_bp_params;       // x: fog_a, y: fog_b_mag, z: exp2(24 - fog_b_shf), w: fog_c
    vec4 fog_range_params;    // x: enable (0/1), y: center_px, z: efb_w / fb_w, w: from_bp (0/1)
    vec4 fog_range_table[3];  // r[0..9] / 256.0 packed across 3 vec4s
} u_tev;

layout(set = 1, binding = 0) uniform sampler2D u_tex[8];

vec4 sample_tex_slot(uint slot, vec2 uv) {
    if (slot == 0u) return texture(u_tex[0], uv);
    if (slot == 1u) return texture(u_tex[1], uv);
    if (slot == 2u) return texture(u_tex[2], uv);
    if (slot == 3u) return texture(u_tex[3], uv);
    if (slot == 4u) return texture(u_tex[4], uv);
    if (slot == 5u) return texture(u_tex[5], uv);
    if (slot == 6u) return texture(u_tex[6], uv);
    if (slot == 7u) return texture(u_tex[7], uv);
    return vec4(1.0);
}

vec2 tex_size_slot(uint slot) {
    if (slot == 0u) return vec2(textureSize(u_tex[0], 0));
    if (slot == 1u) return vec2(textureSize(u_tex[1], 0));
    if (slot == 2u) return vec2(textureSize(u_tex[2], 0));
    if (slot == 3u) return vec2(textureSize(u_tex[3], 0));
    if (slot == 4u) return vec2(textureSize(u_tex[4], 0));
    if (slot == 5u) return vec2(textureSize(u_tex[5], 0));
    if (slot == 6u) return vec2(textureSize(u_tex[6], 0));
    if (slot == 7u) return vec2(textureSize(u_tex[7], 0));
    return vec2(1.0);
}

uint get_stage_ind_cmd(uint s) {
    uvec4 v = u_tev.stage_ind[s >> 2];
    uint lane = s & 3u;
    if (lane == 0u) return v.x;
    if (lane == 1u) return v.y;
    if (lane == 2u) return v.z;
    return v.w;
}

float apply_ind_wrap(float coord_px, uint wrap_mode) {
    if (wrap_mode == 0u) return coord_px;
    if (wrap_mode == 6u) return 0.0;
    float period = float(256u >> (wrap_mode - 1u));
    return mod(coord_px, period);
}

vec2 pick_uv(uint coord) {
    if (coord == 0u) return v_uv01.xy;
    if (coord == 1u) return v_uv01.zw;
    if (coord == 2u) return v_uv23.xy;
    if (coord == 3u) return v_uv23.zw;
    if (coord == 4u) return v_uv45.xy;
    if (coord == 5u) return v_uv45.zw;
    if (coord == 6u) return v_uv67.xy;
    if (coord == 7u) return v_uv67.zw;
    return v_uv01.xy;
}

vec4 apply_swap(vec4 c, uvec4 sw) {
    float arr[4] = float[4](c.r, c.g, c.b, c.a);
    return vec4(arr[min(sw.x, 3u)], arr[min(sw.y, 3u)], arr[min(sw.z, 3u)], arr[min(sw.w, 3u)]);
}

vec3 eval_konst_rgb(uint sel) {
    if (sel <= 7u) {
        float f = float(8u - sel) / 8.0;
        return vec3(f);
    }
    if (sel >= 12u && sel <= 15u) return u_tev.konst_regs[sel - 12u].rgb;
    if (sel >= 16u && sel <= 19u) return vec3(u_tev.konst_regs[sel - 16u].r);
    if (sel >= 20u && sel <= 23u) return vec3(u_tev.konst_regs[sel - 20u].g);
    if (sel >= 24u && sel <= 27u) return vec3(u_tev.konst_regs[sel - 24u].b);
    if (sel >= 28u && sel <= 31u) return vec3(u_tev.konst_regs[sel - 28u].a);
    return vec3(1.0);
}

float eval_konst_alpha(uint sel) {
    if (sel <= 7u) return float(8u - sel) / 8.0;
    if (sel >= 16u && sel <= 19u) return u_tev.konst_regs[sel - 16u].r;
    if (sel >= 20u && sel <= 23u) return u_tev.konst_regs[sel - 20u].g;
    if (sel >= 24u && sel <= 27u) return u_tev.konst_regs[sel - 24u].b;
    if (sel >= 28u && sel <= 31u) return u_tev.konst_regs[sel - 28u].a;
    return 1.0;
}

vec3 pick_color_arg(uint arg, vec4 regs[4], vec4 tex, vec4 ras, vec3 konst) {
    if (arg == 0u) return regs[0].rgb;
    if (arg == 1u) return vec3(regs[0].a);
    if (arg == 2u) return regs[1].rgb;
    if (arg == 3u) return vec3(regs[1].a);
    if (arg == 4u) return regs[2].rgb;
    if (arg == 5u) return vec3(regs[2].a);
    if (arg == 6u) return regs[3].rgb;
    if (arg == 7u) return vec3(regs[3].a);
    if (arg == 8u) return tex.rgb;
    if (arg == 9u) return vec3(tex.a);
    if (arg == 10u) return ras.rgb;
    if (arg == 11u) return vec3(ras.a);
    if (arg == 12u) return vec3(1.0);
    if (arg == 13u) return vec3(0.5);
    if (arg == 14u) return konst;
    return vec3(0.0);
}

float pick_alpha_arg(uint arg, vec4 regs[4], vec4 tex, vec4 ras, float konst_a) {
    if (arg == 0u) return regs[0].a;
    if (arg == 1u) return regs[1].a;
    if (arg == 2u) return regs[2].a;
    if (arg == 3u) return regs[3].a;
    if (arg == 4u) return tex.a;
    if (arg == 5u) return ras.a;
    if (arg == 6u) return konst_a;
    return 0.0;
}

float bias_val(uint b) {
    if (b == 1u) return 0.5;
    if (b == 2u) return -0.5;
    return 0.0;
}

float scale_val(uint s) {
    if (s == 1u) return 2.0;
    if (s == 2u) return 4.0;
    if (s == 3u) return 0.5;
    return 1.0;
}

bool eval_compare(float a, float ref_v, uint cmp) {
    if (cmp == 0u) return false;
    if (cmp == 1u) return a < ref_v;
    if (cmp == 2u) return abs(a - ref_v) < (0.5 / 255.0);
    if (cmp == 3u) return a <= ref_v;
    if (cmp == 4u) return a > ref_v;
    if (cmp == 5u) return abs(a - ref_v) >= (0.5 / 255.0);
    if (cmp == 6u) return a >= ref_v;
    return true;
}

float eval_gx_light_factor(uint ctrl, GxLightGpu l, vec3 n, vec3 view_pos) {
    uint diff_fn = (ctrl >> 7) & 3u;
    bool attn_en = ((ctrl >> 9) & 1u) != 0u;
    bool attn_sel = ((ctrl >> 10) & 1u) != 0u;

    if (attn_en && !attn_sel) {
        // GX_AF_SPEC: specular highlight using light.dir (light dir) and light.pos (half-angle)
        float s = 0.0;
        if (dot(n, l.dir.xyz) >= 0.0) {
            float hlen = length(l.pos.xyz);
            vec3 h = (hlen > 1e-5) ? (l.pos.xyz / hlen) : vec3(0.0, 0.0, 1.0);
            s = max(0.0, dot(n, h));
        }
        float c_att = max(0.0, l.cos_att.x + l.cos_att.y * s + l.cos_att.z * s * s);
        float d_att = l.dist_att.x + l.dist_att.y * s + l.dist_att.z * s * s;
        return c_att / max(d_att, 1e-6);
    }

    vec3 lvec = l.pos.xyz - view_pos;
    float dist2 = dot(lvec, lvec);
    float dist = sqrt(dist2);
    vec3 ldir = (dist > 1e-6) ? (lvec / dist) : vec3(0.0, 1.0, 0.0);

    float diff = 1.0;
    if (diff_fn == 1u) {
        diff = dot(n, ldir);
    } else if (diff_fn == 2u) {
        diff = max(0.0, dot(n, ldir));
    }

    float att = 1.0;
    if (attn_en) {
        float cos_a = max(0.0, dot(ldir, l.dir.xyz));
        float c_att = max(0.0, l.cos_att.x + l.cos_att.y * cos_a + l.cos_att.z * cos_a * cos_a);
        float d_att = l.dist_att.x + l.dist_att.y * dist + l.dist_att.z * dist2;
        att = c_att / max(d_att, 1e-6);
    }
    return att * diff;
}

vec4 eval_gx_channel(uint ch, vec3 n, vec3 view_pos, bool vtx_has_color, bool viewer_lit) {
    uint c_ctrl = (ch == 0u) ? u_cam.chan_ctrl.x : u_cam.chan_ctrl.y;
    uint a_ctrl = (ch == 0u) ? u_cam.chan_ctrl.z : u_cam.chan_ctrl.w;
    vec4 mat_reg = u_cam.mat_color[ch];
    vec4 amb_reg = u_cam.ambient_color[ch];

    vec3 mat_rgb = (((c_ctrl & 1u) != 0u) && vtx_has_color) ? v_color.rgb : mat_reg.rgb;
    float mat_a = (((a_ctrl & 1u) != 0u) && vtx_has_color) ? v_color.a : mat_reg.a;

    vec4 out_c;
    if (viewer_lit && (((c_ctrl >> 1) & 1u) != 0u)) {
        vec3 lacc = ((((c_ctrl >> 6) & 1u) != 0u) && vtx_has_color) ? v_color.rgb : amb_reg.rgb;
        uint mask = ((c_ctrl >> 2) & 0xFu) | (((c_ctrl >> 11) & 0xFu) << 4);
        for (uint i = 0u; i < 8u; ++i) {
            if ((mask & (1u << i)) == 0u) continue;
            float f = eval_gx_light_factor(c_ctrl, u_cam.lights[i], n, view_pos);
            lacc += f * u_cam.lights[i].color.rgb;
        }
        out_c.rgb = clamp(lacc, vec3(0.0), vec3(1.0)) * mat_rgb;
    } else {
        out_c.rgb = mat_rgb;
    }

    if (viewer_lit && (((a_ctrl >> 1) & 1u) != 0u)) {
        float lacc_a = ((((a_ctrl >> 6) & 1u) != 0u) && vtx_has_color) ? v_color.a : amb_reg.a;
        uint mask = ((a_ctrl >> 2) & 0xFu) | (((a_ctrl >> 11) & 0xFu) << 4);
        for (uint i = 0u; i < 8u; ++i) {
            if ((mask & (1u << i)) == 0u) continue;
            float f = eval_gx_light_factor(a_ctrl, u_cam.lights[i], n, view_pos);
            lacc_a += f * u_cam.lights[i].color.a;
        }
        out_c.a = clamp(lacc_a, 0.0, 1.0) * mat_a;
    } else {
        out_c.a = mat_a;
    }
    return out_c;
}

float get_fog_range_entry(int idx) {
    vec4 v = u_tev.fog_range_table[idx >> 2];
    int lane = idx & 3;
    if (lane == 0) return v.x;
    if (lane == 1) return v.y;
    if (lane == 2) return v.z;
    return v.w;
}

float eval_fog_range_adj() {
    if (u_tev.fog_range_params.x < 0.5) {
        return 1.0;
    }
    float x_efb = gl_FragCoord.x * u_tev.fog_range_params.z;
    float x_diff = abs(x_efb - u_tev.fog_range_params.y);
    float scaled = clamp(x_diff / 32.0, 0.0, 10.0);
    int idx = min(int(scaled), 9);
    float frac = scaled - float(idx);
    float v0 = (idx == 0) ? 1.0 : get_fog_range_entry(idx - 1);
    float v1 = get_fog_range_entry(idx);
    return mix(v0, v1, frac);
}

void main() {
    if ((u_cam.draw_flags.w & 1u) != 0u) {
        vec4 t0 = texture(u_tex[0], v_uv01.xy);
        vec2 cb = floor(v_uv01.xy * 16.0);
        float chk = mod(cb.x + cb.y, 2.0) * 0.14 + 0.14;
        out_color = vec4(mix(vec3(chk), t0.rgb, t0.a), 1.0);
        return;
    }

    uint debug_mode = u_cam.draw_flags.z;
    if (debug_mode == 2u) {
        out_color = vec4(normalize(v_view_normal) * 0.5 + 0.5, 1.0);
        return;
    }

    bool enable_tex = (u_tev.counts_and_alpha.w & 1u) != 0u;
    bool enable_lit = (u_tev.counts_and_alpha.w & 2u) != 0u && debug_mode == 0u;
    bool enable_fog = (u_tev.counts_and_alpha.w & 4u) != 0u && u_tev.counts_and_alpha.z != 0u;
    bool viewer_lit = (u_tev.counts_and_alpha.w & 8u) != 0u && debug_mode == 0u;
    bool use_xf_lighting = (u_cam.draw_flags.w & 4u) != 0u;
    bool vtx_has_color = (u_cam.draw_flags.w & 8u) != 0u;

    vec4 ras0;
    vec4 ras1;
    if (use_xf_lighting) {
        vec3 n = normalize(v_view_normal);
        ras0 = eval_gx_channel(0u, n, v_view_pos, vtx_has_color, viewer_lit);
        ras1 = eval_gx_channel(1u, n, v_view_pos, vtx_has_color, viewer_lit);
        if (debug_mode == 3u) {
            out_color = ras0;
            return;
        }
    } else {
        vec4 base = (u_cam.draw_flags.x != 0u) ? (v_color * u_cam.mat_color[0]) : u_cam.mat_color[0];
        if (debug_mode == 3u) {
            out_color = base;
            return;
        }
        ras0 = base;
        if (enable_lit && u_cam.light_dir_intensity.w > 0.001) {
            vec3 n = normalize(v_view_normal);
            vec3 l = normalize(u_cam.light_dir_intensity.xyz);
            float ndotl = max(dot(n, l), 0.0);
            float hemi = 0.5 + 0.5 * n.y;
            vec3 amb = mix(u_cam.ambient_color[0].rgb * 0.65, u_cam.ambient_color[0].rgb * 1.15, hemi);
            vec3 lit = amb + vec3(0.85) * ndotl * u_cam.light_dir_intensity.w;
            ras0.rgb *= clamp(lit, vec3(0.15), vec3(1.6));
        }
        ras1 = vec4(0.0);
    }

    vec4 regs[4] = vec4[4](
        u_tev.tev_regs[0],
        u_tev.tev_regs[1],
        u_tev.tev_regs[2],
        u_tev.tev_regs[3]
    );

    // Sample up to 4 indirect texture stages (GameCube GX indirect texturing)
    uint num_ind = min(u_tev.ind_counts.x, 4u);
    vec3 ind_samples[4];
    for (uint i = 0u; i < num_ind; ++i) {
        uint imap = (u_tev.ind_counts.y >> (i * 6u)) & 7u;
        uint icoord = (u_tev.ind_counts.y >> (i * 6u + 3u)) & 7u;
        uint ss = (i < 2u) ? (u_tev.ind_counts.z >> ((i & 1u) * 8u)) : (u_tev.ind_counts.w >> ((i & 1u) * 8u));
        uint scale_s = ss & 0xFu;
        uint scale_t = (ss >> 4) & 0xFu;
        vec2 iuv = pick_uv(icoord) * vec2(exp2(-float(scale_s)), exp2(-float(scale_t)));
        vec4 itex = enable_tex ? sample_tex_slot(imap, iuv) : vec4(0.0);
        // GameCube indirect lookup reads (S, T, U) from (A, B, G) in [0..255]
        ind_samples[i] = floor(vec3(itex.a, itex.b, itex.g) * 255.0 + 0.5);
    }

    vec2 prev_ind_px = vec2(0.0);
    uint num_stages = clamp(u_tev.counts_and_alpha.x, 1u, 16u);
    for (uint s = 0u; s < num_stages; ++s) {
        uvec4 sc = u_tev.stage_color[s];
        uvec4 sa = u_tev.stage_alpha[s];

        uint tex_map = sc.z & 0xFFu;
        uint tex_coord = (sc.z >> 8) & 0xFFu;
        uint ras_chan = (sc.z >> 16) & 0xFFu;
        uint ras_sw = min(sc.w & 0xFFu, 3u);
        uint tex_sw = min((sc.w >> 8) & 0xFFu, 3u);

        vec4 ras_raw = (ras_chan == 0u) ? ras0 : ((ras_chan == 1u) ? ras1 : vec4(0.0));
        vec4 ras = apply_swap(ras_raw, u_tev.swap_tables[ras_sw]);
        vec4 tex = vec4(1.0);
        if (enable_tex && tex_map < 8u) {
            vec2 uv = pick_uv(tex_coord);
            uint icmd = get_stage_ind_cmd(s);
            if (num_ind > 0u && icmd != 0u) {
                uint ind_stage = icmd & 3u;
                uint ind_fmt = (icmd >> 2) & 3u;
                uint ind_bias = (icmd >> 4) & 7u;
                uint ind_mtx_sel = (icmd >> 9) & 0xFu;
                uint wrap_s = (icmd >> 13) & 7u;
                uint wrap_t = (icmd >> 16) & 7u;
                bool add_prev = ((icmd >> 20) & 1u) != 0u;

                vec2 tsize = max(tex_size_slot(tex_map), vec2(1.0));
                vec2 base_px = uv * tsize;
                base_px.x = apply_ind_wrap(base_px.x, wrap_s);
                base_px.y = apply_ind_wrap(base_px.y, wrap_t);

                vec2 off_px = vec2(0.0);
                if (ind_stage < num_ind && ind_mtx_sel != 0u) {
                    vec3 stu = ind_samples[ind_stage];
                    if (ind_fmt == 1u) stu = floor(stu / 8.0);
                    else if (ind_fmt == 2u) stu = floor(stu / 16.0);
                    else if (ind_fmt == 3u) stu = floor(stu / 32.0);
                    float bias_v = (ind_fmt == 0u) ? -128.0 : 1.0;
                    if ((ind_bias & 1u) != 0u) stu.x += bias_v;
                    if ((ind_bias & 2u) != 0u) stu.y += bias_v;
                    if ((ind_bias & 4u) != 0u) stu.z += bias_v;

                    uint mtx_type = (ind_mtx_sel >> 2) & 3u;
                    uint mtx_idx = (ind_mtx_sel & 3u) - 1u;
                    if (mtx_idx < 3u) {
                        vec4 r0 = u_tev.ind_mtx[mtx_idx * 2u];
                        vec4 r1 = u_tev.ind_mtx[mtx_idx * 2u + 1u];
                        float scale_f = r0.w; // 0.5 * 2^scale_exp
                        if (mtx_type == 0u) {
                            off_px = vec2(dot(r0.xyz, stu), dot(r1.xyz, stu)) * scale_f;
                        } else if (mtx_type == 1u) {
                            off_px = base_px * (stu.x / 256.0) * (scale_f * 2.0);
                        } else if (mtx_type == 2u) {
                            off_px = base_px * (stu.y / 256.0) * (scale_f * 2.0);
                        }
                    }
                }
                if (add_prev) {
                    off_px += prev_ind_px;
                }
                prev_ind_px = off_px;
                uv = (base_px + off_px) / tsize;
            }
            tex = apply_swap(sample_tex_slot(tex_map, uv), u_tev.swap_tables[tex_sw]);
        }

        vec3 kc = eval_konst_rgb((sc.z >> 24) & 0xFFu);
        float ka = eval_konst_alpha(sa.z & 0xFFu);

        vec3 ca = pick_color_arg(sc.x & 0xFFu, regs, tex, ras, kc);
        vec3 cb = pick_color_arg((sc.x >> 8) & 0xFFu, regs, tex, ras, kc);
        vec3 cc = pick_color_arg((sc.x >> 16) & 0xFFu, regs, tex, ras, kc);
        vec3 cd = pick_color_arg((sc.x >> 24) & 0xFFu, regs, tex, ras, kc);

        uint cop_bit = sc.y & 1u;
        uint cbias_code = (sc.y >> 4) & 3u;
        uint cscale_code = (sc.y >> 8) & 3u;
        bool cclamp = ((sc.y >> 12) & 1u) != 0u;
        uint cout_reg = min((sc.y >> 16) & 3u, 3u);

        vec3 cout;
        if (cbias_code == 3u) {
            // GameCube TEV compare op (bias == 3): op_bit 0=GT, 1=EQ; scale_code 0=R8, 1=GR16, 2=BGR24, 3=RGB8.
            vec3 a255 = floor(ca * 255.0 + 0.5);
            vec3 b255 = floor(cb * 255.0 + 0.5);
            if (cscale_code == 3u) {
                bvec3 pass = (cop_bit == 0u) ? greaterThan(a255, b255) : equal(a255, b255);
                cout = cd + vec3(pass.r ? cc.r : 0.0, pass.g ? cc.g : 0.0, pass.b ? cc.b : 0.0);
            } else {
                float lhs = a255.r;
                float rhs = b255.r;
                if (cscale_code == 1u) {
                    lhs += a255.g * 256.0;
                    rhs += b255.g * 256.0;
                } else if (cscale_code == 2u) {
                    lhs += a255.g * 256.0 + a255.b * 65536.0;
                    rhs += b255.g * 256.0 + b255.b * 65536.0;
                }
                bool pass = (cop_bit == 0u) ? (lhs > rhs) : (lhs == rhs);
                cout = cd + (pass ? cc : vec3(0.0));
            }
        } else {
            float csgn = (cop_bit != 0u) ? -1.0 : 1.0;
            cout = (cd + csgn * mix(ca, cb, cc) + vec3(bias_val(cbias_code))) * scale_val(cscale_code);
        }
        if (cclamp) cout = clamp(cout, vec3(0.0), vec3(1.0));

        float aa = pick_alpha_arg(sa.x & 0xFFu, regs, tex, ras, ka);
        float ab = pick_alpha_arg((sa.x >> 8) & 0xFFu, regs, tex, ras, ka);
        float ac = pick_alpha_arg((sa.x >> 16) & 0xFFu, regs, tex, ras, ka);
        float ad = pick_alpha_arg((sa.x >> 24) & 0xFFu, regs, tex, ras, ka);

        uint aop_bit = sa.y & 1u;
        uint abias_code = (sa.y >> 4) & 3u;
        uint ascale_code = (sa.y >> 8) & 3u;
        bool aclamp = ((sa.y >> 12) & 1u) != 0u;
        uint aout_reg = min((sa.y >> 16) & 3u, 3u);

        float aout;
        if (abias_code == 3u) {
            bool pass = false;
            if (ascale_code == 3u) {
                float a255 = floor(aa * 255.0 + 0.5);
                float b255 = floor(ab * 255.0 + 0.5);
                pass = (aop_bit == 0u) ? (a255 > b255) : (a255 == b255);
            } else {
                vec3 ca255 = floor(ca * 255.0 + 0.5);
                vec3 cb255 = floor(cb * 255.0 + 0.5);
                float lhs = ca255.r;
                float rhs = cb255.r;
                if (ascale_code == 1u) {
                    lhs += ca255.g * 256.0;
                    rhs += cb255.g * 256.0;
                } else if (ascale_code == 2u) {
                    lhs += ca255.g * 256.0 + ca255.b * 65536.0;
                    rhs += cb255.g * 256.0 + cb255.b * 65536.0;
                }
                pass = (aop_bit == 0u) ? (lhs > rhs) : (lhs == rhs);
            }
            aout = ad + (pass ? ac : 0.0);
        } else {
            float asgn = (aop_bit != 0u) ? -1.0 : 1.0;
            aout = (ad + asgn * mix(aa, ab, ac) + bias_val(abias_code)) * scale_val(ascale_code);
        }
        if (aclamp) aout = clamp(aout, 0.0, 1.0);

        regs[cout_reg].rgb = cout;
        regs[aout_reg].a = aout;
    }

    vec4 color = regs[0];

    // Alpha compare
    uint comp0 = u_tev.counts_and_alpha.y & 0xFu;
    uint comp1 = (u_tev.counts_and_alpha.y >> 4) & 0xFu;
    uint aop = (u_tev.counts_and_alpha.y >> 8) & 3u;
    bool pass0 = eval_compare(color.a, u_tev.alpha_refs_fog.x, comp0);
    bool pass1 = eval_compare(color.a, u_tev.alpha_refs_fog.y, comp1);
    bool alpha_pass = true;
    if (aop == 0u) alpha_pass = pass0 && pass1;
    else if (aop == 1u) alpha_pass = pass0 || pass1;
    else if (aop == 2u) alpha_pass = pass0 != pass1;
    else alpha_pass = pass0 == pass1;
    if (!alpha_pass) {
        discard;
    }

    // Fog (supports both BP 0xEE..0xF2 hardware params + GXSetFogRangeAdj 0xE8..0xED, and direct set_fog)
    if (enable_fog) {
        float fog_adj = eval_fog_range_adj();
        uint ftype = u_tev.counts_and_alpha.z;
        float fog_t = 0.0;
        if (u_tev.fog_range_params.w > 0.5) {
            float z_efb = clamp(gl_FragCoord.z, 0.0, 1.0);
            bool is_ortho = ((ftype >> 3) & 1u) != 0u;
            float ze = 0.0;
            if (is_ortho) {
                ze = u_tev.fog_bp_params.x * z_efb;
            } else {
                float denom = max(1.0, u_tev.fog_bp_params.y - z_efb * u_tev.fog_bp_params.z);
                ze = (u_tev.fog_bp_params.x * 16777216.0) / denom;
            }
            fog_t = clamp(ze * fog_adj - u_tev.fog_bp_params.w, 0.0, 1.0);
        } else {
            fog_t = clamp(
                (v_view_depth * fog_adj - u_tev.alpha_refs_fog.z) /
                    max(0.001, u_tev.alpha_refs_fog.w - u_tev.alpha_refs_fog.z),
                0.0, 1.0);
        }
        uint fsel = ftype & 7u;
        float fog_f = fog_t;
        if (fsel == 4u) {
            fog_f = 1.0 - exp2(-8.0 * fog_t);
        } else if (fsel == 5u) {
            fog_f = 1.0 - exp2(-8.0 * fog_t * fog_t);
        } else if (fsel == 6u) {
            fog_f = exp2(-8.0 * (1.0 - fog_t));
        } else if (fsel == 7u) {
            float u = 1.0 - fog_t;
            fog_f = exp2(-8.0 * u * u);
        }
        color.rgb = mix(color.rgb, u_tev.fog_color.rgb, clamp(fog_f, 0.0, 1.0));
    }

    if ((u_cam.draw_flags.w & 2u) != 0u) {
        color.a = float((u_cam.draw_flags.w >> 8) & 0xFFu) / 255.0;
    }

    out_color = color;
}
