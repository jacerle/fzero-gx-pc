#include "video/gx_state.hpp"
#include "assets/byte_reader.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fzgx {

namespace {

std::array<float, 16> mul_col_major(const std::array<float, 16>& a, const std::array<float, 16>& b) {
    std::array<float, 16> r{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[col * 4 + k];
            }
            r[col * 4 + row] = sum;
        }
    }
    return r;
}

float clamp01(float v) {
    return std::clamp(v, 0.0f, 1.0f);
}

bool eval_alpha_cmp(float a, float ref, GxCompare cmp) {
    switch (cmp) {
    case GxCompare::Never: return false;
    case GxCompare::Less: return a < ref;
    case GxCompare::Equal: return std::fabs(a - ref) < (0.5f / 255.0f);
    case GxCompare::LEqual: return a <= ref;
    case GxCompare::Greater: return a > ref;
    case GxCompare::NEqual: return std::fabs(a - ref) >= (0.5f / 255.0f);
    case GxCompare::GEqual: return a >= ref;
    case GxCompare::Always:
    default: return true;
    }
}

std::array<float, 4> apply_swap(const std::array<float, 4>& c, const std::array<uint8_t, 4>& sw) {
    return {
        c[std::min<uint8_t>(sw[0], 3)],
        c[std::min<uint8_t>(sw[1], 3)],
        c[std::min<uint8_t>(sw[2], 3)],
        c[std::min<uint8_t>(sw[3], 3)],
    };
}

std::array<float, 3> eval_konst_rgb(uint8_t sel, const std::array<std::array<float, 4>, 4>& k) {
    if (sel <= 7) {
        const float f = static_cast<float>(8 - sel) / 8.0f;
        return {f, f, f};
    }
    if (sel >= 12 && sel <= 15) {
        const auto& r = k[sel - 12];
        return {r[0], r[1], r[2]};
    }
    if (sel >= 16 && sel <= 19) {
        const float v = k[sel - 16][0];
        return {v, v, v};
    }
    if (sel >= 20 && sel <= 23) {
        const float v = k[sel - 20][1];
        return {v, v, v};
    }
    if (sel >= 24 && sel <= 27) {
        const float v = k[sel - 24][2];
        return {v, v, v};
    }
    if (sel >= 28 && sel <= 31) {
        const float v = k[sel - 28][3];
        return {v, v, v};
    }
    return {1.0f, 1.0f, 1.0f};
}

float eval_konst_alpha(uint8_t sel, const std::array<std::array<float, 4>, 4>& k) {
    if (sel <= 7) {
        return static_cast<float>(8 - sel) / 8.0f;
    }
    if (sel >= 16 && sel <= 19) return k[sel - 16][0];
    if (sel >= 20 && sel <= 23) return k[sel - 20][1];
    if (sel >= 24 && sel <= 27) return k[sel - 24][2];
    if (sel >= 28 && sel <= 31) return k[sel - 28][3];
    return 1.0f;
}

std::array<float, 3> pick_color_arg(uint8_t arg,
                                    const std::array<std::array<float, 4>, 4>& regs,
                                    const std::array<float, 4>& tex,
                                    const std::array<float, 4>& ras,
                                    const std::array<float, 3>& konst) {
    switch (static_cast<GxTevColorArg>(arg)) {
    case GxTevColorArg::CPrev: return {regs[0][0], regs[0][1], regs[0][2]};
    case GxTevColorArg::APrev: return {regs[0][3], regs[0][3], regs[0][3]};
    case GxTevColorArg::C0: return {regs[1][0], regs[1][1], regs[1][2]};
    case GxTevColorArg::A0: return {regs[1][3], regs[1][3], regs[1][3]};
    case GxTevColorArg::C1: return {regs[2][0], regs[2][1], regs[2][2]};
    case GxTevColorArg::A1: return {regs[2][3], regs[2][3], regs[2][3]};
    case GxTevColorArg::C2: return {regs[3][0], regs[3][1], regs[3][2]};
    case GxTevColorArg::A2: return {regs[3][3], regs[3][3], regs[3][3]};
    case GxTevColorArg::TexC: return {tex[0], tex[1], tex[2]};
    case GxTevColorArg::TexA: return {tex[3], tex[3], tex[3]};
    case GxTevColorArg::RasC: return {ras[0], ras[1], ras[2]};
    case GxTevColorArg::RasA: return {ras[3], ras[3], ras[3]};
    case GxTevColorArg::One: return {1.0f, 1.0f, 1.0f};
    case GxTevColorArg::Half: return {0.5f, 0.5f, 0.5f};
    case GxTevColorArg::Konst: return konst;
    case GxTevColorArg::Zero:
    default: return {0.0f, 0.0f, 0.0f};
    }
}

float pick_alpha_arg(uint8_t arg,
                     const std::array<std::array<float, 4>, 4>& regs,
                     const std::array<float, 4>& tex,
                     const std::array<float, 4>& ras,
                     float konst_a) {
    switch (static_cast<GxTevAlphaArg>(arg)) {
    case GxTevAlphaArg::APrev: return regs[0][3];
    case GxTevAlphaArg::A0: return regs[1][3];
    case GxTevAlphaArg::A1: return regs[2][3];
    case GxTevAlphaArg::A2: return regs[3][3];
    case GxTevAlphaArg::TexA: return tex[3];
    case GxTevAlphaArg::RasA: return ras[3];
    case GxTevAlphaArg::Konst: return konst_a;
    case GxTevAlphaArg::Zero:
    default: return 0.0f;
    }
}

float tev_bias_val(uint8_t b) {
    if (b == 1) return 0.5f;
    if (b == 2) return -0.5f;
    return 0.0f;
}

float tev_scale_val(uint8_t s) {
    switch (s) {
    case 1: return 2.0f;
    case 2: return 4.0f;
    case 3: return 0.5f;
    default: return 1.0f;
    }
}

} // namespace

GxTevConfig make_default_tev_config(bool textured, bool lit) {
    GxTevConfig cfg{};
    cfg.num_stages = 1;
    cfg.enable_lighting = lit;
    cfg.enable_textures = textured;

    auto& s0 = cfg.stages[0];
    if (textured) {
        s0.tex_map = 0;
        s0.tex_coord = 0;
        s0.color_in = {
            static_cast<uint8_t>(GxTevColorArg::Zero),
            static_cast<uint8_t>(GxTevColorArg::TexC),
            static_cast<uint8_t>(GxTevColorArg::RasC),
            static_cast<uint8_t>(GxTevColorArg::Zero),
        };
        s0.alpha_in = {
            static_cast<uint8_t>(GxTevAlphaArg::Zero),
            static_cast<uint8_t>(GxTevAlphaArg::TexA),
            static_cast<uint8_t>(GxTevAlphaArg::RasA),
            static_cast<uint8_t>(GxTevAlphaArg::Zero),
        };
    } else {
        s0.tex_map = 0xFF;
        s0.tex_coord = 0xFF;
        s0.color_in = {
            static_cast<uint8_t>(GxTevColorArg::Zero),
            static_cast<uint8_t>(GxTevColorArg::Zero),
            static_cast<uint8_t>(GxTevColorArg::Zero),
            static_cast<uint8_t>(GxTevColorArg::RasC),
        };
        s0.alpha_in = {
            static_cast<uint8_t>(GxTevAlphaArg::Zero),
            static_cast<uint8_t>(GxTevAlphaArg::Zero),
            static_cast<uint8_t>(GxTevAlphaArg::Zero),
            static_cast<uint8_t>(GxTevAlphaArg::RasA),
        };
    }
    return cfg;
}

GxTevConfig build_gma_submesh_tev(const GmaSubMesh& sm,
                                  const std::vector<GmaMaterialLayer>& layers) {
    const bool has_primary = sm.primary_tpl_index >= 0;
    const bool has_secondary = sm.secondary_tpl_index >= 0;
    GxTevConfig cfg = make_default_tev_config(has_primary, !sm.unlit);

    if (sm.blend_mode == GxBlendMode::Cutout) {
        cfg.alpha_comp0 = GxCompare::GEqual;
        cfg.alpha_ref0 = 0.5f;
        cfg.alpha_op = GxAlphaOp::And;
        cfg.alpha_comp1 = GxCompare::Always;
        cfg.alpha_ref1 = 0.0f;
    }

    if (has_primary && has_secondary) {
        bool sec_is_env = false;
        bool sec_is_alpha_mask = false;
        for (const auto& l : layers) {
            if (static_cast<int32_t>(l.tpl_index) == sm.secondary_tpl_index) {
                sec_is_env = l.is_env_map;
                sec_is_alpha_mask = l.is_alpha_mask;
                break;
            }
        }

        cfg.num_stages = 2;
        auto& s1 = cfg.stages[1];
        s1.tex_map = 1;
        s1.tex_coord = 1;
        s1.ras_chan = 0xFF;
        if (sec_is_alpha_mask) {
            // Preserve RGB from stage 0, multiply alpha by layer 1
            s1.color_in = {
                static_cast<uint8_t>(GxTevColorArg::Zero),
                static_cast<uint8_t>(GxTevColorArg::Zero),
                static_cast<uint8_t>(GxTevColorArg::Zero),
                static_cast<uint8_t>(GxTevColorArg::CPrev),
            };
            s1.alpha_in = {
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::APrev),
                static_cast<uint8_t>(GxTevAlphaArg::TexA),
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
            };
        } else if (sec_is_env) {
            // Subtle reflection/specular blend controlled by Konst0 (0.35)
            cfg.konst_regs[0] = {0.35f, 0.35f, 0.35f, 1.0f};
            s1.kcolor_sel = 12; // K0
            s1.color_in = {
                static_cast<uint8_t>(GxTevColorArg::CPrev),
                static_cast<uint8_t>(GxTevColorArg::TexC),
                static_cast<uint8_t>(GxTevColorArg::Konst),
                static_cast<uint8_t>(GxTevColorArg::Zero),
            };
            s1.alpha_in = {
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::APrev),
            };
        } else {
            // Modulate with secondary map (e.g. detail/lightmap)
            cfg.konst_regs[0] = {0.4f, 0.4f, 0.4f, 1.0f};
            s1.kcolor_sel = 12;
            s1.color_in = {
                static_cast<uint8_t>(GxTevColorArg::CPrev),
                static_cast<uint8_t>(GxTevColorArg::TexC),
                static_cast<uint8_t>(GxTevColorArg::Konst),
                static_cast<uint8_t>(GxTevColorArg::Zero),
            };
            s1.alpha_in = {
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::Zero),
                static_cast<uint8_t>(GxTevAlphaArg::APrev),
            };
        }
    }

    return cfg;
}

bool evaluate_tev_cpu_8(const GxTevConfig& cfg,
                        const std::array<float, 4>& ras_color,
                        const std::array<std::array<float, 4>, 8>& tex_samples,
                        std::array<float, 4>& out_rgba) {
    std::array<std::array<float, 4>, 4> regs = cfg.tev_regs;
    const uint32_t n = std::clamp<uint32_t>(cfg.num_stages, 1u, 16u);

    for (uint32_t si = 0; si < n; ++si) {
        const auto& st = cfg.stages[si];
        const auto ras = apply_swap(ras_color, cfg.swap_table[std::min<uint8_t>(st.ras_swap, 3)]);
        std::array<float, 4> tex{1.0f, 1.0f, 1.0f, 1.0f};
        if (st.tex_map < 8 && cfg.enable_textures) {
            tex = apply_swap(tex_samples[st.tex_map], cfg.swap_table[std::min<uint8_t>(st.tex_swap, 3)]);
        }

        const auto kc = eval_konst_rgb(st.kcolor_sel, cfg.konst_regs);
        const float ka = eval_konst_alpha(st.kalpha_sel, cfg.konst_regs);

        const auto ca = pick_color_arg(st.color_in[0], regs, tex, ras, kc);
        const auto cb = pick_color_arg(st.color_in[1], regs, tex, ras, kc);
        const auto cc = pick_color_arg(st.color_in[2], regs, tex, ras, kc);
        const auto cd = pick_color_arg(st.color_in[3], regs, tex, ras, kc);

        const float csgn = (st.color_op == 1) ? -1.0f : 1.0f;
        const float cbias = tev_bias_val(st.color_bias);
        const float cscale = tev_scale_val(st.color_scale);
        std::array<float, 3> cout{};
        for (int k = 0; k < 3; ++k) {
            const float lerp = ca[k] * (1.0f - cc[k]) + cb[k] * cc[k];
            float v = (cd[k] + csgn * lerp + cbias) * cscale;
            if (st.color_clamp) v = clamp01(v);
            cout[k] = v;
        }

        const float aa = pick_alpha_arg(st.alpha_in[0], regs, tex, ras, ka);
        const float ab = pick_alpha_arg(st.alpha_in[1], regs, tex, ras, ka);
        const float ac = pick_alpha_arg(st.alpha_in[2], regs, tex, ras, ka);
        const float ad = pick_alpha_arg(st.alpha_in[3], regs, tex, ras, ka);

        const float asgn = (st.alpha_op == 1) ? -1.0f : 1.0f;
        const float abias = tev_bias_val(st.alpha_bias);
        const float ascale = tev_scale_val(st.alpha_scale);
        float aout = (ad + asgn * (aa * (1.0f - ac) + ab * ac) + abias) * ascale;
        if (st.alpha_clamp) aout = clamp01(aout);

        const uint8_t creg = std::min<uint8_t>(st.color_out_reg, 3);
        const uint8_t areg = std::min<uint8_t>(st.alpha_out_reg, 3);
        regs[creg][0] = cout[0];
        regs[creg][1] = cout[1];
        regs[creg][2] = cout[2];
        regs[areg][3] = aout;
    }

    out_rgba = regs[0];
    const bool c0 = eval_alpha_cmp(out_rgba[3], cfg.alpha_ref0, cfg.alpha_comp0);
    const bool c1 = eval_alpha_cmp(out_rgba[3], cfg.alpha_ref1, cfg.alpha_comp1);
    switch (cfg.alpha_op) {
    case GxAlphaOp::And: return c0 && c1;
    case GxAlphaOp::Or: return c0 || c1;
    case GxAlphaOp::Xor: return c0 != c1;
    case GxAlphaOp::Xnor: return c0 == c1;
    default: return true;
    }
}

bool evaluate_tev_cpu(const GxTevConfig& cfg,
                      const std::array<float, 4>& ras_color,
                      const std::array<std::array<float, 4>, 4>& tex_samples,
                      std::array<float, 4>& out_rgba) {
    std::array<std::array<float, 4>, 8> tex8{};
    for (size_t i = 0; i < 4; ++i) tex8[i] = tex_samples[i];
    for (size_t i = 4; i < 8; ++i) tex8[i] = {1.0f, 1.0f, 1.0f, 1.0f};
    return evaluate_tev_cpu_8(cfg, ras_color, tex8, out_rgba);
}

std::array<float, 16> gx_make_perspective_mtx(float fov_y_deg, float aspect, float znear, float zfar) {
    const float half_rad = (fov_y_deg * 0.5f) * (3.1415926535f / 180.0f);
    const float cot = 1.0f / std::tan(half_rad);
    const float inv_range = 1.0f / std::max(1e-5f, zfar - znear);
    std::array<float, 16> m{};
    // Row-major matching GameCube C_MTXPerspective
    m[0] = cot / std::max(0.05f, aspect);
    m[5] = cot;
    m[10] = -znear * inv_range;
    m[11] = -(zfar * znear) * inv_range;
    m[14] = -1.0f;
    return m;
}

std::array<float, 16> gx_make_ortho_mtx(float top, float bottom, float left, float right, float znear, float zfar) {
    std::array<float, 16> m{};
    const float rl = std::max(1e-5f, right - left);
    const float tb = std::max(1e-5f, top - bottom);
    const float fn = std::max(1e-5f, zfar - znear);
    m[0] = 2.0f / rl;
    m[3] = -(right + left) / rl;
    m[5] = 2.0f / tb;
    m[7] = -(top + bottom) / tb;
    m[10] = -1.0f / fn;
    m[11] = -zfar / fn;
    m[15] = 1.0f;
    return m;
}

std::array<float, 16> gx_build_vulkan_projection(const float gx_proj_row_major[16],
                                                 bool is_ortho,
                                                 float target_aspect,
                                                 bool enable_hor_plus,
                                                 float original_aspect) {
    // Convert row-major GameCube projection (NDC Z in [-1, 0], Y up) to
    // column-major Vulkan projection (NDC Z in [0, 1], Y down):
    //   row1_vk = -row1_gx
    //   row2_vk = row2_gx + row3_gx
    std::array<float, 4> r0{gx_proj_row_major[0], gx_proj_row_major[1], gx_proj_row_major[2], gx_proj_row_major[3]};
    std::array<float, 4> r1{-gx_proj_row_major[4], -gx_proj_row_major[5], -gx_proj_row_major[6], -gx_proj_row_major[7]};
    std::array<float, 4> r2{
        gx_proj_row_major[8] + gx_proj_row_major[12],
        gx_proj_row_major[9] + gx_proj_row_major[13],
        gx_proj_row_major[10] + gx_proj_row_major[14],
        gx_proj_row_major[11] + gx_proj_row_major[15],
    };
    std::array<float, 4> r3{gx_proj_row_major[12], gx_proj_row_major[13], gx_proj_row_major[14], gx_proj_row_major[15]};

    if (!is_ortho && enable_hor_plus && target_aspect > 0.05f && original_aspect > 0.05f) {
        const float hor_scale = original_aspect / target_aspect;
        r0[0] *= hor_scale;
    }

    // Store column-major
    std::array<float, 16> col{};
    for (int c = 0; c < 4; ++c) {
        col[c * 4 + 0] = r0[c];
        col[c * 4 + 1] = r1[c];
        col[c * 4 + 2] = r2[c];
        col[c * 4 + 3] = r3[c];
    }
    return col;
}

GxBlendState gx_blend_state_from_mode(GxBlendMode mode) {
    GxBlendState st{};
    switch (mode) {
    case GxBlendMode::AlphaBlend:
        st.blend_enable = true;
        st.src_factor = 4; // GX_BL_SRCALPHA
        st.dst_factor = 5; // GX_BL_INVSRCALPHA
        break;
    case GxBlendMode::Additive:
        st.blend_enable = true;
        st.src_factor = 4; // GX_BL_SRCALPHA
        st.dst_factor = 1; // GX_BL_ONE
        break;
    case GxBlendMode::Opaque:
    case GxBlendMode::Cutout:
    default:
        st.blend_enable = false;
        break;
    }
    return st;
}

void evaluate_gx_lighting_cpu(const GxDrawCommand& draw,
                              const std::array<float, 3>& view_pos,
                              const std::array<float, 3>& view_normal,
                              const std::array<float, 4>& vtx_color,
                              std::array<float, 4>& out_ras0,
                              std::array<float, 4>& out_ras1) {
    auto dot3 = [](const std::array<float, 3>& a, const std::array<float, 3>& b) -> float {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto norm3 = [&](const std::array<float, 3>& v, const std::array<float, 3>& fallback) -> std::array<float, 3> {
        const float len2 = dot3(v, v);
        if (len2 > 1e-10f) {
            const float inv = 1.0f / std::sqrt(len2);
            return {v[0] * inv, v[1] * inv, v[2] * inv};
        }
        return fallback;
    };

    const std::array<float, 3> n = norm3(view_normal, {0.0f, 1.0f, 0.0f});

    auto eval_light_factor = [&](uint32_t ctrl, const GxLight& l) -> float {
        const uint32_t diff_fn = (ctrl >> 7) & 3u;
        const bool attn_en = ((ctrl >> 9) & 1u) != 0u;
        const bool attn_sel = ((ctrl >> 10) & 1u) != 0u;

        if (attn_en && !attn_sel) {
            // GX_AF_SPEC: specular highlight using light.dir (light dir) and light.pos (half-angle)
            float s = 0.0f;
            if (dot3(n, l.dir) >= 0.0f) {
                const std::array<float, 3> h = norm3(l.pos, {0.0f, 0.0f, 1.0f});
                s = std::max(0.0f, dot3(n, h));
            }
            const float c_att = std::max(0.0f, l.cos_att[0] + l.cos_att[1] * s + l.cos_att[2] * s * s);
            const float d_att = l.dist_att[0] + l.dist_att[1] * s + l.dist_att[2] * s * s;
            return c_att / std::max(d_att, 1e-6f);
        }

        const std::array<float, 3> lvec = {l.pos[0] - view_pos[0], l.pos[1] - view_pos[1], l.pos[2] - view_pos[2]};
        const float dist2 = dot3(lvec, lvec);
        const float dist = std::sqrt(dist2);
        const std::array<float, 3> ldir = (dist > 1e-6f)
                                              ? std::array<float, 3>{lvec[0] / dist, lvec[1] / dist, lvec[2] / dist}
                                              : std::array<float, 3>{0.0f, 1.0f, 0.0f};
        float diff = 1.0f;
        if (diff_fn == 1u) {
            diff = dot3(n, ldir);
        } else if (diff_fn == 2u) {
            diff = std::max(0.0f, dot3(n, ldir));
        }

        float att = 1.0f;
        if (attn_en) {
            const float cos_a = std::max(0.0f, dot3(ldir, l.dir));
            const float c_att = std::max(0.0f, l.cos_att[0] + l.cos_att[1] * cos_a + l.cos_att[2] * cos_a * cos_a);
            const float d_att = l.dist_att[0] + l.dist_att[1] * dist + l.dist_att[2] * dist2;
            att = c_att / std::max(d_att, 1e-6f);
        }
        return att * diff;
    };

    auto eval_chan = [&](uint32_t ch) -> std::array<float, 4> {
        const uint32_t c_ctrl = draw.chan_ctrl[ch];
        const uint32_t a_ctrl = draw.chan_ctrl[ch + 2u];
        const auto& mat_reg = (ch == 0u) ? draw.mat_color : draw.mat_color1;
        const auto& amb_reg = (ch == 0u) ? draw.ambient_color : draw.ambient_color1;
        const bool use_vtx_c = ((c_ctrl & 1u) != 0u) && draw.vtx_has_color;
        const bool use_vtx_a = ((a_ctrl & 1u) != 0u) && draw.vtx_has_color;

        std::array<float, 4> out{};
        const std::array<float, 3> mat_rgb = use_vtx_c
                                                 ? std::array<float, 3>{vtx_color[0], vtx_color[1], vtx_color[2]}
                                                 : std::array<float, 3>{mat_reg[0], mat_reg[1], mat_reg[2]};
        const float mat_a = use_vtx_a ? vtx_color[3] : mat_reg[3];

        if (((c_ctrl >> 1) & 1u) != 0u) {
            const bool amb_vtx = (((c_ctrl >> 6) & 1u) != 0u) && draw.vtx_has_color;
            std::array<float, 3> lacc = amb_vtx
                                            ? std::array<float, 3>{vtx_color[0], vtx_color[1], vtx_color[2]}
                                            : std::array<float, 3>{amb_reg[0], amb_reg[1], amb_reg[2]};
            const uint32_t mask = ((c_ctrl >> 2) & 0xFu) | (((c_ctrl >> 11) & 0xFu) << 4);
            for (uint32_t i = 0; i < 8u; ++i) {
                if ((mask & (1u << i)) == 0u) continue;
                const float f = eval_light_factor(c_ctrl, draw.lights[i]);
                lacc[0] += f * draw.lights[i].color[0];
                lacc[1] += f * draw.lights[i].color[1];
                lacc[2] += f * draw.lights[i].color[2];
            }
            out[0] = std::clamp(lacc[0], 0.0f, 1.0f) * mat_rgb[0];
            out[1] = std::clamp(lacc[1], 0.0f, 1.0f) * mat_rgb[1];
            out[2] = std::clamp(lacc[2], 0.0f, 1.0f) * mat_rgb[2];
        } else {
            out[0] = mat_rgb[0];
            out[1] = mat_rgb[1];
            out[2] = mat_rgb[2];
        }

        if (((a_ctrl >> 1) & 1u) != 0u) {
            const bool amb_vtx = (((a_ctrl >> 6) & 1u) != 0u) && draw.vtx_has_color;
            float lacc_a = amb_vtx ? vtx_color[3] : amb_reg[3];
            const uint32_t mask = ((a_ctrl >> 2) & 0xFu) | (((a_ctrl >> 11) & 0xFu) << 4);
            for (uint32_t i = 0; i < 8u; ++i) {
                if ((mask & (1u << i)) == 0u) continue;
                const float f = eval_light_factor(a_ctrl, draw.lights[i]);
                lacc_a += f * draw.lights[i].color[3];
            }
            out[3] = std::clamp(lacc_a, 0.0f, 1.0f) * mat_a;
        } else {
            out[3] = mat_a;
        }

        return out;
    };

    out_ras0 = eval_chan(0u);
    out_ras1 = eval_chan(1u);
}

float evaluate_gx_fog_cpu(const GxTevConfig& cfg, float view_depth, float z_efb_01, float x_efb_px) {
    if (!cfg.enable_fog || cfg.fog_type == GxFogType::None) {
        return 0.0f;
    }
    float adj = 1.0f;
    if (cfg.fog_range_enable) {
        const float x_diff = std::abs(x_efb_px - cfg.fog_range_center);
        const float scaled = std::clamp(x_diff / 32.0f, 0.0f, 10.0f);
        const int idx = std::min(static_cast<int>(scaled), 9);
        const float frac = scaled - static_cast<float>(idx);
        const float v0 = (idx == 0) ? 1.0f : (static_cast<float>(cfg.fog_range_table[static_cast<size_t>(idx - 1)]) / 256.0f);
        const float v1 = static_cast<float>(cfg.fog_range_table[static_cast<size_t>(idx)]) / 256.0f;
        adj = v0 + (v1 - v0) * frac;
    }
    float fog_t = 0.0f;
    const uint32_t ftype = static_cast<uint32_t>(cfg.fog_type);
    if (cfg.fog_params_from_bp) {
        const bool is_ortho = ((ftype >> 3) & 1u) != 0u;
        float ze = 0.0f;
        if (is_ortho) {
            ze = cfg.fog_a * z_efb_01;
        } else {
            const float denom = std::max(
                1.0f,
                static_cast<float>(cfg.fog_b_mag) - z_efb_01 * std::ldexp(1.0f, 24 - static_cast<int>(cfg.fog_b_shf)));
            ze = (cfg.fog_a * 16777216.0f) / denom;
        }
        fog_t = std::clamp(ze * adj - cfg.fog_c, 0.0f, 1.0f);
    } else {
        fog_t = std::clamp(
            (view_depth * adj - cfg.fog_start_z) / std::max(0.001f, cfg.fog_end_z - cfg.fog_start_z),
            0.0f, 1.0f);
    }
    const uint32_t fsel = ftype & 7u;
    float fog_f = fog_t;
    if (fsel == 4u) {
        fog_f = 1.0f - std::exp2(-8.0f * fog_t);
    } else if (fsel == 5u) {
        fog_f = 1.0f - std::exp2(-8.0f * fog_t * fog_t);
    } else if (fsel == 6u) {
        fog_f = std::exp2(-8.0f * (1.0f - fog_t));
    } else if (fsel == 7u) {
        const float u = 1.0f - fog_t;
        fog_f = std::exp2(-8.0f * u * u);
    }
    return std::clamp(fog_f, 0.0f, 1.0f);
}

GxStateProcessor::GxStateProcessor() {
    reset_state();
}

void GxStateProcessor::reset_state() {
    std::lock_guard lock(mu_);
    live_textures_.clear();
    tlut_sources_.clear();
    tlut_slots_.clear();
    pending_tlut_handle_ = 0;
    for (auto& mtx : pos_mtx_) {
        mtx = {1.0f, 0.0f, 0.0f, 0.0f,
               0.0f, 1.0f, 0.0f, 0.0f,
               0.0f, 0.0f, 1.0f, 0.0f};
    }
    xf_mtx_mem_.fill(0.0f);
    xf_dual_mtx_mem_.fill(0.0f);
    // Initialize every 3x4 matrix slot in XF memory (PNMTX0..9, TEXMTX0..9, GX_IDENTITY=60) and dual memory to identity.
    for (uint32_t slot = 0; slot < 21u; ++slot) {
        const uint32_t base = slot * 12u;
        if (base + 12u <= xf_mtx_mem_.size()) {
            xf_mtx_mem_[base + 0u] = 1.0f;
            xf_mtx_mem_[base + 5u] = 1.0f;
            xf_mtx_mem_[base + 10u] = 1.0f;
        }
        if (base + 12u <= xf_dual_mtx_mem_.size()) {
            xf_dual_mtx_mem_[base + 0u] = 1.0f;
            xf_dual_mtx_mem_[base + 5u] = 1.0f;
            xf_dual_mtx_mem_[base + 10u] = 1.0f;
        }
    }
    // GX_PTIDENTITY (dual_mtx = 61 -> offset 244)
    xf_dual_mtx_mem_[61u * 4u + 0u] = 1.0f;
    xf_dual_mtx_mem_[61u * 4u + 5u] = 1.0f;
    xf_dual_mtx_mem_[61u * 4u + 10u] = 1.0f;
    current_mtx_ = 0;
    for (auto& nm : nrm_mtx_) {
        nm = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    }
    has_nrm_mtx_.fill(false);
    // Default MATIDX_A/B: PNMTX0 (0), TEX0..7 -> GX_IDENTITY (60)
    mat_idx_a_ = (60u << 6) | (60u << 12) | (60u << 18) | (60u << 24);
    mat_idx_b_ = 60u | (60u << 6) | (60u << 12) | (60u << 18);
    num_tex_gens_ = 0;
    xf_dual_tex_enable_ = false;
    xf_tex_gen_.fill(0u);
    xf_dual_tex_.fill(61u); // GX_PTIDENTITY
    proj_mtx_ = gx_make_perspective_mtx(50.0f, 4.0f / 3.0f, 0.2f, 2000.0f);
    xf_proj_params_ = {proj_mtx_[0], proj_mtx_[2], proj_mtx_[5], proj_mtx_[6], proj_mtx_[10], proj_mtx_[11]};
    is_ortho_ = false;
    cp_vcd_lo_ = 0;
    cp_vcd_hi_ = 0;
    cp_vat_a_.fill(0);
    cp_vat_b_.fill(0);
    cp_vat_c_.fill(0);
    cp_array_base_.fill(0);
    cp_array_stride_.fill(0);
    efb_width_ = 640;
    efb_height_ = 480;
    xf_viewport_raw_ = {320.0f, -240.0f, 16777215.0f, 662.0f, 582.0f, 16777215.0f};
    viewport_ = {0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
    scissor_ = {0u, 0u, 640u, 480u};
    has_viewport_ = false;
    has_scissor_ = false;
    scissor_offset_x_ = 0;
    scissor_offset_y_ = 0;
    copy_clear_rgba_ = {0.0f, 0.0f, 0.0f, 0.0f};
    copy_clear_z_ = 0x00FFFFFFu;
    vtx_desc_mask_ = (1u << 9) | (1u << 10) | (1u << 11) | (1u << 13);
    use_vtxfmt1_ = false;
    chan0_mat_src_vtx_ = true;
    cull_ = GxCullMode::Back;
    blend_ = GxBlendMode::Opaque;
    blend_state_ = GxBlendState{};
    depth_test_ = true;
    depth_write_ = true;
    depth_func_ = GxCompare::LEqual;
    z_comp_loc_ = true;
    line_width_ = 6;
    point_size_ = 6;
    mat_color_ = {1.0f, 1.0f, 1.0f, 1.0f};
    mat_color1_ = {1.0f, 1.0f, 1.0f, 1.0f};
    ambient_color_ = {0.42f, 0.44f, 0.50f, 1.0f};
    ambient_color1_ = {0.0f, 0.0f, 0.0f, 1.0f};
    light_dir_intensity_ = {0.45f, 0.78f, 0.42f, 1.0f};
    chan_ctrl_ = {1u, 1u, 1u, 1u};
    lights_.fill(GxLight{});
    lights_gen_ = 0;
    num_chans_ = 1;
    use_xf_lighting_ = false;
    tev_ = make_default_tev_config(true, true);
    bound_tex_ = {-1, -1, -1, -1, -1, -1, -1, -1};
    tex_samplers_.fill(GxTexSamplerState{});
    bound_tlut_.fill(GxTexTlutBinding{});
    in_primitive_ = false;
    prim_verts_.clear();
    fifo_staging_.clear();
    fifo_error_count_ = 0;
    last_fifo_error_.clear();
    has_prev_completed_ = false;
    interp_alpha_ = 1.0f;
    clear_efb_readback();
}

void GxStateProcessor::begin_frame(uint32_t width, uint32_t height, float target_aspect, bool enable_hor_plus) {
    std::lock_guard lock(mu_);
    active_.frame_width = width;
    active_.frame_height = height;
    active_.efb_width = efb_width_;
    active_.efb_height = efb_height_;
    active_.aspect_ratio = target_aspect;
    active_.hor_plus = enable_hor_plus;
    active_.vertices.clear();
    active_.indices.clear();
    active_.items.clear();
    active_.initial_clear_rgba = copy_clear_rgba_;
    active_.efb_copy_count = 0;
    active_.max_tev_stages = 1;
    in_primitive_ = false;
    prim_verts_.clear();
    fifo_staging_.clear();
    has_prev_completed_ = false;
    interp_alpha_ = 1.0f;
    clear_efb_readback();
}

void GxStateProcessor::end_frame() {
    flush_fifo_commands();
    std::lock_guard lock(mu_);
    if (in_primitive_) {
        in_primitive_ = false;
        prim_verts_.clear();
    }
    if (frames_ended_ > 0) {
        prev_completed_ = completed_;
        has_prev_completed_ = true;
    }
    completed_ = active_;
    ++frames_ended_;
}

void GxStateProcessor::set_interpolation_alpha(float alpha) {
    std::lock_guard lock(mu_);
    interp_alpha_ = std::clamp(alpha, 0.0f, 1.0f);
}

float GxStateProcessor::interpolation_alpha() const {
    std::lock_guard lock(mu_);
    return interp_alpha_;
}

GxFrameCommands GxStateProcessor::build_interpolated_frame(float alpha) const {
    std::lock_guard lock(mu_);
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    if (!has_prev_completed_ || t >= 0.999f || completed_.items.empty()) {
        return completed_;
    }

    GxFrameCommands out = completed_;
    const size_t n = std::min(out.items.size(), prev_completed_.items.size());
    for (size_t i = 0; i < n; ++i) {
        auto& cur = out.items[i];
        const auto& prev = prev_completed_.items[i];
        if (cur.type != GxCommandItem::Type::Draw || prev.type != GxCommandItem::Type::Draw) {
            continue;
        }
        if (cur.draw.is_ortho || prev.draw.is_ortho) {
            continue;
        }
        if (cur.draw.index_count != prev.draw.index_count || cur.draw.tex_ids != prev.draw.tex_ids) {
            continue;
        }
        // Guard against camera cuts / teleports (column-major translation is elements 12, 13, 14).
        const float dx = std::abs(cur.draw.modelview[12] - prev.draw.modelview[12]);
        const float dy = std::abs(cur.draw.modelview[13] - prev.draw.modelview[13]);
        const float dz = std::abs(cur.draw.modelview[14] - prev.draw.modelview[14]);
        if (dx + dy + dz > 500.0f) {
            continue;
        }
        for (size_t k = 0; k < 16; ++k) {
            cur.draw.mvp[k] = prev.draw.mvp[k] + (cur.draw.mvp[k] - prev.draw.mvp[k]) * t;
            cur.draw.modelview[k] = prev.draw.modelview[k] + (cur.draw.modelview[k] - prev.draw.modelview[k]) * t;
            cur.draw.normal_mat[k] = prev.draw.normal_mat[k] + (cur.draw.normal_mat[k] - prev.draw.normal_mat[k]) * t;
        }
    }
    return out;
}

void GxStateProcessor::set_projection(const float row_major_4x4[16], bool is_ortho) {
    std::lock_guard lock(mu_);
    std::memcpy(proj_mtx_.data(), row_major_4x4, sizeof(float) * 16);
    is_ortho_ = is_ortho;
}

void GxStateProcessor::load_pos_mtx(uint32_t slot, const float row_major_3x4[12]) {
    std::lock_guard lock(mu_);
    if (slot < pos_mtx_.size()) {
        std::memcpy(pos_mtx_[slot].data(), row_major_3x4, sizeof(float) * 12);
    }
}

void GxStateProcessor::set_current_mtx(uint32_t slot) {
    std::lock_guard lock(mu_);
    if (slot < pos_mtx_.size()) {
        current_mtx_ = slot;
    }
}

void GxStateProcessor::set_vtx_desc(uint32_t mask, bool use_vtxfmt1) {
    std::lock_guard lock(mu_);
    vtx_desc_mask_ = mask;
    use_vtxfmt1_ = use_vtxfmt1;
}

void GxStateProcessor::set_cull_mode(GxCullMode cull) {
    std::lock_guard lock(mu_);
    cull_ = cull;
}

void GxStateProcessor::set_blend_mode(GxBlendMode blend) {
    std::lock_guard lock(mu_);
    blend_ = blend;
    blend_state_ = gx_blend_state_from_mode(blend);
}

void GxStateProcessor::set_z_mode(bool depth_test, GxCompare func, bool depth_write) {
    std::lock_guard lock(mu_);
    depth_test_ = depth_test;
    depth_func_ = func;
    depth_write_ = depth_write;
}

void GxStateProcessor::set_material_color(float r, float g, float b, float a) {
    std::lock_guard lock(mu_);
    mat_color_ = {r, g, b, a};
}

void GxStateProcessor::set_ambient_color(float r, float g, float b, float a) {
    std::lock_guard lock(mu_);
    ambient_color_ = {r, g, b, a};
}

void GxStateProcessor::set_light_dir(float x, float y, float z, float intensity) {
    std::lock_guard lock(mu_);
    light_dir_intensity_ = {x, y, z, intensity};
}

void GxStateProcessor::set_tev_num_stages(uint32_t num_stages) {
    std::lock_guard lock(mu_);
    tev_.num_stages = std::clamp<uint32_t>(num_stages, 1u, 16u);
}

void GxStateProcessor::set_tev_stage(uint32_t stage_idx, const GxTevStage& stage) {
    std::lock_guard lock(mu_);
    if (stage_idx < 16u) {
        tev_.stages[stage_idx] = stage;
    }
}

void GxStateProcessor::set_tev_reg(uint32_t reg_idx, float r, float g, float b, float a) {
    std::lock_guard lock(mu_);
    if (reg_idx < 4u) {
        tev_.tev_regs[reg_idx] = {r, g, b, a};
    }
}

void GxStateProcessor::set_tev_konst(uint32_t reg_idx, float r, float g, float b, float a) {
    std::lock_guard lock(mu_);
    if (reg_idx < 4u) {
        tev_.konst_regs[reg_idx] = {r, g, b, a};
    }
}

void GxStateProcessor::set_alpha_compare(GxCompare comp0, uint8_t ref0, GxAlphaOp op, GxCompare comp1, uint8_t ref1) {
    std::lock_guard lock(mu_);
    tev_.alpha_comp0 = comp0;
    tev_.alpha_ref0 = static_cast<float>(ref0) / 255.0f;
    tev_.alpha_op = op;
    tev_.alpha_comp1 = comp1;
    tev_.alpha_ref1 = static_cast<float>(ref1) / 255.0f;
}

void GxStateProcessor::set_fog(GxFogType type, float start_z, float end_z, float near_z, float far_z,
                               float r, float g, float b, float a) {
    std::lock_guard lock(mu_);
    tev_.fog_type = type;
    tev_.fog_start_z = start_z;
    tev_.fog_end_z = end_z;
    tev_.fog_near_z = near_z;
    tev_.fog_far_z = far_z;
    tev_.fog_color = {r, g, b, a};
    tev_.fog_params_from_bp = false;
    tev_.enable_fog = (type != GxFogType::None);
}

void GxStateProcessor::set_fog_range_adj(bool enable, uint16_t center, const std::array<uint16_t, 10>& table) {
    std::lock_guard lock(mu_);
    tev_.fog_range_enable = enable;
    tev_.fog_range_center = static_cast<float>(center);
    tev_.fog_range_table = table;
}

void GxStateProcessor::set_lighting_enabled(bool enabled) {
    std::lock_guard lock(mu_);
    tev_.enable_lighting = enabled;
}

void GxStateProcessor::set_textures_enabled(bool enabled) {
    std::lock_guard lock(mu_);
    tev_.enable_textures = enabled;
}

void GxStateProcessor::bind_texture(uint32_t tex_map, int32_t tex_id) {
    std::lock_guard lock(mu_);
    if (tex_map < 8u) {
        bound_tex_[tex_map] = tex_id;
    }
}

void GxStateProcessor::compute_mvp_and_mv(std::array<float, 16>& out_mvp,
                                          std::array<float, 16>& out_mv,
                                          std::array<float, 16>& out_nrm,
                                          bool identity_mv) const {
    std::array<float, 16> mv{};
    if (identity_mv) {
        mv[0] = 1.0f; mv[5] = 1.0f; mv[10] = 1.0f; mv[15] = 1.0f;
    } else {
        const auto& pm = pos_mtx_[current_mtx_];
        // Convert row-major 3x4 -> column-major 4x4
        mv[0] = pm[0];  mv[4] = pm[1];  mv[8]  = pm[2];  mv[12] = pm[3];
        mv[1] = pm[4];  mv[5] = pm[5];  mv[9]  = pm[6];  mv[13] = pm[7];
        mv[2] = pm[8];  mv[6] = pm[9];  mv[10] = pm[10]; mv[14] = pm[11];
        mv[3] = 0.0f;   mv[7] = 0.0f;   mv[11] = 0.0f;   mv[15] = 1.0f;
    }

    const auto proj_vk = gx_build_vulkan_projection(
        proj_mtx_.data(), is_ortho_, active_.aspect_ratio, active_.hor_plus, 4.0f / 3.0f);

    out_mv = mv;
    if (!identity_mv && current_mtx_ < nrm_mtx_.size() && has_nrm_mtx_[current_mtx_]) {
        const auto& nm = nrm_mtx_[current_mtx_];
        out_nrm[0] = nm[0]; out_nrm[4] = nm[1]; out_nrm[8]  = nm[2]; out_nrm[12] = 0.0f;
        out_nrm[1] = nm[3]; out_nrm[5] = nm[4]; out_nrm[9]  = nm[5]; out_nrm[13] = 0.0f;
        out_nrm[2] = nm[6]; out_nrm[6] = nm[7]; out_nrm[10] = nm[8]; out_nrm[14] = 0.0f;
        out_nrm[3] = 0.0f;  out_nrm[7] = 0.0f;  out_nrm[11] = 0.0f;  out_nrm[15] = 1.0f;
    } else {
        out_nrm = mv;
    }
    out_mvp = identity_mv ? proj_vk : mul_col_major(proj_vk, mv);
}

void GxStateProcessor::emit_draw(uint32_t first_index, uint32_t index_count, bool has_vtx_color, bool env_map_uv1,
                                 bool identity_mv) {
    if (index_count == 0) return;

    GxCommandItem item{};
    item.type = GxCommandItem::Type::Draw;
    auto& d = item.draw;
    d.first_index = first_index;
    d.index_count = index_count;
    compute_mvp_and_mv(d.mvp, d.modelview, d.normal_mat, identity_mv);
    d.mat_color = mat_color_;
    d.mat_color1 = mat_color1_;
    d.ambient_color = ambient_color_;
    d.ambient_color1 = ambient_color1_;
    d.light_dir_intensity = light_dir_intensity_;
    d.chan_ctrl = chan_ctrl_;
    d.lights = lights_;
    d.lights_gen = lights_gen_;
    d.num_chans = num_chans_;
    d.use_xf_lighting = use_xf_lighting_;
    d.vtx_has_color = has_vtx_color;
    d.tev = tev_;
    d.cull = cull_;
    d.blend = blend_;
    d.blend_state = blend_state_;
    d.depth_test = depth_test_;
    d.depth_write = depth_write_;
    d.depth_func = depth_func_;
    d.tex_ids = bound_tex_;
    d.tex_samplers = tex_samplers_;
    d.tex_tluts = bound_tlut_;
    d.viewport = viewport_;
    d.scissor = scissor_;
    d.has_viewport = has_viewport_;
    d.has_scissor = has_scissor_;
    d.has_vertex_color = has_vtx_color && chan0_mat_src_vtx_;
    d.env_map_uv1 = env_map_uv1;
    d.is_ortho = is_ortho_;

    active_.max_tev_stages = std::max(active_.max_tev_stages, tev_.num_stages);
    // Coalesce consecutive draws that share identical state and contiguous indices
    // (GMA display lists often emit dozens of tiny triangle strips per material).
    if (!active_.items.empty() && active_.items.back().type == GxCommandItem::Type::Draw) {
        auto& prev = active_.items.back().draw;
        if (prev.first_index + prev.index_count == d.first_index &&
            prev.cull == d.cull &&
            prev.blend == d.blend &&
            prev.depth_test == d.depth_test &&
            prev.depth_write == d.depth_write &&
            prev.depth_func == d.depth_func &&
            prev.has_viewport == d.has_viewport &&
            prev.has_scissor == d.has_scissor &&
            prev.has_vertex_color == d.has_vertex_color &&
            prev.vtx_has_color == d.vtx_has_color &&
            prev.env_map_uv1 == d.env_map_uv1 &&
            prev.is_ortho == d.is_ortho &&
            prev.use_xf_lighting == d.use_xf_lighting &&
            prev.num_chans == d.num_chans &&
            prev.chan_ctrl == d.chan_ctrl &&
            prev.lights_gen == d.lights_gen &&
            prev.tex_ids == d.tex_ids &&
            prev.tex_samplers == d.tex_samplers &&
            prev.tex_tluts == d.tex_tluts &&
            prev.scissor == d.scissor &&
            prev.viewport == d.viewport &&
            prev.mvp == d.mvp &&
            prev.modelview == d.modelview &&
            prev.normal_mat == d.normal_mat &&
            prev.mat_color == d.mat_color &&
            prev.mat_color1 == d.mat_color1 &&
            prev.ambient_color == d.ambient_color &&
            prev.ambient_color1 == d.ambient_color1 &&
            std::memcmp(&prev.blend_state, &d.blend_state, sizeof(GxBlendState)) == 0 &&
            std::memcmp(&prev.tev, &d.tev, sizeof(GxTevConfig)) == 0) {
            prev.index_count += d.index_count;
            return;
        }
    }
    active_.items.push_back(std::move(item));
}

void GxStateProcessor::begin_primitive(uint8_t gx_prim_opcode, bool has_vertex_color, bool env_map_uv1) {
    std::lock_guard lock(mu_);
    in_primitive_ = true;
    active_prim_opcode_ = gx_prim_opcode & 0xF8u;
    active_prim_has_vtx_color_ = has_vertex_color;
    active_prim_env_map_ = env_map_uv1;
    prim_verts_.clear();
}

void GxStateProcessor::push_vertex(const GxVertex& v) {
    std::lock_guard lock(mu_);
    if (in_primitive_) {
        prim_verts_.push_back(v);
    }
}

void GxStateProcessor::end_primitive() {
    std::lock_guard lock(mu_);
    if (!in_primitive_) return;
    in_primitive_ = false;
    if (prim_verts_.size() < 3) {
        prim_verts_.clear();
        return;
    }

    const uint32_t vbase = static_cast<uint32_t>(active_.vertices.size());
    const uint32_t ibase = static_cast<uint32_t>(active_.indices.size());
    active_.vertices.insert(active_.vertices.end(), prim_verts_.begin(), prim_verts_.end());

    const uint32_t n = static_cast<uint32_t>(prim_verts_.size());
    if (active_prim_opcode_ == 0x90u) { // TRIANGLES
        for (uint32_t i = 0; i + 2 < n; i += 3) {
            active_.indices.push_back(vbase + i);
            active_.indices.push_back(vbase + i + 1);
            active_.indices.push_back(vbase + i + 2);
        }
    } else if (active_prim_opcode_ == 0x98u) { // TRIANGLESTRIP
        for (uint32_t i = 2; i < n; ++i) {
            if ((i & 1u) == 0) {
                active_.indices.push_back(vbase + i - 2);
                active_.indices.push_back(vbase + i - 1);
                active_.indices.push_back(vbase + i);
            } else {
                active_.indices.push_back(vbase + i - 1);
                active_.indices.push_back(vbase + i - 2);
                active_.indices.push_back(vbase + i);
            }
        }
    } else if (active_prim_opcode_ == 0xA0u) { // TRIANGLEFAN
        for (uint32_t i = 2; i < n; ++i) {
            active_.indices.push_back(vbase);
            active_.indices.push_back(vbase + i - 1);
            active_.indices.push_back(vbase + i);
        }
    } else if (active_prim_opcode_ == 0x80u) { // QUADS
        for (uint32_t i = 0; i + 3 < n; i += 4) {
            active_.indices.push_back(vbase + i);
            active_.indices.push_back(vbase + i + 1);
            active_.indices.push_back(vbase + i + 2);
            active_.indices.push_back(vbase + i);
            active_.indices.push_back(vbase + i + 2);
            active_.indices.push_back(vbase + i + 3);
        }
    }

    prim_verts_.clear();
    const uint32_t icount = static_cast<uint32_t>(active_.indices.size()) - ibase;
    emit_draw(ibase, icount, active_prim_has_vtx_color_, active_prim_env_map_);
}

void GxStateProcessor::set_efb_size(uint32_t width, uint32_t height) {
    std::lock_guard lock(mu_);
    if (width > 0u && height > 0u) {
        efb_width_ = width;
        efb_height_ = height;
        active_.efb_width = width;
        active_.efb_height = height;
    }
}

void GxStateProcessor::request_efb_copy(const GxEfbCopyCommand& cmd) {
    std::lock_guard lock(mu_);
    GxCommandItem item{};
    item.type = GxCommandItem::Type::EfbCopy;
    item.efb_copy = cmd;
    if (item.efb_copy.use_gx_clear_color) {
        item.efb_copy.clear_rgba = copy_clear_rgba_;
    }
    ++active_.efb_copy_count;
    active_.items.push_back(std::move(item));
}

void GxStateProcessor::write_fifo_u8(uint8_t v) {
    std::lock_guard lock(mu_);
    if (fifo_staging_.size() < kFifoRingBytes) {
        fifo_staging_.push_back(v);
    }
}

void GxStateProcessor::write_fifo_be16(uint16_t v) {
    std::lock_guard lock(mu_);
    if (fifo_staging_.size() + 2 <= kFifoRingBytes) {
        fifo_staging_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        fifo_staging_.push_back(static_cast<uint8_t>(v & 0xFFu));
    }
}

void GxStateProcessor::write_fifo_be32(uint32_t v) {
    std::lock_guard lock(mu_);
    if (fifo_staging_.size() + 4 <= kFifoRingBytes) {
        fifo_staging_.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        fifo_staging_.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        fifo_staging_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        fifo_staging_.push_back(static_cast<uint8_t>(v & 0xFFu));
    }
}

void GxStateProcessor::write_fifo_f32(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    write_fifo_be32(bits);
}

void GxStateProcessor::flush_fifo_commands() {
    std::vector<uint8_t> buf;
    {
        std::lock_guard lock(mu_);
        if (fifo_staging_.empty()) return;
        last_fifo_bytes_ = fifo_staging_.size();
        buf.swap(fifo_staging_);
    }
    submit_fifo_bytes(buf, nullptr);
}

void GxStateProcessor::rebuild_vtx_desc_mask() {
    uint32_t mask = 0;
    // Matrix indices (bits 0..8, 1 bit each in VCD_LO)
    for (uint32_t a = 0; a <= 8; ++a) {
        if ((cp_vcd_lo_ >> a) & 1u) {
            mask |= (1u << a);
        }
    }
    // POS (bits 9..10), NRM (bits 11..12), CLR0 (bits 13..14), CLR1 (bits 15..16)
    if ((cp_vcd_lo_ >> 9) & 3u) mask |= (1u << 9);
    if ((cp_vcd_lo_ >> 11) & 3u) mask |= (1u << 10);
    if ((cp_vcd_lo_ >> 13) & 3u) mask |= (1u << 11);
    if ((cp_vcd_lo_ >> 15) & 3u) mask |= (1u << 12);
    // TEX0..7 (2 bits each in VCD_HI)
    for (uint32_t t = 0; t < 8; ++t) {
        if ((cp_vcd_hi_ >> (t * 2u)) & 3u) {
            mask |= (1u << (13u + t));
        }
    }
    vtx_desc_mask_ = mask;
}

void GxStateProcessor::rebuild_proj_from_xf() {
    proj_mtx_.fill(0.0f);
    proj_mtx_[0] = xf_proj_params_[0];
    proj_mtx_[5] = xf_proj_params_[2];
    proj_mtx_[10] = xf_proj_params_[4];
    proj_mtx_[11] = xf_proj_params_[5];
    if (is_ortho_) {
        proj_mtx_[3] = xf_proj_params_[1];
        proj_mtx_[7] = xf_proj_params_[3];
        proj_mtx_[15] = 1.0f;
    } else {
        proj_mtx_[2] = xf_proj_params_[1];
        proj_mtx_[6] = xf_proj_params_[3];
        proj_mtx_[14] = -1.0f;
    }
}

void GxStateProcessor::apply_cp_register(uint8_t cp_reg, uint32_t val) {
    const uint8_t group = cp_reg & 0xF0u;
    const uint8_t idx = cp_reg & 0x0Fu;
    if (group == 0x30u) { // GX_CP_REG_MTXIDXA
        mat_idx_a_ = val;
        const uint32_t slot = (val & 0x3Fu) / 3u;
        if (slot < pos_mtx_.size()) {
            current_mtx_ = slot;
        }
    } else if (group == 0x40u) { // GX_CP_REG_MTXIDXB
        mat_idx_b_ = val;
    } else if (group == 0x50u) { // GX_CP_REG_VCD_LO
        cp_vcd_lo_ = val;
        rebuild_vtx_desc_mask();
    } else if (group == 0x60u) { // GX_CP_REG_VCD_HI
        cp_vcd_hi_ = val;
        rebuild_vtx_desc_mask();
    } else if (group == 0x70u && idx < 8u) { // GX_CP_REG_VAT_GRP0
        cp_vat_a_[idx] = val;
    } else if (group == 0x80u && idx < 8u) { // GX_CP_REG_VAT_GRP1
        cp_vat_b_[idx] = val;
    } else if (group == 0x90u && idx < 8u) { // GX_CP_REG_VAT_GRP2
        cp_vat_c_[idx] = val;
    } else if (group == 0xA0u) { // GX_CP_REG_ARRAYBASE
        cp_array_base_[idx] = val;
    } else if (group == 0xB0u) { // GX_CP_REG_ARRAYSTRIDE
        cp_array_stride_[idx] = val;
    }
}

void GxStateProcessor::apply_bp_register(uint32_t reg_val) {
    const uint8_t reg_id = static_cast<uint8_t>((reg_val >> 24) & 0xFFu);
    if (reg_id == 0x00u) { // GX_BP_REG_GENMODE
        const uint32_t num_tev = ((reg_val >> 10) & 0xFu) + 1u;
        tev_.num_stages = std::clamp<uint32_t>(num_tev, 1u, 16u);
        tev_.num_ind_stages = std::min<uint32_t>((reg_val >> 16) & 7u, 4u);
        // Note: GXSetCullMode swaps GX_CULL_FRONT (1) and GX_CULL_BACK (2) for hardware.
        const uint32_t hw_cull = (reg_val >> 14) & 3u;
        if (hw_cull == 0u) {
            cull_ = GxCullMode::None;
        } else if (hw_cull == 1u) {
            cull_ = GxCullMode::Back;
        } else {
            cull_ = GxCullMode::Front;
        }
    } else if (reg_id >= 0x06u && reg_id <= 0x0Eu) { // GX_BP_REG_IND_MTXA0..C2
        const uint32_t rel = static_cast<uint32_t>(reg_id - 0x06u);
        const uint32_t mtx_idx = rel / 3u;
        const uint32_t col_idx = rel % 3u;
        auto sext11_norm = [](uint32_t v) -> float {
            int32_t s = static_cast<int32_t>(v & 0x7FFu);
            if (s & 0x400) s |= ~0x7FF;
            return static_cast<float>(s) / 1024.0f;
        };
        tev_.ind_mtx[mtx_idx][col_idx] = sext11_norm(reg_val);
        tev_.ind_mtx[mtx_idx][3u + col_idx] = sext11_norm(reg_val >> 11);
        const uint8_t shift = static_cast<uint8_t>(col_idx * 2u);
        const uint8_t bits = static_cast<uint8_t>((reg_val >> 22) & 3u);
        tev_.ind_scale_raw[mtx_idx] = static_cast<uint8_t>(
            (tev_.ind_scale_raw[mtx_idx] & ~(3u << shift)) | (bits << shift));
        tev_.ind_scale_exp[mtx_idx] = static_cast<int8_t>(static_cast<int>(tev_.ind_scale_raw[mtx_idx]) - 17);
    } else if (reg_id >= 0x10u && reg_id <= 0x1Fu) { // GX_BP_REG_IND_CMD0..15
        tev_.stages[reg_id - 0x10u].ind_cmd = reg_val & 0x1FFFFFu;
    } else if (reg_id == 0x22u) { // GX_BP_REG_LINEPTWIDTH (lpSize)
        line_width_ = static_cast<uint8_t>(reg_val & 0xFFu);
        point_size_ = static_cast<uint8_t>((reg_val >> 8) & 0xFFu);
    } else if (reg_id == 0x25u) { // GX_BP_REG_RAS1_SS0
        tev_.ind_ss0 = reg_val & 0xFFFFu;
    } else if (reg_id == 0x26u) { // GX_BP_REG_RAS1_SS1
        tev_.ind_ss1 = reg_val & 0xFFFFu;
    } else if (reg_id == 0x27u) { // GX_BP_REG_RAS1_IREF
        tev_.ind_iref = reg_val & 0xFFFFFFu;
    } else if (reg_id == 0x20u) { // GX_BP_REG_SCISSORTL
        const int32_t top = static_cast<int32_t>(reg_val & 0x7FFu) - 342 - scissor_offset_y_;
        const int32_t left = static_cast<int32_t>((reg_val >> 12) & 0x7FFu) - 342 - scissor_offset_x_;
        scissor_[0] = static_cast<uint32_t>(std::max(0, left));
        scissor_[1] = static_cast<uint32_t>(std::max(0, top));
    } else if (reg_id == 0x21u) { // GX_BP_REG_SCISSORBR
        const int32_t bot = static_cast<int32_t>(reg_val & 0x7FFu) - 342 - scissor_offset_y_;
        const int32_t right = static_cast<int32_t>((reg_val >> 12) & 0x7FFu) - 342 - scissor_offset_x_;
        scissor_[2] = static_cast<uint32_t>(std::max(0, right - static_cast<int32_t>(scissor_[0]) + 1));
        scissor_[3] = static_cast<uint32_t>(std::max(0, bot - static_cast<int32_t>(scissor_[1]) + 1));
        has_scissor_ = true;
    } else if (reg_id == 0x59u) { // GX_BP_REG_SCISSOROFFSET
        scissor_offset_x_ = (static_cast<int32_t>(reg_val & 0x3FFu) - 171) * 2;
        scissor_offset_y_ = (static_cast<int32_t>((reg_val >> 10) & 0x3FFu) - 171) * 2;
    } else if (reg_id >= 0x28u && reg_id <= 0x2Fu) { // GX_BP_REG_RAS1_TREF0..7
        const uint32_t s0 = static_cast<uint32_t>(reg_id - 0x28u) * 2u;
        const uint32_t s1 = s0 + 1u;
        const bool en0 = ((reg_val >> 6) & 1u) != 0;
        tev_.stages[s0].tex_map = en0 ? static_cast<uint8_t>(reg_val & 7u) : 0xFFu;
        tev_.stages[s0].tex_coord = en0 ? static_cast<uint8_t>((reg_val >> 3) & 7u) : 0xFFu;
        const uint8_t ras0 = static_cast<uint8_t>((reg_val >> 7) & 7u);
        tev_.stages[s0].ras_chan = (ras0 == 7u) ? 0xFFu : ras0;

        const bool en1 = ((reg_val >> 18) & 1u) != 0;
        tev_.stages[s1].tex_map = en1 ? static_cast<uint8_t>((reg_val >> 12) & 7u) : 0xFFu;
        tev_.stages[s1].tex_coord = en1 ? static_cast<uint8_t>((reg_val >> 15) & 7u) : 0xFFu;
        const uint8_t ras1 = static_cast<uint8_t>((reg_val >> 19) & 7u);
        tev_.stages[s1].ras_chan = (ras1 == 7u) ? 0xFFu : ras1;
    } else if (reg_id == 0x40u) { // GX_BP_REG_ZMODE
        depth_test_ = (reg_val & 1u) != 0;
        depth_func_ = static_cast<GxCompare>((reg_val >> 1) & 7u);
        depth_write_ = ((reg_val >> 4) & 1u) != 0;
    } else if (reg_id == 0x41u) { // GX_BP_REG_BLENDMODE (cmode0)
        const bool blend_en = (reg_val & 1u) != 0;
        const bool logic_en = ((reg_val >> 1) & 1u) != 0;
        const bool subtract = ((reg_val >> 11) & 1u) != 0;
        const uint32_t dst_factor = (reg_val >> 5) & 7u;
        const uint32_t src_factor = (reg_val >> 8) & 7u;
        const uint32_t logic_op = (reg_val >> 12) & 0xFu;
        blend_state_.blend_enable = blend_en || subtract;
        blend_state_.subtract = subtract;
        blend_state_.logic_enable = !blend_state_.blend_enable && logic_en;
        blend_state_.logic_op = static_cast<uint8_t>(logic_op);
        blend_state_.src_factor = static_cast<uint8_t>(src_factor);
        blend_state_.dst_factor = static_cast<uint8_t>(dst_factor);
        blend_state_.color_update = ((reg_val >> 3) & 1u) != 0;
        blend_state_.alpha_update = ((reg_val >> 4) & 1u) != 0;
        if (!blend_state_.blend_enable) {
            blend_ = GxBlendMode::Opaque;
        } else if (dst_factor == 1u) { // GX_BL_ONE
            blend_ = GxBlendMode::Additive;
        } else {
            blend_ = GxBlendMode::AlphaBlend;
        }
    } else if (reg_id == 0x42u) { // GX_BP_REG_DSTALPHA (cmode1)
        blend_state_.dst_alpha = static_cast<uint8_t>(reg_val & 0xFFu);
        blend_state_.dst_alpha_enable = ((reg_val >> 8) & 1u) != 0;
    } else if (reg_id == 0x43u) { // GX_BP_REG_ZMODE / peCtrl (GXSetZCompLoc)
        z_comp_loc_ = ((reg_val >> 6) & 1u) != 0;
    } else if (reg_id == 0x4Fu) { // GX_BP_REG_COPYCLEARAR
        copy_clear_rgba_[0] = static_cast<float>(reg_val & 0xFFu) / 255.0f;
        copy_clear_rgba_[3] = static_cast<float>((reg_val >> 8) & 0xFFu) / 255.0f;
    } else if (reg_id == 0x50u) { // GX_BP_REG_COPYCLEARGB
        copy_clear_rgba_[2] = static_cast<float>(reg_val & 0xFFu) / 255.0f;
        copy_clear_rgba_[1] = static_cast<float>((reg_val >> 8) & 0xFFu) / 255.0f;
    } else if (reg_id == 0x51u) { // GX_BP_REG_COPYCLEARZ
        copy_clear_z_ = reg_val & 0x00FFFFFFu;
    } else if (reg_id == 0x64u) { // GX_BP_REG_TMEMTLUTSRC
        pending_tlut_handle_ = static_cast<int32_t>(reg_val & 0x1FFFFFu);
    } else if (reg_id == 0x65u) { // GX_BP_REG_TMEMTLUTDST
        const uint16_t tmem_offset = static_cast<uint16_t>(reg_val & 0x3FFu);
        const uint32_t size_blocks = (reg_val >> 10) & 0x7FFu;
        auto sit = tlut_sources_.find(pending_tlut_handle_);
        if (sit != tlut_sources_.end() && sit->second.data != nullptr && sit->second.num_entries > 0u) {
            uint32_t entries = sit->second.num_entries;
            if (size_blocks > 0u) {
                entries = std::min(entries, size_blocks * 16u);
            }
            entries = std::min(entries, 16384u);
            const size_t byte_len = static_cast<size_t>(entries) * 2u;
            auto existing = tlut_slots_.find(tmem_offset);
            if (existing != tlut_slots_.end() &&
                existing->second.num_entries == entries &&
                existing->second.bytes.size() == byte_len &&
                std::memcmp(existing->second.bytes.data(), sit->second.data, byte_len) == 0) {
                // Palette contents unchanged: keep existing generation to avoid redundant re-uploads.
            } else {
                LiveTlutDesc desc{};
                desc.bytes.resize(byte_len);
                std::memcpy(desc.bytes.data(), sit->second.data, byte_len);
                desc.num_entries = entries;
                desc.generation = ++live_tlut_gen_;
                tlut_slots_[tmem_offset] = std::move(desc);
            }
        }
    } else if ((reg_id >= 0x80u && reg_id <= 0x83u) || (reg_id >= 0xA0u && reg_id <= 0xA3u)) { // GX_BP_REG_SETMODE0_0..7
        const uint32_t map = (reg_id < 0xA0u) ? static_cast<uint32_t>(reg_id - 0x80u)
                                              : static_cast<uint32_t>(reg_id - 0xA0u + 4u);
        auto decode_wrap = [](uint32_t w) -> GxWrapMode {
            if (w == 1u) return GxWrapMode::Repeat;
            if (w == 2u) return GxWrapMode::Mirror;
            return GxWrapMode::Clamp;
        };
        auto& smp = tex_samplers_[map];
        smp.wrap_s = decode_wrap(reg_val & 3u);
        smp.wrap_t = decode_wrap((reg_val >> 2) & 3u);
        smp.mag_nearest = ((reg_val >> 4) & 1u) == 0u;
        const uint32_t min_filt = (reg_val >> 5) & 7u;
        smp.min_nearest = (min_filt & 4u) == 0u;
        smp.mip_mode = static_cast<uint8_t>(min_filt & 3u);
        smp.lod_bias = static_cast<float>(static_cast<int8_t>((reg_val >> 9) & 0xFFu)) / 32.0f;
        smp.max_aniso = static_cast<uint8_t>((reg_val >> 19) & 3u);
        smp.has_mode0 = true;
    } else if ((reg_id >= 0x84u && reg_id <= 0x87u) || (reg_id >= 0xA4u && reg_id <= 0xA7u)) { // GX_BP_REG_SETMODE1_0..7
        const uint32_t map = (reg_id < 0xA4u) ? static_cast<uint32_t>(reg_id - 0x84u)
                                              : static_cast<uint32_t>(reg_id - 0xA4u + 4u);
        auto& smp = tex_samplers_[map];
        smp.min_lod = static_cast<float>(reg_val & 0xFFu) / 16.0f;
        smp.max_lod = static_cast<float>((reg_val >> 8) & 0xFFu) / 16.0f;
    } else if ((reg_id >= 0x94u && reg_id <= 0x97u) || (reg_id >= 0xB4u && reg_id <= 0xB7u)) { // GX_BP_REG_SETIMAGE3_0..7
        const uint32_t map = (reg_id < 0xB4u) ? static_cast<uint32_t>(reg_id - 0x94u)
                                              : static_cast<uint32_t>(reg_id - 0xB4u + 4u);
        const uint32_t handle_id = reg_val & 0x1FFFFFu;
        if (handle_id > 0u) {
            bound_tex_[map] = static_cast<int32_t>(handle_id);
        }
    } else if ((reg_id >= 0x98u && reg_id <= 0x9Bu) || (reg_id >= 0xB8u && reg_id <= 0xBBu)) { // GX_BP_REG_SETTLUT_TEX0..7
        const uint32_t map = (reg_id < 0xB8u) ? static_cast<uint32_t>(reg_id - 0x98u)
                                              : static_cast<uint32_t>(reg_id - 0xB8u + 4u);
        bound_tlut_[map].tmem_offset = static_cast<uint16_t>(reg_val & 0x3FFu);
        bound_tlut_[map].format = static_cast<uint8_t>((reg_val >> 10) & 3u);
        bound_tlut_[map].valid = true;
    } else if (reg_id >= 0xC0u && reg_id <= 0xDFu) {
        const uint32_t stage = (reg_id - 0xC0u) >> 1;
        auto& st = tev_.stages[stage];
        if ((reg_id & 1u) == 0u) {
            // Color combiner
            st.color_in[3] = static_cast<uint8_t>(reg_val & 0xFu);
            st.color_in[2] = static_cast<uint8_t>((reg_val >> 4) & 0xFu);
            st.color_in[1] = static_cast<uint8_t>((reg_val >> 8) & 0xFu);
            st.color_in[0] = static_cast<uint8_t>((reg_val >> 12) & 0xFu);
            st.color_bias = static_cast<uint8_t>((reg_val >> 16) & 3u);
            st.color_op = static_cast<uint8_t>((reg_val >> 18) & 1u);
            st.color_clamp = ((reg_val >> 19) & 1u) != 0;
            st.color_scale = static_cast<uint8_t>((reg_val >> 20) & 3u);
            st.color_out_reg = static_cast<uint8_t>((reg_val >> 22) & 3u);
        } else {
            // Alpha combiner + swap selectors
            st.ras_swap = static_cast<uint8_t>(reg_val & 3u);
            st.tex_swap = static_cast<uint8_t>((reg_val >> 2) & 3u);
            st.alpha_in[3] = static_cast<uint8_t>((reg_val >> 4) & 7u);
            st.alpha_in[2] = static_cast<uint8_t>((reg_val >> 7) & 7u);
            st.alpha_in[1] = static_cast<uint8_t>((reg_val >> 10) & 7u);
            st.alpha_in[0] = static_cast<uint8_t>((reg_val >> 13) & 7u);
            st.alpha_bias = static_cast<uint8_t>((reg_val >> 16) & 3u);
            st.alpha_op = static_cast<uint8_t>((reg_val >> 18) & 1u);
            st.alpha_clamp = ((reg_val >> 19) & 1u) != 0;
            st.alpha_scale = static_cast<uint8_t>((reg_val >> 20) & 3u);
            st.alpha_out_reg = static_cast<uint8_t>((reg_val >> 22) & 3u);
        }
    } else if (reg_id >= 0xE0u && reg_id <= 0xE7u) { // TEVREG0..3 / KONST0..3 LO/HI
        const uint32_t ridx = (reg_id - 0xE0u) >> 1;
        const bool is_konst = (reg_val & 0x00800000u) != 0;
        const bool is_hi = (reg_id & 1u) != 0;
        if (is_konst) {
            if (!is_hi) {
                tev_.konst_regs[ridx][0] = static_cast<float>(reg_val & 0xFFu) / 255.0f;
                tev_.konst_regs[ridx][3] = static_cast<float>((reg_val >> 12) & 0xFFu) / 255.0f;
            } else {
                tev_.konst_regs[ridx][2] = static_cast<float>(reg_val & 0xFFu) / 255.0f;
                tev_.konst_regs[ridx][1] = static_cast<float>((reg_val >> 12) & 0xFFu) / 255.0f;
            }
        } else {
            auto sext11 = [](uint32_t v) -> float {
                int32_t s = static_cast<int32_t>(v & 0x7FFu);
                if (s & 0x400) s |= ~0x7FF;
                return static_cast<float>(s) / 255.0f;
            };
            if (!is_hi) {
                tev_.tev_regs[ridx][0] = sext11(reg_val);
                tev_.tev_regs[ridx][3] = sext11(reg_val >> 12);
            } else {
                tev_.tev_regs[ridx][2] = sext11(reg_val);
                tev_.tev_regs[ridx][1] = sext11(reg_val >> 12);
            }
        }
    } else if (reg_id == 0xE8u) { // GX_BP_REG_FOGRANGE
        const int32_t raw_center = static_cast<int32_t>(reg_val & 0x3FFu);
        tev_.fog_range_center = static_cast<float>(raw_center - 342);
        tev_.fog_range_enable = ((reg_val >> 10) & 1u) != 0u;
    } else if (reg_id >= 0xE9u && reg_id <= 0xEDu) { // GX_BP_REG_FOGRANGEK0..4
        const uint32_t pair = static_cast<uint32_t>(reg_id - 0xE9u);
        tev_.fog_range_table[pair * 2u] = static_cast<uint16_t>(reg_val & 0xFFFu);
        tev_.fog_range_table[pair * 2u + 1u] = static_cast<uint16_t>((reg_val >> 12) & 0xFFFu);
    } else if (reg_id == 0xEEu) { // GX_BP_REG_FOGPARAM0 (20-bit float a)
        const uint32_t a_bits = (reg_val & 0xFFFFFu) << 12;
        std::memcpy(&tev_.fog_a, &a_bits, sizeof(float));
        tev_.fog_params_from_bp = true;
    } else if (reg_id == 0xEFu) { // GX_BP_REG_FOGPARAM1 (24-bit b_mag)
        tev_.fog_b_mag = reg_val & 0xFFFFFFu;
        tev_.fog_params_from_bp = true;
    } else if (reg_id == 0xF0u) { // GX_BP_REG_FOGPARAM2 (5-bit b_shf)
        tev_.fog_b_shf = reg_val & 0x1Fu;
        tev_.fog_params_from_bp = true;
    } else if (reg_id == 0xF1u) { // GX_BP_REG_FOGPARAM3 (20-bit float c + proj + fsel)
        const uint32_t c_bits = (reg_val & 0xFFFFFu) << 12;
        std::memcpy(&tev_.fog_c, &c_bits, sizeof(float));
        const uint32_t fsel = (reg_val >> 21) & 7u;
        const uint32_t proj = (reg_val >> 20) & 1u;
        tev_.fog_type = static_cast<GxFogType>((proj << 3) | fsel);
        tev_.enable_fog = (fsel != 0u);
        tev_.fog_params_from_bp = true;
    } else if (reg_id == 0xF2u) { // GX_BP_REG_FOGCOLOR
        tev_.fog_color[0] = static_cast<float>((reg_val >> 16) & 0xFFu) / 255.0f;
        tev_.fog_color[1] = static_cast<float>((reg_val >> 8) & 0xFFu) / 255.0f;
        tev_.fog_color[2] = static_cast<float>(reg_val & 0xFFu) / 255.0f;
        tev_.fog_color[3] = 1.0f;
    } else if (reg_id == 0xF3u) { // GX_BP_REG_ALPHACOMPARE
        tev_.alpha_ref0 = static_cast<float>(reg_val & 0xFFu) / 255.0f;
        tev_.alpha_ref1 = static_cast<float>((reg_val >> 8) & 0xFFu) / 255.0f;
        tev_.alpha_comp0 = static_cast<GxCompare>((reg_val >> 16) & 7u);
        tev_.alpha_comp1 = static_cast<GxCompare>((reg_val >> 19) & 7u);
        tev_.alpha_op = static_cast<GxAlphaOp>((reg_val >> 22) & 3u);
    } else if (reg_id >= 0xF6u && reg_id <= 0xFDu) { // GX_BP_REG_TEVKSEL0..7
        const uint32_t idx = static_cast<uint32_t>(reg_id - 0xF6u);
        const uint32_t table = idx >> 1;
        if ((idx & 1u) == 0u) {
            tev_.swap_table[table][0] = static_cast<uint8_t>(reg_val & 3u);
            tev_.swap_table[table][1] = static_cast<uint8_t>((reg_val >> 2) & 3u);
        } else {
            tev_.swap_table[table][2] = static_cast<uint8_t>(reg_val & 3u);
            tev_.swap_table[table][3] = static_cast<uint8_t>((reg_val >> 2) & 3u);
        }
        const uint32_t s0 = idx * 2u;
        const uint32_t s1 = s0 + 1u;
        tev_.stages[s0].kcolor_sel = static_cast<uint8_t>((reg_val >> 4) & 0x1Fu);
        tev_.stages[s0].kalpha_sel = static_cast<uint8_t>((reg_val >> 9) & 0x1Fu);
        tev_.stages[s1].kcolor_sel = static_cast<uint8_t>((reg_val >> 14) & 0x1Fu);
        tev_.stages[s1].kalpha_sel = static_cast<uint8_t>((reg_val >> 19) & 0x1Fu);
    }
}

void GxStateProcessor::apply_xf_register(uint16_t addr, uint32_t val) {
    auto bits_to_f32 = [](uint32_t b) -> float {
        float f = 0.0f;
        std::memcpy(&f, &b, sizeof(f));
        return f;
    };

    if (addr < 256u) { // XF Matrix Memory (PNMTX0..9 at 0..119, TEXMTX0..9 + IDENTITY at 120..255)
        const float f = bits_to_f32(val);
        xf_mtx_mem_[addr] = f;
        if (addr < 120u) {
            pos_mtx_[addr / 12u][addr % 12u] = f;
        }
    } else if (addr >= 0x0400u && addr < 0x045Au) { // XF Normal Matrix Memory (PNMTX0..9, 9 floats each)
        const uint32_t off = static_cast<uint32_t>(addr - 0x0400u);
        const uint32_t slot = off / 9u;
        const uint32_t elem = off % 9u;
        nrm_mtx_[slot][elem] = bits_to_f32(val);
        has_nrm_mtx_[slot] = true;
    } else if (addr >= 0x0500u && addr < 0x0600u) { // XF Dual / Post-Transform Texture Matrix Memory
        xf_dual_mtx_mem_[addr - 0x0500u] = bits_to_f32(val);
    } else if (addr >= 0x0600u && addr < 0x0680u) { // XF Hardware Lights 0..7 (16 words each)
        const uint32_t light_idx = (addr - 0x0600u) >> 4;
        const uint32_t field = (addr - 0x0600u) & 0xFu;
        GxLight& l = lights_[light_idx];
        switch (field) {
        case 3u: // RGBA8 color
            l.color[0] = static_cast<float>((val >> 24) & 0xFFu) / 255.0f;
            l.color[1] = static_cast<float>((val >> 16) & 0xFFu) / 255.0f;
            l.color[2] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
            l.color[3] = static_cast<float>(val & 0xFFu) / 255.0f;
            break;
        case 4u: case 5u: case 6u:
            l.cos_att[field - 4u] = bits_to_f32(val);
            break;
        case 7u: case 8u: case 9u:
            l.dist_att[field - 7u] = bits_to_f32(val);
            break;
        case 10u: case 11u: case 12u:
            l.pos[field - 10u] = bits_to_f32(val);
            break;
        case 13u: case 14u: case 15u:
            l.dir[field - 13u] = bits_to_f32(val);
            break;
        default:
            break;
        }
        ++lights_gen_;
        use_xf_lighting_ = true;
    } else if (addr == 0x1009u) { // NUMCOLORS
        num_chans_ = static_cast<uint8_t>(val & 0x3u);
    } else if (addr == 0x100Au) { // AMBIENT0
        ambient_color_[0] = static_cast<float>((val >> 24) & 0xFFu) / 255.0f;
        ambient_color_[1] = static_cast<float>((val >> 16) & 0xFFu) / 255.0f;
        ambient_color_[2] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
        ambient_color_[3] = static_cast<float>(val & 0xFFu) / 255.0f;
    } else if (addr == 0x100Bu) { // AMBIENT1
        ambient_color1_[0] = static_cast<float>((val >> 24) & 0xFFu) / 255.0f;
        ambient_color1_[1] = static_cast<float>((val >> 16) & 0xFFu) / 255.0f;
        ambient_color1_[2] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
        ambient_color1_[3] = static_cast<float>(val & 0xFFu) / 255.0f;
    } else if (addr == 0x100Cu) { // MATERIAL0
        mat_color_[0] = static_cast<float>((val >> 24) & 0xFFu) / 255.0f;
        mat_color_[1] = static_cast<float>((val >> 16) & 0xFFu) / 255.0f;
        mat_color_[2] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
        mat_color_[3] = static_cast<float>(val & 0xFFu) / 255.0f;
    } else if (addr == 0x100Du) { // MATERIAL1
        mat_color1_[0] = static_cast<float>((val >> 24) & 0xFFu) / 255.0f;
        mat_color1_[1] = static_cast<float>((val >> 16) & 0xFFu) / 255.0f;
        mat_color1_[2] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
        mat_color1_[3] = static_cast<float>(val & 0xFFu) / 255.0f;
    } else if (addr >= 0x100Eu && addr <= 0x1011u) { // COLOR0CNTRL, COLOR1CNTRL, ALPHA0CNTRL, ALPHA1CNTRL
        const uint32_t idx = addr - 0x100Eu;
        chan_ctrl_[idx] = val;
        if (idx == 0u) {
            chan0_mat_src_vtx_ = (val & 1u) != 0u;
            tev_.enable_lighting = ((val >> 1) & 1u) != 0u;
        }
        use_xf_lighting_ = true;
    } else if (addr == 0x1012u) { // DUALTEXTRANS
        xf_dual_tex_enable_ = (val & 1u) != 0u;
    } else if (addr == 0x1018u) { // MATRIXINDEX0
        mat_idx_a_ = val;
        const uint32_t slot = (val & 0x3Fu) / 3u;
        if (slot < pos_mtx_.size()) {
            current_mtx_ = slot;
        }
    } else if (addr == 0x1019u) { // MATRIXINDEX1
        mat_idx_b_ = val;
    } else if (addr >= 0x101Au && addr <= 0x101Fu) { // SCALEX..OFFSETZ (Viewport)
        xf_viewport_raw_[addr - 0x101Au] = bits_to_f32(val);
        if (addr == 0x101Fu) {
            const float sx = xf_viewport_raw_[0];
            const float sy = xf_viewport_raw_[1];
            const float sz = xf_viewport_raw_[2];
            const float ox = xf_viewport_raw_[3];
            const float oy = xf_viewport_raw_[4];
            const float oz = xf_viewport_raw_[5];
            constexpr float kZScale = 16777215.0f;
            viewport_[0] = ox - 342.0f - sx;
            viewport_[1] = oy - 342.0f + sy;
            viewport_[2] = sx * 2.0f;
            viewport_[3] = -sy * 2.0f;
            viewport_[4] = (oz - sz) / kZScale;
            viewport_[5] = oz / kZScale;
            has_viewport_ = true;
        }
    } else if (addr >= 0x1020u && addr <= 0x1025u) { // PROJECTIONA..F
        xf_proj_params_[addr - 0x1020u] = bits_to_f32(val);
    } else if (addr == 0x1026u) { // PROJECTORTHO
        is_ortho_ = (val != 0u);
        rebuild_proj_from_xf();
    } else if (addr == 0x103Fu) { // NUMTEX
        num_tex_gens_ = val & 0xFu;
    } else if (addr >= 0x1040u && addr <= 0x1047u) { // TEX0..7
        xf_tex_gen_[addr - 0x1040u] = val;
    } else if (addr >= 0x1050u && addr <= 0x1057u) { // DUALTEX0..7
        xf_dual_tex_[addr - 0x1050u] = val;
    }
}

std::array<float, 2> GxStateProcessor::eval_tex_coord(uint32_t coord_idx,
                                                      const float pos[3],
                                                      const float nrm[3],
                                                      const std::array<std::array<float, 2>, 8>& raw_uvs,
                                                      const std::array<uint8_t, 8>& vtx_tex_mtx,
                                                      uint8_t vtx_tex_mtx_mask) const {
    if (coord_idx >= 8u) {
        return {0.0f, 0.0f};
    }
    const uint32_t reg = xf_tex_gen_[coord_idx];
    if (num_tex_gens_ == 0u || reg == 0u) {
        return raw_uvs[coord_idx];
    }

    const uint32_t proj = (reg >> 1) & 1u;       // 0 = 2x4 (ST), 1 = 3x4 (STQ)
    const uint32_t inputform = (reg >> 2) & 1u;  // 0 = AB11, 1 = ABC1
    const uint32_t texgentype = (reg >> 4) & 7u; // 0 = regular mtx
    const uint32_t sourcerow = (reg >> 7) & 0x1Fu;

    if (texgentype != 0u) {
        return raw_uvs[coord_idx];
    }

    float ix = 0.0f, iy = 0.0f, iz = 1.0f, iw = 1.0f;
    if (sourcerow == 0u) { // GX_TG_POS
        ix = pos[0]; iy = pos[1]; iz = pos[2]; iw = 1.0f;
    } else if (sourcerow == 1u) { // GX_TG_NRM
        ix = nrm[0]; iy = nrm[1]; iz = nrm[2]; iw = 1.0f;
    } else if (sourcerow >= 5u && sourcerow <= 12u) { // GX_TG_TEX0..7
        const uint32_t src_t = sourcerow - 5u;
        ix = raw_uvs[src_t][0];
        iy = raw_uvs[src_t][1];
        iz = (inputform == 0u) ? 1.0f : 0.0f;
        iw = 1.0f;
    } else {
        return raw_uvs[coord_idx];
    }

    uint32_t mtx_id = 60u;
    if ((vtx_tex_mtx_mask & (1u << coord_idx)) != 0u) {
        mtx_id = vtx_tex_mtx[coord_idx] & 0x3Fu;
    } else if (coord_idx < 4u) {
        mtx_id = (mat_idx_a_ >> (6u + coord_idx * 6u)) & 0x3Fu;
    } else {
        mtx_id = (mat_idx_b_ >> ((coord_idx - 4u) * 6u)) & 0x3Fu;
    }

    float ox = ix, oy = iy, oz = iz;
    if (mtx_id != 60u) {
        const uint32_t base = mtx_id * 4u;
        if (proj != 0u && base + 12u <= xf_mtx_mem_.size()) {
            const float* m = &xf_mtx_mem_[base];
            ox = m[0] * ix + m[1] * iy + m[2] * iz + m[3] * iw;
            oy = m[4] * ix + m[5] * iy + m[6] * iz + m[7] * iw;
            oz = m[8] * ix + m[9] * iy + m[10] * iz + m[11] * iw;
        } else if (base + 8u <= xf_mtx_mem_.size()) {
            const float* m = &xf_mtx_mem_[base];
            ox = m[0] * ix + m[1] * iy + m[2] * iz + m[3] * iw;
            oy = m[4] * ix + m[5] * iy + m[6] * iz + m[7] * iw;
            oz = 1.0f;
        }
    } else if (proj == 0u) {
        oz = 1.0f;
    }

    bool do_div = (proj != 0u);
    if (xf_dual_tex_enable_) {
        const uint32_t dual_reg = xf_dual_tex_[coord_idx];
        const uint32_t dual_idx = dual_reg & 0x3Fu;
        if ((dual_reg & 0x100u) != 0u) {
            const float len = std::sqrt(ox * ox + oy * oy + oz * oz);
            if (len > 1e-6f) {
                ox /= len; oy /= len; oz /= len;
            }
        }
        if (dual_idx != 61u && dual_idx * 4u + 12u <= xf_dual_mtx_mem_.size()) {
            const float* dm = &xf_dual_mtx_mem_[dual_idx * 4u];
            const float dx = dm[0] * ox + dm[1] * oy + dm[2] * oz + dm[3];
            const float dy = dm[4] * ox + dm[5] * oy + dm[6] * oz + dm[7];
            const float dz = dm[8] * ox + dm[9] * oy + dm[10] * oz + dm[11];
            ox = dx; oy = dy; oz = dz;
            do_div = true;
        }
    }

    if (do_div && std::fabs(oz) > 1e-6f) {
        return {ox / oz, oy / oz};
    }
    return {ox, oy};
}

bool GxStateProcessor::submit_fifo_bytes(std::span<const uint8_t> bytes, std::string* error_out) {
    std::lock_guard lock(mu_);
    auto fail = [&](std::string msg) -> bool {
        ++fifo_error_count_;
        last_fifo_error_ = msg;
        if (error_out) *error_out = std::move(msg);
        return false;
    };
    ByteReader br(bytes);
    while (!br.at_eof()) {
        const uint8_t cmd = br.read_u8();
        if (!br.ok()) break;

        if (cmd == 0x00u) {
            continue;
        }
        if (cmd == 0x08u) { // CP reg
            const uint8_t cp_reg = br.read_u8();
            const uint32_t val = br.read_be32();
            if (!br.ok()) {
                return fail("Truncated GX CP register packet.");
            }
            apply_cp_register(cp_reg, val);
        } else if (cmd == 0x48u) { // GX_FIFO_CMD_INVAL_VTX (1-byte command)
            continue;
        } else if (cmd == 0x10u) { // XF reg
            const uint16_t count_m1 = br.read_be16();
            const uint16_t base_addr = br.read_be16();
            const uint32_t count = static_cast<uint32_t>(count_m1 & 0x0FFFu) + 1u;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t val = br.read_be32();
                if (!br.ok()) {
                    return fail("Truncated GX XF register packet.");
                }
                apply_xf_register(static_cast<uint16_t>(base_addr + i), val);
            }
        } else if (cmd == 0x61u) { // BP reg
            const uint32_t val = br.read_be32();
            if (!br.ok()) {
                return fail("Truncated GX BP register packet.");
            }
            apply_bp_register(val);
        } else if (cmd == 0x20u || cmd == 0x28u || cmd == 0x30u || cmd == 0x38u) {
            br.skip(4);
        } else if ((cmd & 0xF8u) >= 0x80u && (cmd & 0xF8u) <= 0xB8u) {
            const uint8_t prim = cmd & 0xF8u;
            const uint32_t fmt = cmd & 0x07u;
            const size_t prim_start = br.tell() - 1;
            const uint16_t vcount = br.read_be16();
            if (!br.ok()) {
                return fail("Truncated GX FIFO draw header.");
            }

            std::vector<GxVertex> tmp_v;
            std::vector<uint32_t> tmp_i;
            bool has_vtx_color = false;
            bool use_identity_mv = false;

            if (cp_vcd_lo_ == 0u && cp_vcd_hi_ == 0u) {
                // Legacy path for synthetic tests that call set_vtx_desc() without CP VCD/VAT writes.
                const bool is_fmt1 = use_vtxfmt1_ || (fmt == 1u);
                size_t vbytes = 0;
                for (uint32_t a = 0; a <= 8; ++a) {
                    if (vtx_desc_mask_ & (1u << a)) vbytes += 1;
                }
                if (vtx_desc_mask_ & (1u << 9)) vbytes += (is_fmt1 ? 6u : 12u);
                if (vtx_desc_mask_ & (1u << 25)) vbytes += (is_fmt1 ? 18u : 36u);
                else if (vtx_desc_mask_ & (1u << 10)) vbytes += (is_fmt1 ? 6u : 12u);
                if (vtx_desc_mask_ & (1u << 11)) vbytes += 4u;
                if (vtx_desc_mask_ & (1u << 12)) vbytes += 4u;
                for (uint32_t a = 13; a <= 20; ++a) {
                    if (vtx_desc_mask_ & (1u << a)) vbytes += ((is_fmt1 && a <= 15) ? 4u : 8u);
                }
                const size_t total_prim_bytes = 3u + static_cast<size_t>(vcount) * vbytes;
                if (prim_start + total_prim_bytes > bytes.size()) {
                    return fail("Truncated GX FIFO draw packet.");
                }
                GxDisplayListOptions opts{};
                opts.use_vtxfmt1 = use_vtxfmt1_;
                opts.vtx_desc_mask = vtx_desc_mask_;
                std::string dl_err;
                if (!decode_gx_display_list(bytes.subspan(prim_start, total_prim_bytes),
                                            opts, tmp_v, tmp_i, &dl_err)) {
                    return fail(dl_err.empty() ? "Failed decoding GX display list." : std::move(dl_err));
                }
                br.seek(prim_start + total_prim_bytes);
                has_vtx_color = (vtx_desc_mask_ & (1u << 11)) != 0;
            } else {
                // Full GameCube CP VCD + VAT vertex decoder.
                const uint32_t va = cp_vat_a_[fmt];
                const uint32_t vb = cp_vat_b_[fmt];
                const uint32_t vc = cp_vat_c_[fmt];

                const uint32_t pos_mode = (cp_vcd_lo_ >> 9) & 3u;
                const uint32_t nrm_mode = (cp_vcd_lo_ >> 11) & 3u;
                const uint32_t clr0_mode = (cp_vcd_lo_ >> 13) & 3u;
                const uint32_t clr1_mode = (cp_vcd_lo_ >> 15) & 3u;
                has_vtx_color = (clr0_mode != 0u);

                const uint32_t pos_cnt = (va & 1u) ? 3u : 2u;
                const uint32_t pos_type = (va >> 1) & 7u;
                const uint32_t pos_frac = (va >> 4) & 31u;
                const float pos_scale = (pos_type == 4u) ? 1.0f : std::ldexp(1.0f, -static_cast<int>(pos_frac));

                const uint32_t nrm_is_nbt = (va >> 9) & 1u;
                const uint32_t nrm_type = (va >> 10) & 7u;
                const uint32_t nrm_nbt3 = (va >> 31) & 1u;
                const float nrm_scale = (nrm_type == 1u) ? std::ldexp(1.0f, -6)
                                      : (nrm_type == 3u) ? std::ldexp(1.0f, -14)
                                                         : 1.0f;

                const uint32_t clr0_type = (va >> 14) & 7u;
                const uint32_t clr1_type = (va >> 18) & 7u;

                uint32_t tex_mode[8]{};
                uint32_t tex_cnt[8]{};
                uint32_t tex_type[8]{};
                float tex_scale[8]{};
                for (uint32_t t = 0; t < 8u; ++t) {
                    tex_mode[t] = (cp_vcd_hi_ >> (t * 2u)) & 3u;
                    uint32_t cnt_bit = 0u, type_bits = 4u, frac_bits = 0u;
                    switch (t) {
                    case 0: cnt_bit = (va >> 21) & 1u; type_bits = (va >> 22) & 7u; frac_bits = (va >> 25) & 31u; break;
                    case 1: cnt_bit = (vb >> 0) & 1u;  type_bits = (vb >> 1) & 7u;  frac_bits = (vb >> 4) & 31u;  break;
                    case 2: cnt_bit = (vb >> 9) & 1u;  type_bits = (vb >> 10) & 7u; frac_bits = (vb >> 13) & 31u; break;
                    case 3: cnt_bit = (vb >> 18) & 1u; type_bits = (vb >> 19) & 7u; frac_bits = (vb >> 22) & 31u; break;
                    case 4: cnt_bit = (vb >> 27) & 1u; type_bits = (vb >> 28) & 7u; frac_bits = (vc >> 0) & 31u;  break;
                    case 5: cnt_bit = (vc >> 5) & 1u;  type_bits = (vc >> 6) & 7u;  frac_bits = (vc >> 9) & 31u;  break;
                    case 6: cnt_bit = (vc >> 14) & 1u; type_bits = (vc >> 15) & 7u; frac_bits = (vc >> 18) & 31u; break;
                    case 7: cnt_bit = (vc >> 23) & 1u; type_bits = (vc >> 24) & 7u; frac_bits = (vc >> 27) & 31u; break;
                    }
                    tex_cnt[t] = cnt_bit ? 2u : 1u;
                    tex_type[t] = type_bits;
                    tex_scale[t] = (type_bits == 4u) ? 1.0f : std::ldexp(1.0f, -static_cast<int>(frac_bits));
                }

                auto read_comp = [&](uint32_t comp_type, float scale) -> float {
                    switch (comp_type) {
                    case 0u: return static_cast<float>(br.read_u8()) * scale;
                    case 1u: return static_cast<float>(static_cast<int8_t>(br.read_u8())) * scale;
                    case 2u: return static_cast<float>(br.read_be16()) * scale;
                    case 3u: return static_cast<float>(static_cast<int16_t>(br.read_be16())) * scale;
                    case 4u:
                    default: {
                        const uint32_t bits = br.read_be32();
                        float f = 0.0f;
                        std::memcpy(&f, &bits, sizeof(f));
                        return f;
                    }
                    }
                };

                auto read_color = [&](uint32_t ctype) -> std::array<float, 4> {
                    switch (ctype) {
                    case 0u: { // RGB565
                        const uint16_t c = br.read_be16();
                        return {((c >> 11) & 31u) / 31.0f, ((c >> 5) & 63u) / 63.0f, (c & 31u) / 31.0f, 1.0f};
                    }
                    case 1u: { // RGB8
                        const float r = br.read_u8() / 255.0f;
                        const float g = br.read_u8() / 255.0f;
                        const float b = br.read_u8() / 255.0f;
                        return {r, g, b, 1.0f};
                    }
                    case 2u: { // RGBX8
                        const float r = br.read_u8() / 255.0f;
                        const float g = br.read_u8() / 255.0f;
                        const float b = br.read_u8() / 255.0f;
                        (void)br.read_u8();
                        return {r, g, b, 1.0f};
                    }
                    case 3u: { // RGBA4
                        const uint16_t c = br.read_be16();
                        return {((c >> 12) & 15u) / 15.0f, ((c >> 8) & 15u) / 15.0f,
                                ((c >> 4) & 15u) / 15.0f, (c & 15u) / 15.0f};
                    }
                    case 4u: { // RGBA6
                        const uint32_t v = (static_cast<uint32_t>(br.read_u8()) << 16) |
                                           (static_cast<uint32_t>(br.read_u8()) << 8) |
                                           static_cast<uint32_t>(br.read_u8());
                        return {((v >> 18) & 63u) / 63.0f, ((v >> 12) & 63u) / 63.0f,
                                ((v >> 6) & 63u) / 63.0f, (v & 63u) / 63.0f};
                    }
                    case 5u: // RGBA8
                    default: {
                        const float r = br.read_u8() / 255.0f;
                        const float g = br.read_u8() / 255.0f;
                        const float b = br.read_u8() / 255.0f;
                        const float a = br.read_u8() / 255.0f;
                        return {r, g, b, a};
                    }
                    }
                };

                const bool has_pnmtxidx = (cp_vcd_lo_ & 1u) != 0u;
                use_identity_mv = has_pnmtxidx;
                tmp_v.reserve(vcount);
                for (uint16_t vi = 0; vi < vcount; ++vi) {
                    GxVertex v{};
                    v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
                    v.color[0] = 1.0f; v.color[1] = 1.0f; v.color[2] = 1.0f; v.color[3] = 1.0f;

                    uint32_t vtx_mtx_slot = current_mtx_;
                    std::array<uint8_t, 8> vtx_tex_mtx{};
                    uint8_t vtx_tex_mtx_mask = 0u;
                    for (uint32_t m = 0; m <= 8u; ++m) {
                        if ((cp_vcd_lo_ >> m) & 1u) {
                            const uint8_t idx = br.read_u8();
                            if (m == 0u) {
                                const uint32_t slot = static_cast<uint32_t>(idx) / 3u;
                                if (slot < pos_mtx_.size()) {
                                    vtx_mtx_slot = slot;
                                }
                            } else {
                                vtx_tex_mtx[m - 1u] = idx;
                                vtx_tex_mtx_mask |= static_cast<uint8_t>(1u << (m - 1u));
                            }
                        }
                    }
                    if (pos_mode == 1u) {
                        v.pos[0] = read_comp(pos_type, pos_scale);
                        v.pos[1] = read_comp(pos_type, pos_scale);
                        v.pos[2] = (pos_cnt == 3u) ? read_comp(pos_type, pos_scale) : 0.0f;
                    } else if (pos_mode == 2u) {
                        br.skip(1);
                    } else if (pos_mode == 3u) {
                        br.skip(2);
                    }

                    if (nrm_mode == 1u) {
                        v.normal[0] = read_comp(nrm_type, nrm_scale);
                        v.normal[1] = read_comp(nrm_type, nrm_scale);
                        v.normal[2] = read_comp(nrm_type, nrm_scale);
                        if (nrm_is_nbt) {
                            for (int k = 0; k < 6; ++k) (void)read_comp(nrm_type, nrm_scale);
                        }
                    } else if (nrm_mode == 2u) {
                        br.skip((nrm_is_nbt && nrm_nbt3) ? 3 : 1);
                    } else if (nrm_mode == 3u) {
                        br.skip((nrm_is_nbt && nrm_nbt3) ? 6 : 2);
                    }

                    if (has_pnmtxidx) {
                        const auto& pm = pos_mtx_[vtx_mtx_slot];
                        const float px = v.pos[0], py = v.pos[1], pz = v.pos[2];
                        v.pos[0] = pm[0] * px + pm[1] * py + pm[2] * pz + pm[3];
                        v.pos[1] = pm[4] * px + pm[5] * py + pm[6] * pz + pm[7];
                        v.pos[2] = pm[8] * px + pm[9] * py + pm[10] * pz + pm[11];
                        const float nx = v.normal[0], ny = v.normal[1], nz = v.normal[2];
                        if (has_nrm_mtx_[vtx_mtx_slot]) {
                            const auto& nm = nrm_mtx_[vtx_mtx_slot];
                            v.normal[0] = nm[0] * nx + nm[1] * ny + nm[2] * nz;
                            v.normal[1] = nm[3] * nx + nm[4] * ny + nm[5] * nz;
                            v.normal[2] = nm[6] * nx + nm[7] * ny + nm[8] * nz;
                        } else {
                            v.normal[0] = pm[0] * nx + pm[1] * ny + pm[2] * nz;
                            v.normal[1] = pm[4] * nx + pm[5] * ny + pm[6] * nz;
                            v.normal[2] = pm[8] * nx + pm[9] * ny + pm[10] * nz;
                        }
                    }

                    if (clr0_mode == 1u) {
                        const auto c = read_color(clr0_type);
                        v.color[0] = c[0]; v.color[1] = c[1]; v.color[2] = c[2]; v.color[3] = c[3];
                    } else if (clr0_mode == 2u) {
                        br.skip(1);
                    } else if (clr0_mode == 3u) {
                        br.skip(2);
                    }

                    if (clr1_mode == 1u) {
                        (void)read_color(clr1_type);
                    } else if (clr1_mode == 2u) {
                        br.skip(1);
                    } else if (clr1_mode == 3u) {
                        br.skip(2);
                    }

                    std::array<std::array<float, 2>, 8> raw_uvs{};
                    for (uint32_t t = 0; t < 8u; ++t) {
                        if (tex_mode[t] == 1u) {
                            raw_uvs[t][0] = read_comp(tex_type[t], tex_scale[t]);
                            raw_uvs[t][1] = (tex_cnt[t] == 2u) ? read_comp(tex_type[t], tex_scale[t]) : 0.0f;
                        } else if (tex_mode[t] == 2u) {
                            br.skip(1);
                        } else if (tex_mode[t] == 3u) {
                            br.skip(2);
                        }
                    }
                    float* uv_dst[8] = {v.uv0, v.uv1, v.uv2, v.uv3, v.uv4, v.uv5, v.uv6, v.uv7};
                    const uint32_t eval_count = (num_tex_gens_ > 0u) ? std::min<uint32_t>(num_tex_gens_, 8u) : 8u;
                    for (uint32_t t = 0; t < eval_count; ++t) {
                        const auto uv = eval_tex_coord(t, v.pos, v.normal, raw_uvs, vtx_tex_mtx, vtx_tex_mtx_mask);
                        uv_dst[t][0] = uv[0];
                        uv_dst[t][1] = uv[1];
                    }

                    if (!br.ok()) {
                        return fail("Truncated GX FIFO draw packet.");
                    }
                    tmp_v.push_back(v);
                }

                if (prim == 0x90u) { // TRIANGLES
                    for (uint32_t i = 0; i + 2 < vcount; i += 3) {
                        tmp_i.push_back(i);
                        tmp_i.push_back(i + 1);
                        tmp_i.push_back(i + 2);
                    }
                } else if (prim == 0x98u) { // TRIANGLESTRIP
                    for (uint32_t i = 2; i < vcount; ++i) {
                        if ((i & 1u) == 0u) {
                            tmp_i.push_back(i - 2);
                            tmp_i.push_back(i - 1);
                            tmp_i.push_back(i);
                        } else {
                            tmp_i.push_back(i - 1);
                            tmp_i.push_back(i - 2);
                            tmp_i.push_back(i);
                        }
                    }
                } else if (prim == 0xA0u) { // TRIANGLEFAN
                    for (uint32_t i = 2; i < vcount; ++i) {
                        tmp_i.push_back(0);
                        tmp_i.push_back(i - 1);
                        tmp_i.push_back(i);
                    }
                } else if (prim == 0x80u) { // QUADS
                    for (uint32_t i = 0; i + 3 < vcount; i += 4) {
                        tmp_i.push_back(i);
                        tmp_i.push_back(i + 1);
                        tmp_i.push_back(i + 2);
                        tmp_i.push_back(i);
                        tmp_i.push_back(i + 2);
                        tmp_i.push_back(i + 3);
                    }
                }
            }

            if (!tmp_i.empty()) {
                const uint32_t vbase = static_cast<uint32_t>(active_.vertices.size());
                const uint32_t ibase = static_cast<uint32_t>(active_.indices.size());
                active_.vertices.insert(active_.vertices.end(), tmp_v.begin(), tmp_v.end());
                for (uint32_t idx : tmp_i) {
                    active_.indices.push_back(vbase + idx);
                }
                emit_draw(ibase, static_cast<uint32_t>(tmp_i.size()), has_vtx_color, false, use_identity_mv);
            }
        } else {
            return fail("Unsupported GX FIFO opcode: 0x" + std::to_string(cmd));
        }
    }
    return true;
}

uint64_t GxStateProcessor::frames_ended() const {
    std::lock_guard lock(mu_);
    return frames_ended_;
}

size_t GxStateProcessor::last_fifo_bytes() const {
    std::lock_guard lock(mu_);
    return last_fifo_bytes_;
}

uint64_t GxStateProcessor::fifo_error_count() const {
    std::lock_guard lock(mu_);
    return fifo_error_count_;
}

std::string GxStateProcessor::last_fifo_error() const {
    std::lock_guard lock(mu_);
    return last_fifo_error_;
}

GxStateProcessor::DecodedState GxStateProcessor::decoded_state() const {
    std::lock_guard lock(mu_);
    DecodedState s{};
    s.proj_mtx = proj_mtx_;
    s.is_ortho = is_ortho_;
    s.current_pos_mtx = pos_mtx_[current_mtx_];
    s.current_nrm_mtx = nrm_mtx_[current_mtx_];
    s.has_current_nrm_mtx = has_nrm_mtx_[current_mtx_];
    s.current_mtx = current_mtx_;
    s.vtx_desc_mask = vtx_desc_mask_;
    s.cp_vcd_lo = cp_vcd_lo_;
    s.cp_vcd_hi = cp_vcd_hi_;
    s.cull = cull_;
    s.blend = blend_;
    s.blend_state = blend_state_;
    s.depth_test = depth_test_;
    s.depth_write = depth_write_;
    s.depth_func = depth_func_;
    s.z_comp_loc = z_comp_loc_;
    s.line_width = line_width_;
    s.point_size = point_size_;
    s.mat_color = mat_color_;
    s.mat_color1 = mat_color1_;
    s.ambient_color = ambient_color_;
    s.ambient_color1 = ambient_color1_;
    s.chan_ctrl = chan_ctrl_;
    s.lights = lights_;
    s.num_chans = num_chans_;
    s.use_xf_lighting = use_xf_lighting_;
    s.copy_clear_rgba = copy_clear_rgba_;
    s.copy_clear_z = copy_clear_z_;
    s.viewport = viewport_;
    s.scissor = scissor_;
    s.bound_tex = bound_tex_;
    s.tex_samplers = tex_samplers_;
    s.tex_tluts = bound_tlut_;
    s.tev = tev_;
    return s;
}

GxStateProcessor& global_gx_state() {
    static GxStateProcessor instance;
    return instance;
}

void GxStateProcessor::register_texture(int32_t tex_id,
                                        const void* data,
                                        uint32_t width,
                                        uint32_t height,
                                        uint32_t gx_fmt,
                                        bool force_invalidate,
                                        uint32_t mip_levels) {
    if (tex_id <= 0 || !data || width == 0 || height == 0) {
        return;
    }
    const uint32_t mips = std::max(1u, mip_levels);
    std::lock_guard lock(mu_);
    auto it = live_textures_.find(tex_id);
    const bool meta_same = (it != live_textures_.end() &&
                            it->second.data == data &&
                            it->second.width == width &&
                            it->second.height == height &&
                            it->second.gx_fmt == gx_fmt &&
                            it->second.mip_levels == mips);
    if (meta_same && !force_invalidate) {
        return;
    }
    // Never dereference `data` here (GXInitTexObj* buffers may be uninitialized or populated later);
    // GxVulkanBackend deduplicates unchanged pixel bytes at render/upload time.
    const uint64_t gen = ++live_texture_gen_;
    live_textures_[tex_id] = LiveTextureDesc{data, width, height, gx_fmt, mips, gen};
}

void GxStateProcessor::register_tlut_data(int32_t tlut_handle, const void* data, uint32_t num_entries) {
    if (tlut_handle <= 0 || !data || num_entries == 0u) {
        return;
    }
    std::lock_guard lock(mu_);
    tlut_sources_[tlut_handle] = TlutSourceData{data, num_entries};
}

void GxStateProcessor::invalidate_texture(int32_t tex_id) {
    if (tex_id <= 0) {
        return;
    }
    std::lock_guard lock(mu_);
    auto it = live_textures_.find(tex_id);
    if (it != live_textures_.end()) {
        it->second.generation = ++live_texture_gen_;
    }
}

bool GxStateProcessor::lookup_texture(int32_t tex_id, LiveTextureDesc& out) const {
    std::lock_guard lock(mu_);
    auto it = live_textures_.find(tex_id);
    if (it == live_textures_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

bool GxStateProcessor::lookup_tlut(uint16_t tmem_offset, LiveTlutDesc& out) const {
    std::lock_guard lock(mu_);
    auto it = tlut_slots_.find(tmem_offset);
    if (it == tlut_slots_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

namespace {

inline uint32_t map_efb_readback_coord(uint16_t efb_coord, uint32_t efb_dim, uint32_t buf_dim) {
    if (buf_dim == 0u) {
        return 0u;
    }
    if (efb_dim == 0u || buf_dim == efb_dim) {
        return std::min<uint32_t>(efb_coord, buf_dim - 1u);
    }
    const float scaled = (static_cast<float>(efb_coord) + 0.5f) *
                         (static_cast<float>(buf_dim) / static_cast<float>(efb_dim));
    const int32_t idx = static_cast<int32_t>(std::floor(scaled));
    return static_cast<uint32_t>(std::clamp(idx, 0, static_cast<int32_t>(buf_dim - 1u)));
}

} // namespace

void GxStateProcessor::publish_efb_readback_rgba_d32f(uint32_t buf_w,
                                                      uint32_t buf_h,
                                                      uint32_t efb_w,
                                                      uint32_t efb_h,
                                                      const uint8_t* rgba8,
                                                      const float* depth_f32) {
    if (buf_w == 0u || buf_h == 0u || !rgba8 || !depth_f32) {
        return;
    }
    const size_t pixel_count = static_cast<size_t>(buf_w) * static_cast<size_t>(buf_h);
    std::lock_guard lock(efb_readback_mu_);
    efb_readback_.width = buf_w;
    efb_readback_.height = buf_h;
    efb_readback_.efb_width = std::max(1u, efb_w);
    efb_readback_.efb_height = std::max(1u, efb_h);
    efb_readback_.rgba8.resize(pixel_count * 4u);
    std::memcpy(efb_readback_.rgba8.data(), rgba8, pixel_count * 4u);
    efb_readback_.depth_f32.resize(pixel_count);
    std::memcpy(efb_readback_.depth_f32.data(), depth_f32, pixel_count * sizeof(float));
    efb_readback_.depth_u32.clear();
    efb_readback_.depth_is_f32 = true;
}

void GxStateProcessor::publish_efb_readback_rgba_d24(uint32_t buf_w,
                                                     uint32_t buf_h,
                                                     uint32_t efb_w,
                                                     uint32_t efb_h,
                                                     const uint8_t* rgba8,
                                                     const uint32_t* depth_d24) {
    if (buf_w == 0u || buf_h == 0u || !rgba8 || !depth_d24) {
        return;
    }
    const size_t pixel_count = static_cast<size_t>(buf_w) * static_cast<size_t>(buf_h);
    std::lock_guard lock(efb_readback_mu_);
    efb_readback_.width = buf_w;
    efb_readback_.height = buf_h;
    efb_readback_.efb_width = std::max(1u, efb_w);
    efb_readback_.efb_height = std::max(1u, efb_h);
    efb_readback_.rgba8.resize(pixel_count * 4u);
    std::memcpy(efb_readback_.rgba8.data(), rgba8, pixel_count * 4u);
    efb_readback_.depth_u32.resize(pixel_count);
    std::memcpy(efb_readback_.depth_u32.data(), depth_d24, pixel_count * sizeof(uint32_t));
    efb_readback_.depth_f32.clear();
    efb_readback_.depth_is_f32 = false;
}

bool GxStateProcessor::peek_efb_argb(uint16_t x, uint16_t y, uint8_t alpha_read_mode, uint32_t& out_argb) {
    constexpr uint32_t kReadbackKeepaliveFrames = 30u;
    efb_readback_keepalive_.store(kReadbackKeepaliveFrames, std::memory_order_relaxed);
    std::lock_guard lock(efb_readback_mu_);
    if (efb_readback_.width == 0u || efb_readback_.height == 0u || efb_readback_.rgba8.empty()) {
        return false;
    }
    const uint32_t px = map_efb_readback_coord(x, efb_readback_.efb_width, efb_readback_.width);
    const uint32_t py = map_efb_readback_coord(y, efb_readback_.efb_height, efb_readback_.height);
    const size_t idx = (static_cast<size_t>(py) * efb_readback_.width + px) * 4u;
    const uint8_t r = efb_readback_.rgba8[idx + 0u];
    const uint8_t g = efb_readback_.rgba8[idx + 1u];
    const uint8_t b = efb_readback_.rgba8[idx + 2u];
    uint8_t a = efb_readback_.rgba8[idx + 3u];
    if (alpha_read_mode == 0u) { // GX_READ_00
        a = 0x00u;
    } else if (alpha_read_mode == 1u) { // GX_READ_FF
        a = 0xFFu;
    }
    out_argb = (static_cast<uint32_t>(a) << 24) |
               (static_cast<uint32_t>(r) << 16) |
               (static_cast<uint32_t>(g) << 8) |
               static_cast<uint32_t>(b);
    return true;
}

bool GxStateProcessor::peek_efb_z(uint16_t x, uint16_t y, uint32_t& out_z24) {
    constexpr uint32_t kReadbackKeepaliveFrames = 30u;
    efb_readback_keepalive_.store(kReadbackKeepaliveFrames, std::memory_order_relaxed);
    std::lock_guard lock(efb_readback_mu_);
    if (efb_readback_.width == 0u || efb_readback_.height == 0u) {
        return false;
    }
    const uint32_t px = map_efb_readback_coord(x, efb_readback_.efb_width, efb_readback_.width);
    const uint32_t py = map_efb_readback_coord(y, efb_readback_.efb_height, efb_readback_.height);
    const size_t idx = static_cast<size_t>(py) * efb_readback_.width + px;
    if (efb_readback_.depth_is_f32) {
        if (idx >= efb_readback_.depth_f32.size()) {
            return false;
        }
        float d = efb_readback_.depth_f32[idx];
        if (!std::isfinite(d)) {
            d = 1.0f;
        }
        d = std::clamp(d, 0.0f, 1.0f);
        const auto z24 = static_cast<uint32_t>(std::lround(d * 16777215.0f));
        out_z24 = std::min(z24, 0x00FFFFFFu);
        return true;
    }
    if (idx >= efb_readback_.depth_u32.size()) {
        return false;
    }
    out_z24 = efb_readback_.depth_u32[idx] & 0x00FFFFFFu;
    return true;
}

bool GxStateProcessor::consume_efb_readback_demand() {
    uint32_t cur = efb_readback_keepalive_.load(std::memory_order_relaxed);
    while (cur > 0u) {
        if (efb_readback_keepalive_.compare_exchange_weak(cur, cur - 1u, std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

void GxStateProcessor::clear_efb_readback() {
    efb_readback_keepalive_.store(0u, std::memory_order_relaxed);
    std::lock_guard lock(efb_readback_mu_);
    efb_readback_.width = 0u;
    efb_readback_.height = 0u;
    efb_readback_.rgba8.clear();
    efb_readback_.depth_f32.clear();
    efb_readback_.depth_u32.clear();
    efb_readback_.depth_is_f32 = false;
}

} // namespace fzgx
