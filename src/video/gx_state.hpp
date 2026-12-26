#pragma once

#include "assets/gma_model.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace fzgx {

enum class GxCompare : uint8_t {
    Never = 0,
    Less = 1,
    Equal = 2,
    LEqual = 3,
    Greater = 4,
    NEqual = 5,
    GEqual = 6,
    Always = 7,
};

enum class GxAlphaOp : uint8_t {
    And = 0,
    Or = 1,
    Xor = 2,
    Xnor = 3,
};

enum class GxFogType : uint8_t {
    None = 0,
    PerspLin = 2,
    PerspExp = 4,
    PerspExp2 = 5,
    PerspRevExp = 6,
    PerspRevExp2 = 7,
    OrthoLin = 10,
    OrthoExp = 12,
};

enum class GxTevColorArg : uint8_t {
    CPrev = 0,
    APrev = 1,
    C0 = 2,
    A0 = 3,
    C1 = 4,
    A1 = 5,
    C2 = 6,
    A2 = 7,
    TexC = 8,
    TexA = 9,
    RasC = 10,
    RasA = 11,
    One = 12,
    Half = 13,
    Konst = 14,
    Zero = 15,
};

enum class GxTevAlphaArg : uint8_t {
    APrev = 0,
    A0 = 1,
    A1 = 2,
    A2 = 3,
    TexA = 4,
    RasA = 5,
    Konst = 6,
    Zero = 7,
};

struct GxTevStage {
    // Formula: out = clamp(d + (op ? -1 : +1) * (a*(1-c) + b*c) + bias) * scale
    std::array<uint8_t, 4> color_in{
        static_cast<uint8_t>(GxTevColorArg::Zero),
        static_cast<uint8_t>(GxTevColorArg::Zero),
        static_cast<uint8_t>(GxTevColorArg::Zero),
        static_cast<uint8_t>(GxTevColorArg::RasC),
    };
    uint8_t color_op{0};      // 0 = Add, 1 = Sub
    uint8_t color_bias{0};    // 0 = Zero, 1 = +0.5, 2 = -0.5
    uint8_t color_scale{0};   // 0 = x1, 1 = x2, 2 = x4, 3 = x0.5
    bool color_clamp{true};
    uint8_t color_out_reg{0}; // 0 = PREV, 1 = C0, 2 = C1, 3 = C2

    std::array<uint8_t, 4> alpha_in{
        static_cast<uint8_t>(GxTevAlphaArg::Zero),
        static_cast<uint8_t>(GxTevAlphaArg::Zero),
        static_cast<uint8_t>(GxTevAlphaArg::Zero),
        static_cast<uint8_t>(GxTevAlphaArg::RasA),
    };
    uint8_t alpha_op{0};
    uint8_t alpha_bias{0};
    uint8_t alpha_scale{0};
    bool alpha_clamp{true};
    uint8_t alpha_out_reg{0};

    uint8_t tex_map{0xFF};   // 0..7 or 0xFF = none
    uint8_t tex_coord{0xFF}; // 0..7 or 0xFF = none
    uint8_t ras_chan{0};     // 0 = Color0A0, 1 = Color1A1, 0xFF = null
    uint8_t kcolor_sel{12};  // GX_TEV_KCSEL_K0 = 12..15, constants 0..7, RGB 16..31
    uint8_t kalpha_sel{20};  // GX_TEV_KASEL_K0_A = 20..23
    uint8_t ras_swap{0};
    uint8_t tex_swap{0};
    uint32_t ind_cmd{0};     // Raw 21-bit BP IND_CMD0..15 (0x10..0x1F)
};

struct GxTevConfig {
    uint32_t num_stages{1};
    uint32_t num_ind_stages{0};
    uint32_t ind_iref{0};
    uint32_t ind_ss0{0};
    uint32_t ind_ss1{0};
    std::array<std::array<float, 6>, 3> ind_mtx{};
    std::array<int8_t, 3> ind_scale_exp{0, 0, 0};
    std::array<uint8_t, 3> ind_scale_raw{17, 17, 17};
    std::array<GxTevStage, 16> stages{};
    std::array<std::array<float, 4>, 4> tev_regs{{
        {0.0f, 0.0f, 0.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    }};
    std::array<std::array<float, 4>, 4> konst_regs{{
        {1.0f, 1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    }};
    std::array<std::array<uint8_t, 4>, 4> swap_table{{
        {0, 1, 2, 3},
        {0, 1, 2, 3},
        {0, 1, 2, 3},
        {0, 1, 2, 3},
    }};

    GxCompare alpha_comp0{GxCompare::Always};
    GxCompare alpha_comp1{GxCompare::Always};
    GxAlphaOp alpha_op{GxAlphaOp::And};
    float alpha_ref0{0.0f};
    float alpha_ref1{0.0f};

    GxFogType fog_type{GxFogType::None};
    float fog_start_z{10.0f};
    float fog_end_z{200.0f};
    float fog_near_z{0.1f};
    float fog_far_z{1000.0f};
    std::array<float, 4> fog_color{0.05f, 0.08f, 0.16f, 1.0f};
    bool fog_params_from_bp{false};
    float fog_a{0.0f};
    uint32_t fog_b_mag{0};
    uint32_t fog_b_shf{0};
    float fog_c{0.0f};
    bool fog_range_enable{false};
    float fog_range_center{320.0f};
    std::array<uint16_t, 10> fog_range_table{256, 256, 256, 256, 256, 256, 256, 256, 256, 256};

    bool enable_lighting{true};
    bool enable_textures{true};
    bool enable_fog{false};
};

// CPU reference evaluator for GameCube GX fog + GXSetFogRangeAdj (cylindrical fog range table).
float evaluate_gx_fog_cpu(const GxTevConfig& cfg, float view_depth, float z_efb_01, float x_efb_px);

// Builds a standard 1-stage TEV config (modulate Ras * Tex0 if textured, or Ras if untextured).
GxTevConfig make_default_tev_config(bool textured, bool lit);

// Builds a multi-stage TEV config from a GMA submesh and its material layers.
GxTevConfig build_gma_submesh_tev(const GmaSubMesh& sm,
                                  const std::vector<GmaMaterialLayer>& layers);

// CPU reference evaluator for the 16-stage TEV combiner + alpha compare (used by unit tests).
bool evaluate_tev_cpu(const GxTevConfig& cfg,
                      const std::array<float, 4>& ras_color,
                      const std::array<std::array<float, 4>, 4>& tex_samples,
                      std::array<float, 4>& out_rgba);
bool evaluate_tev_cpu_8(const GxTevConfig& cfg,
                        const std::array<float, 4>& ras_color,
                        const std::array<std::array<float, 4>, 8>& tex_samples,
                        std::array<float, 4>& out_rgba);

// Converts a row-major GameCube GX 4x4 projection matrix (Z in [-1, 0]) to a column-major
// Vulkan projection matrix (Z in [0, 1], Y-flipped), applying Hor+ aspect widening when !is_ortho.
std::array<float, 16> gx_build_vulkan_projection(const float gx_proj_row_major[16],
                                                 bool is_ortho,
                                                 float target_aspect,
                                                 bool enable_hor_plus,
                                                 float original_aspect = 4.0f / 3.0f);

// Standard GameCube GX perspective matrix (row-major, matching C_MTXPerspective).
std::array<float, 16> gx_make_perspective_mtx(float fov_y_deg, float aspect, float znear, float zfar);
std::array<float, 16> gx_make_ortho_mtx(float top, float bottom, float left, float right, float znear, float zfar);

struct GxBlendState {
    bool blend_enable{false};
    bool subtract{false};
    bool logic_enable{false};
    uint8_t logic_op{0};
    uint8_t src_factor{4}; // GX_BL_SRCALPHA
    uint8_t dst_factor{5}; // GX_BL_INVSRCALPHA
    bool color_update{true};
    bool alpha_update{true};
    bool dst_alpha_enable{false};
    uint8_t dst_alpha{0};
};

GxBlendState gx_blend_state_from_mode(GxBlendMode mode);

struct GxTexSamplerState {
    GxWrapMode wrap_s{GxWrapMode::Repeat};
    GxWrapMode wrap_t{GxWrapMode::Repeat};
    bool mag_nearest{false};
    bool min_nearest{false};
    uint8_t mip_mode{0};  // 0 = none, 1 = nearest, 2 = linear
    uint8_t max_aniso{0}; // 0 = 1x, 1 = 2x, 2 = 4x
    float lod_bias{0.0f};
    float min_lod{0.0f};
    float max_lod{0.0f};
    bool has_mode0{false};

    bool operator==(const GxTexSamplerState&) const = default;
};

struct GxTexTlutBinding {
    uint16_t tmem_offset{0};
    uint8_t format{0}; // 0=IA8, 1=RGB565, 2=RGB5A3
    bool valid{false};

    bool operator==(const GxTexTlutBinding&) const = default;
};

constexpr uint64_t gx_live_tex_cache_key(int32_t id,
                                         uint32_t desired_mips,
                                         bool is_paletted,
                                         uint16_t tlut_tmem_offset,
                                         uint8_t tlut_format) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(id)) << 32) |
           (static_cast<uint64_t>(desired_mips & 0x3Fu) << 25) |
           (is_paletted
                ? (static_cast<uint64_t>(tlut_tmem_offset) |
                   (static_cast<uint64_t>(tlut_format) << 16) | (1ull << 24))
                : 0ull);
}

struct GxLight {
    std::array<float, 4> color{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 3> cos_att{1.0f, 0.0f, 0.0f};
    std::array<float, 3> dist_att{1.0f, 0.0f, 0.0f};
    std::array<float, 3> pos{0.0f, 0.0f, 0.0f};
    std::array<float, 3> dir{0.0f, 0.0f, 1.0f};
};

struct GxDrawCommand {
    uint32_t first_index{0};
    uint32_t index_count{0};
    std::array<float, 16> mvp{};       // column-major
    std::array<float, 16> modelview{}; // column-major
    std::array<float, 16> normal_mat{};
    std::array<float, 4> mat_color{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> mat_color1{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> ambient_color{0.42f, 0.44f, 0.50f, 1.0f};
    std::array<float, 4> ambient_color1{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 4> light_dir_intensity{0.45f, 0.78f, 0.42f, 1.0f};
    std::array<uint32_t, 4> chan_ctrl{1u, 1u, 1u, 1u}; // COLOR0, COLOR1, ALPHA0, ALPHA1
    std::array<GxLight, 8> lights{};
    uint64_t lights_gen{0};
    uint8_t num_chans{1};
    bool use_xf_lighting{false};
    bool vtx_has_color{true};
    GxTevConfig tev{};
    GxCullMode cull{GxCullMode::Back};
    GxBlendMode blend{GxBlendMode::Opaque};
    GxBlendState blend_state{};
    bool depth_test{true};
    bool depth_write{true};
    GxCompare depth_func{GxCompare::LEqual};
    std::array<int32_t, 8> tex_ids{-1, -1, -1, -1, -1, -1, -1, -1}; // >= 0x10000 => EFB copy slot
    std::array<GxTexSamplerState, 8> tex_samplers{};
    std::array<GxTexTlutBinding, 8> tex_tluts{};
    std::array<float, 6> viewport{0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
    std::array<uint32_t, 4> scissor{0u, 0u, 640u, 480u};
    bool has_viewport{false};
    bool has_scissor{false};
    bool has_vertex_color{true};
    bool env_map_uv1{false};
    bool is_ortho{false};
};

// CPU reference evaluator for the 8-light GX XF lighting channels (COLOR0A0 & COLOR1A1).
void evaluate_gx_lighting_cpu(const GxDrawCommand& draw,
                              const std::array<float, 3>& view_pos,
                              const std::array<float, 3>& view_normal,
                              const std::array<float, 4>& vtx_color,
                              std::array<float, 4>& out_ras0,
                              std::array<float, 4>& out_ras1);

struct GxEfbCopyCommand {
    uint32_t target_efb_id{0x10000u};
    uint32_t src_x{0};
    uint32_t src_y{0};
    uint32_t src_w{640};
    uint32_t src_h{480};
    uint32_t dst_w{320};
    uint32_t dst_h{240};
    uint32_t copy_fmt{6u}; // GX_TF_RGBA8
    bool clear_efb{false};
    bool src_in_efb_coords{false};
    bool use_gx_clear_color{false};
    std::array<float, 4> clear_rgba{0.03f, 0.04f, 0.08f, 1.0f};
};

struct GxCommandItem {
    enum class Type : uint8_t {
        Draw = 0,
        EfbCopy = 1,
    };
    Type type{Type::Draw};
    GxDrawCommand draw{};
    GxEfbCopyCommand efb_copy{};
};

struct GxFrameCommands {
    uint32_t frame_width{640};
    uint32_t frame_height{480};
    uint32_t efb_width{640};
    uint32_t efb_height{480};
    float aspect_ratio{4.0f / 3.0f};
    bool hor_plus{true};
    std::vector<GxVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<GxCommandItem> items;
    std::array<float, 4> initial_clear_rgba{0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t efb_copy_count{0};
    uint32_t max_tev_stages{1};
};

// Thread-safe GameCube GX State Machine & Live Command/FIFO Processor.
class GxStateProcessor {
public:
    static constexpr size_t kFifoRingBytes = 1024 * 1024;
    static constexpr uint32_t kEfbTexIdBase = 0x10000u;

    GxStateProcessor();

    void reset_state();
    void begin_frame(uint32_t width, uint32_t height, float target_aspect, bool enable_hor_plus = true);
    void end_frame();

    // Matrix & projection state
    void set_projection(const float row_major_4x4[16], bool is_ortho);
    void load_pos_mtx(uint32_t slot, const float row_major_3x4[12]);
    void set_current_mtx(uint32_t slot);

    // Vertex descriptor & raster/blend state
    void set_vtx_desc(uint32_t mask, bool use_vtxfmt1 = false);
    void set_cull_mode(GxCullMode cull);
    void set_blend_mode(GxBlendMode blend);
    void set_z_mode(bool depth_test, GxCompare func, bool depth_write);
    void set_material_color(float r, float g, float b, float a);
    void set_ambient_color(float r, float g, float b, float a);
    void set_light_dir(float x, float y, float z, float intensity);

    // TEV, Alpha Compare & Fog state
    void set_tev_num_stages(uint32_t num_stages);
    void set_tev_stage(uint32_t stage_idx, const GxTevStage& stage);
    void set_tev_reg(uint32_t reg_idx, float r, float g, float b, float a);
    void set_tev_konst(uint32_t reg_idx, float r, float g, float b, float a);
    void set_alpha_compare(GxCompare comp0, uint8_t ref0, GxAlphaOp op, GxCompare comp1, uint8_t ref1);
    void set_fog(GxFogType type, float start_z, float end_z, float near_z, float far_z,
                 float r, float g, float b, float a);
    void set_fog_range_adj(bool enable, uint16_t center, const std::array<uint16_t, 10>& table);
    void set_lighting_enabled(bool enabled);
    void set_textures_enabled(bool enabled);
    void bind_texture(uint32_t tex_map, int32_t tex_id);

    struct LiveTextureDesc {
        const void* data{nullptr};
        uint32_t width{0};
        uint32_t height{0};
        uint32_t gx_fmt{0};
        uint32_t mip_levels{1};
        uint64_t generation{0};
    };
    struct LiveTlutDesc {
        std::vector<uint8_t> bytes;
        uint32_t num_entries{0};
        uint64_t generation{0};
    };
    void register_texture(int32_t tex_id,
                          const void* data,
                          uint32_t width,
                          uint32_t height,
                          uint32_t gx_fmt,
                          bool force_invalidate = true,
                          uint32_t mip_levels = 1);
    void register_tlut_data(int32_t tlut_handle, const void* data, uint32_t num_entries);
    void invalidate_texture(int32_t tex_id);
    bool lookup_texture(int32_t tex_id, LiveTextureDesc& out) const;
    bool lookup_tlut(uint16_t tmem_offset, LiveTlutDesc& out) const;

    // Immediate primitive submission (GXBegin / GXPosition / GXEnd style)
    void begin_primitive(uint8_t gx_prim_opcode, bool has_vertex_color = true, bool env_map_uv1 = false);
    void push_vertex(const GxVertex& v);
    void end_primitive();

    // EFB logical dimensions & copy-to-texture
    void set_efb_size(uint32_t width, uint32_t height);
    void request_efb_copy(const GxEfbCopyCommand& cmd);

    // EFB CPU readback (GXPeekARGB / GXPeekZ)
    void publish_efb_readback_rgba_d32f(uint32_t buf_w,
                                        uint32_t buf_h,
                                        uint32_t efb_w,
                                        uint32_t efb_h,
                                        const uint8_t* rgba8,
                                        const float* depth_f32);
    void publish_efb_readback_rgba_d24(uint32_t buf_w,
                                       uint32_t buf_h,
                                       uint32_t efb_w,
                                       uint32_t efb_h,
                                       const uint8_t* rgba8,
                                       const uint32_t* depth_d24);
    bool peek_efb_argb(uint16_t x, uint16_t y, uint8_t alpha_read_mode, uint32_t& out_argb);
    bool peek_efb_z(uint16_t x, uint16_t y, uint32_t& out_z24);
    bool consume_efb_readback_demand();
    void clear_efb_readback();

    // Raw GX FIFO stream submission (from C bridge fzgx_gx_fifo_*)
    void write_fifo_u8(uint8_t v);
    void write_fifo_be16(uint16_t v);
    void write_fifo_be32(uint32_t v);
    void write_fifo_f32(float v);
    void flush_fifo_commands();

    bool submit_fifo_bytes(std::span<const uint8_t> bytes, std::string* error_out = nullptr);

    const GxFrameCommands& completed_frame() const { return completed_; }
    const GxFrameCommands& active_frame() const { return active_; }
    void set_interpolation_alpha(float alpha);
    float interpolation_alpha() const;
    GxFrameCommands build_interpolated_frame(float alpha) const;
    uint64_t frames_ended() const;
    size_t last_fifo_bytes() const;
    uint64_t fifo_error_count() const;
    std::string last_fifo_error() const;

    // Decoded hardware-state snapshot (for unit tests and renderer inspection).
    struct DecodedState {
        std::array<float, 16> proj_mtx{};
        bool is_ortho{false};
        std::array<float, 12> current_pos_mtx{};
        std::array<float, 9> current_nrm_mtx{};
        bool has_current_nrm_mtx{false};
        uint32_t current_mtx{0};
        uint32_t vtx_desc_mask{0};
        uint32_t cp_vcd_lo{0};
        uint32_t cp_vcd_hi{0};
        GxCullMode cull{GxCullMode::Back};
        GxBlendMode blend{GxBlendMode::Opaque};
        GxBlendState blend_state{};
        bool depth_test{true};
        bool depth_write{true};
        GxCompare depth_func{GxCompare::LEqual};
        bool z_comp_loc{true};
        uint8_t line_width{6};
        uint8_t point_size{6};
        std::array<float, 4> mat_color{};
        std::array<float, 4> mat_color1{};
        std::array<float, 4> ambient_color{};
        std::array<float, 4> ambient_color1{};
        std::array<uint32_t, 4> chan_ctrl{};
        std::array<GxLight, 8> lights{};
        uint8_t num_chans{1};
        bool use_xf_lighting{false};
        std::array<float, 4> copy_clear_rgba{0.0f, 0.0f, 0.0f, 1.0f};
        uint32_t copy_clear_z{0x00FFFFFFu};
        std::array<float, 6> viewport{0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
        std::array<uint32_t, 4> scissor{0u, 0u, 640u, 480u};
        std::array<int32_t, 8> bound_tex{-1, -1, -1, -1, -1, -1, -1, -1};
        std::array<GxTexSamplerState, 8> tex_samplers{};
        std::array<GxTexTlutBinding, 8> tex_tluts{};
        GxTevConfig tev{};
    };
    DecodedState decoded_state() const;

private:
    void compute_mvp_and_mv(std::array<float, 16>& out_mvp,
                            std::array<float, 16>& out_mv,
                            std::array<float, 16>& out_nrm,
                            bool identity_mv = false) const;
    void emit_draw(uint32_t first_index, uint32_t index_count, bool has_vtx_color, bool env_map_uv1,
                   bool identity_mv = false);
    void apply_bp_register(uint32_t reg_val);
    void apply_cp_register(uint8_t cp_reg, uint32_t val);
    void apply_xf_register(uint16_t addr, uint32_t val);
    void rebuild_vtx_desc_mask();
    void rebuild_proj_from_xf();
    std::array<float, 2> eval_tex_coord(uint32_t coord_idx,
                                        const float pos[3],
                                        const float nrm[3],
                                        const std::array<std::array<float, 2>, 8>& raw_uvs,
                                        const std::array<uint8_t, 8>& vtx_tex_mtx,
                                        uint8_t vtx_tex_mtx_mask) const;

    mutable std::mutex mu_;

    std::array<std::array<float, 12>, 10> pos_mtx_{};
    std::array<std::array<float, 9>, 10> nrm_mtx_{};
    std::array<bool, 10> has_nrm_mtx_{};
    std::array<float, 256> xf_mtx_mem_{};
    std::array<float, 256> xf_dual_mtx_mem_{};
    uint32_t current_mtx_{0};
    uint32_t mat_idx_a_{0};
    uint32_t mat_idx_b_{0};
    uint32_t num_tex_gens_{0};
    bool xf_dual_tex_enable_{false};
    std::array<uint32_t, 8> xf_tex_gen_{};
    std::array<uint32_t, 8> xf_dual_tex_{};
    std::array<float, 16> proj_mtx_{};
    std::array<float, 6> xf_proj_params_{1.0f, 0.0f, 1.0f, 0.0f, -1.0f, -2.0f};
    bool is_ortho_{false};

    // CP register state
    uint32_t cp_vcd_lo_{0};
    uint32_t cp_vcd_hi_{0};
    std::array<uint32_t, 8> cp_vat_a_{};
    std::array<uint32_t, 8> cp_vat_b_{};
    std::array<uint32_t, 8> cp_vat_c_{};
    std::array<uint32_t, 16> cp_array_base_{};
    std::array<uint32_t, 16> cp_array_stride_{};

    // Viewport, scissor & clear state decoded from XF/BP
    uint32_t efb_width_{640};
    uint32_t efb_height_{480};
    std::array<float, 6> xf_viewport_raw_{320.0f, -240.0f, 16777215.0f, 662.0f, 582.0f, 16777215.0f};
    std::array<float, 6> viewport_{0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f};
    std::array<uint32_t, 4> scissor_{0u, 0u, 640u, 480u};
    bool has_viewport_{false};
    bool has_scissor_{false};
    int32_t scissor_offset_x_{0};
    int32_t scissor_offset_y_{0};
    std::array<float, 4> copy_clear_rgba_{0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t copy_clear_z_{0x00FFFFFFu};

    uint32_t vtx_desc_mask_{(1u << 9) | (1u << 10) | (1u << 11) | (1u << 13)};
    bool use_vtxfmt1_{false};
    bool chan0_mat_src_vtx_{true};
    GxCullMode cull_{GxCullMode::Back};
    GxBlendMode blend_{GxBlendMode::Opaque};
    GxBlendState blend_state_{};
    bool depth_test_{true};
    bool depth_write_{true};
    GxCompare depth_func_{GxCompare::LEqual};
    bool z_comp_loc_{true};
    uint8_t line_width_{6};
    uint8_t point_size_{6};

    std::array<float, 4> mat_color_{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> mat_color1_{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> ambient_color_{0.42f, 0.44f, 0.50f, 1.0f};
    std::array<float, 4> ambient_color1_{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 4> light_dir_intensity_{0.45f, 0.78f, 0.42f, 1.0f};
    std::array<uint32_t, 4> chan_ctrl_{1u, 1u, 1u, 1u};
    std::array<GxLight, 8> lights_{};
    uint64_t lights_gen_{0};
    uint8_t num_chans_{1};
    bool use_xf_lighting_{false};
    GxTevConfig tev_{};
    std::array<int32_t, 8> bound_tex_{-1, -1, -1, -1, -1, -1, -1, -1};
    std::array<GxTexSamplerState, 8> tex_samplers_{};
    std::array<GxTexTlutBinding, 8> bound_tlut_{};
    int32_t pending_tlut_handle_{0};

    // Active primitive assembly
    bool in_primitive_{false};
    uint8_t active_prim_opcode_{0x90u};
    bool active_prim_has_vtx_color_{true};
    bool active_prim_env_map_{false};
    std::vector<GxVertex> prim_verts_;

    // Raw FIFO staging
    std::vector<uint8_t> fifo_staging_;
    size_t last_fifo_bytes_{0};
    uint64_t frames_ended_{0};
    uint64_t fifo_error_count_{0};
    std::string last_fifo_error_;

    GxFrameCommands active_{};
    GxFrameCommands completed_{};
    GxFrameCommands prev_completed_{};
    bool has_prev_completed_{false};
    float interp_alpha_{1.0f};
    std::unordered_map<int32_t, LiveTextureDesc> live_textures_;
    uint64_t live_texture_gen_{0};
    struct TlutSourceData {
        const void* data{nullptr};
        uint32_t num_entries{0};
    };
    std::unordered_map<int32_t, TlutSourceData> tlut_sources_;
    std::unordered_map<uint16_t, LiveTlutDesc> tlut_slots_;
    uint64_t live_tlut_gen_{0};

    // CPU-readable snapshot of the most recently completed GPU EFB color & depth buffers.
    struct EfbReadbackSnapshot {
        uint32_t width{0};
        uint32_t height{0};
        uint32_t efb_width{640};
        uint32_t efb_height{480};
        std::vector<uint8_t> rgba8;
        std::vector<float> depth_f32;
        std::vector<uint32_t> depth_u32;
        bool depth_is_f32{false};
    };
    mutable std::mutex efb_readback_mu_;
    EfbReadbackSnapshot efb_readback_{};
    std::atomic<uint32_t> efb_readback_keepalive_{0};
};

GxStateProcessor& global_gx_state();

} // namespace fzgx
