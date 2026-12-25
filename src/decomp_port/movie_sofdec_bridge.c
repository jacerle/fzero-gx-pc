/*
 * Native FFmpeg SofdecPlayer bridge for movie.rel / movie_module.rel (Phase 6).
 *
 * Replaces the GameCube CRI Sofdec MPEG-1/Y84C44 software decoder callbacks installed by
 * movie_module/_prolog.c with calls into fzgx_av_sofdec_* (src/video/sofdec_player.cpp),
 * which decodes .sfd video directly to Vulkan RGBA (+ CRT shader) and audio to SDL3 Audio,
 * while keeping movie.c's script engine, subtitles, BGM sync, fades, and skip logic intact.
 */

#include "fzgx_port/platform_api.h"

#include "game/movie_player_table.h"
#include "sofdec/mwsfd.h"

#include <string.h>

enum {
    FZGX_MWSFD_STAT_STOP = 0,
    FZGX_MWSFD_STAT_PREP = 1,
    FZGX_MWSFD_STAT_PLAYING = 2,
    FZGX_MWSFD_STAT_PLAYEND = 4,
    FZGX_MWSFD_STAT_ERROR = 5,
};

typedef struct FzgxMovieBridgeState {
    MwsPlayer player;
    BOOL initialized;
    BOOL started;
    BOOL finished;
    s32 out_vol;
    s32 out_pan[2];
    s32 audio_ch;
    s32 audio_sw;
    s32 video_ch;
    s32 sync_mode;
    s32 frm_sync;
    s32 compo_mode;
    s32 last_frame_num;
    s32 total_frames;
    u32 width;
    u32 height;
} FzgxMovieBridgeState;

static FzgxMovieBridgeState s_bridge;
static u8 s_dummy_frame_buf[16];

static void bridge_exec_vsync(void) {
}

static int bridge_exec_server(MwsPlayer *player) {
    (void)player;
    return 0;
}

static void bridge_stop(MwsPlayer *player) {
    (void)player;
    fzgx_av_sofdec_close();
    s_bridge.started = FALSE;
    s_bridge.finished = FALSE;
}

static void bridge_destroy(void *handle) {
    bridge_stop((MwsPlayer *)handle);
    s_bridge.player.used = 0;
}

static void bridge_start_fname(MwsPlayer *player, const char *filename) {
    (void)player;
    s_bridge.started = FALSE;
    s_bridge.finished = FALSE;
    s_bridge.last_frame_num = 0;
    s_bridge.total_frames = 300;
    s_bridge.width = 640u;
    s_bridge.height = 448u;

    if (filename != NULL && filename[0] != '\0') {
        if (fzgx_av_sofdec_open(filename)) {
            s_bridge.started = TRUE;
            fzgx_av_sofdec_get_info(&s_bridge.width, &s_bridge.height,
                                    &s_bridge.last_frame_num, &s_bridge.total_frames);
            if (s_bridge.total_frames <= 0) {
                s_bridge.total_frames = 300;
            }
            return;
        }
    }
    /* If FFmpeg is unavailable or file could not open, mark finished so movie.c advances cleanly. */
    s_bridge.finished = TRUE;
}

static int bridge_get_stat(MwsPlayer *player) {
    (void)player;
    if (!s_bridge.started) {
        return s_bridge.finished ? FZGX_MWSFD_STAT_PLAYEND : FZGX_MWSFD_STAT_STOP;
    }
    if (fzgx_av_sofdec_is_playing()) {
        return FZGX_MWSFD_STAT_PLAYING;
    }
    s_bridge.finished = TRUE;
    return FZGX_MWSFD_STAT_PLAYEND;
}

static void bridge_get_time(MwsPlayer *player, s32 *value, s32 *scale) {
    (void)player;
    if (value != NULL) {
        *value = s_bridge.last_frame_num;
    }
    if (scale != NULL) {
        *scale = 30;
    }
}

static void bridge_pause(MwsPlayer *player, int paused) {
    (void)player;
    fzgx_av_sofdec_pause(paused != 0);
}

static void bridge_set_out_vol(MwsPlayer *player, int volume) {
    (void)player;
    s_bridge.out_vol = volume;
}

static int bridge_get_out_vol(MwsPlayer *player) {
    (void)player;
    return s_bridge.out_vol;
}

static void bridge_set_out_pan(MwsPlayer *player, int channel, int pan) {
    (void)player;
    if (channel >= 0 && channel < 2) {
        s_bridge.out_pan[channel] = pan;
    }
}

static int bridge_get_out_pan(MwsPlayer *player, int channel) {
    (void)player;
    if (channel >= 0 && channel < 2) {
        return s_bridge.out_pan[channel];
    }
    return 0;
}

static void bridge_start_sj(MwsPlayer *player, SJ *sj) {
    (void)player;
    (void)sj;
}

static void bridge_start_mem(MwsPlayer *player, void *data, int size) {
    (void)player;
    (void)data;
    (void)size;
}

static const MwsPlyInterface s_bridge_iface = {
    { NULL, NULL, NULL },
    bridge_exec_vsync,
    bridge_exec_server,
    bridge_destroy,
    bridge_start_fname,
    bridge_stop,
    bridge_get_stat,
    bridge_get_time,
    bridge_pause,
    bridge_set_out_vol,
    bridge_get_out_vol,
    bridge_set_out_pan,
    bridge_get_out_pan,
    bridge_start_sj,
    bridge_start_mem,
};

static void bridge_init_sfd_fx(MwsInitParam *param) {
    (void)param;
    memset(&s_bridge, 0, sizeof(s_bridge));
    s_bridge.initialized = TRUE;
    s_bridge.width = 640u;
    s_bridge.height = 448u;
    s_bridge.total_frames = 300;
    s_bridge.player.interface = &s_bridge_iface;
}

static void bridge_finish_sfd_fx(void) {
    fzgx_av_sofdec_close();
    s_bridge.initialized = FALSE;
    s_bridge.started = FALSE;
    s_bridge.finished = FALSE;
}

static int bridge_calc_work_cprm_sfd(MwsCreateParams *params) {
    (void)params;
    return (int)sizeof(MwsPlayer);
}

static MwsPlayer *bridge_create_sofdec(MwsCreateParams *params) {
    (void)params;
    memset(&s_bridge.player, 0, sizeof(s_bridge.player));
    s_bridge.player.interface = &s_bridge_iface;
    s_bridge.player.used = 1;
    return &s_bridge.player;
}

static void bridge_get_cur_frm(void *player_ptr, void *frame_ptr) {
    MwsFrame *frame = (MwsFrame *)frame_ptr;
    (void)player_ptr;
    if (frame == NULL) {
        return;
    }
    memset(frame, 0, sizeof(*frame));
    frame->frame_rate = 29970;
    frame->display_time_scale = 29970;

    if (s_bridge.started) {
        u32 w = s_bridge.width;
        u32 h = s_bridge.height;
        int32_t cur = s_bridge.last_frame_num;
        int32_t total = s_bridge.total_frames;
        if (fzgx_av_sofdec_get_info(&w, &h, &cur, &total)) {
            s_bridge.width = w;
            s_bridge.height = h;
            s_bridge.last_frame_num = cur;
            if (total > 0) {
                s_bridge.total_frames = total;
            }
        }
        frame->width = (int)s_bridge.width;
        frame->height = (int)s_bridge.height;
        frame->buffer = s_dummy_frame_buf;
        if (!fzgx_av_sofdec_is_playing()) {
            /* Signal end-of-movie frame so movie.c triggers MOVIE_FADE_OUT -> sAdvance = 1. */
            frame->movie_frame_number = s_bridge.total_frames;
            frame->total_frame_number = s_bridge.total_frames;
        } else {
            frame->movie_frame_number = s_bridge.last_frame_num;
            frame->total_frame_number = s_bridge.last_frame_num;
        }
    } else if (s_bridge.finished) {
        frame->width = (int)s_bridge.width;
        frame->height = (int)s_bridge.height;
        frame->buffer = s_dummy_frame_buf;
        frame->movie_frame_number = s_bridge.total_frames;
        frame->total_frame_number = s_bridge.total_frames;
    }
}

static void bridge_rel_cur_frm(MwsPlayer *player) { (void)player; }
static void bridge_wait_vsync(void) {}
static void bridge_set_audio_ch(MwsPlayer *p, int ch) { (void)p; s_bridge.audio_ch = ch; }
static void bridge_set_audio_sw(MwsPlayer *p, int sw) { (void)p; s_bridge.audio_sw = sw; }
static int bridge_get_max_frame_count(MwsPlayer *p) { (void)p; return s_bridge.total_frames; }
static int bridge_is_next_frm_ready(MwsPlayer *p) { (void)p; return s_bridge.started ? 1 : 0; }
static int bridge_get_sync_mode(MwsPlayer *p) { (void)p; return s_bridge.sync_mode; }
static int bridge_get_frm_sync(MwsPlayer *p) { (void)p; return s_bridge.frm_sync; }
static int bridge_is_paused(MwsPlayer *p) { (void)p; return fzgx_av_sofdec_is_paused() ? 1 : 0; }
static void bridge_get_ply_inf(MwsPlayer *p, MwsPlyInf *info) {
    (void)p;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
}
static int bridge_zero_p(MwsPlayer *p) { (void)p; return 0; }
static int bridge_idle(void) { return 1; }
static void bridge_get_hdr_inf(const void *buf, int size, MwsHeaderInf *hdr) {
    (void)buf; (void)size;
    if (hdr != NULL) {
        memset(hdr, 0, sizeof(*hdr));
    }
}
static int bridge_one_p(MwsPlayer *p) { (void)p; return 1; }
static void bridge_set_sync_mode(MwsPlayer *p, int m) { (void)p; s_bridge.sync_mode = m; }
static void bridge_set_frm_sync(MwsPlayer *p, int s) { (void)p; s_bridge.frm_sync = s; }
static void bridge_noop_pi(MwsPlayer *p, int v) { (void)p; (void)v; }
static void bridge_set_video_ch(MwsPlayer *p, int ch) { (void)p; s_bridge.video_ch = ch; }
static void bridge_start_fname_lp(MwsPlayer *p, const char *fn) { bridge_start_fname(p, fn); }
static void bridge_noop_p(MwsPlayer *p) { (void)p; }
static void bridge_noop_pi2(MwsPlayer *p, int a, int b) { (void)p; (void)a; (void)b; }
static void bridge_noop_ps(MwsPlayer *p, const char *s) { (void)p; (void)s; }
static const char *bridge_empty_str_pi(MwsPlayer *p, int i) { (void)p; (void)i; return ""; }
static void bridge_cnv_y84c44(MwsPlayer *p, MwsFrame *f, void *y, void *uv) {
    /* Video is rendered directly by VulkanRenderer from SofdecPlayer's RGBA frame. */
    (void)p; (void)f; (void)y; (void)uv;
}
static void bridge_cnv_generic(MwsPlayer *p, MwsFrame *f, void *dst) {
    (void)p; (void)f; (void)dst;
}
static void bridge_get_out_buf_size(MwsPlayer *p, s32 *w, s32 *h) {
    (void)p;
    if (w) *w = (s32)s_bridge.width;
    if (h) *h = (s32)s_bridge.height;
}
static void bridge_set_compo_mode(MwsPlayer *p, int m) { (void)p; s_bridge.compo_mode = m; }
static int bridge_get_compo_mode(MwsPlayer *p) { (void)p; return s_bridge.compo_mode; }
static void bridge_set_lum(MwsPlayer *p, int a, int b, int c) { (void)p; (void)a; (void)b; (void)c; }
static void bridge_get_lum(MwsPlayer *p, int *a, int *b, int *c) {
    (void)p;
    if (a) *a = 0;
    if (b) *b = 0;
    if (c) *c = 0;
}
static void bridge_set_zclip(MwsPlayer *p, float n, float f) { (void)p; (void)n; (void)f; }
static void bridge_get_zclip(MwsPlayer *p, float *n, float *f) {
    (void)p;
    if (n) *n = 0.0f;
    if (f) *f = 1.0f;
}
static void *bridge_null_p(MwsPlayer *p) { (void)p; return NULL; }
static void bridge_set_malloc_fn(MwsMallocFn m, MwsFreeFn f, void *obj) {
    (void)m; (void)f; (void)obj;
}

void fzgx_movie_module_install_sofdec_bridge(void) {
    movie_mwPlyInitSfdFx_func = bridge_init_sfd_fx;
    movie_mwPlyFinishSfdFx_func = bridge_finish_sfd_fx;
    movie_mwPlyCreateSofdec_func = bridge_create_sofdec;
    movie_mwPlyCalcWorkCprmSfd_func = bridge_calc_work_cprm_sfd;
    movie_mwPlyGetCurFrm_func = bridge_get_cur_frm;
    movie_mwPlyRelCurFrm_func = bridge_rel_cur_frm;
    movie_MWSFD_WaitVsync_func = bridge_wait_vsync;
    movie_mwPlySetAudioCh_func = bridge_set_audio_ch;
    movie_mwPlySetAudioSw_func = bridge_set_audio_sw;
    movie_mwPlyGetMaxFrameCount_func = bridge_get_max_frame_count;
    movie_mwPlyIsNextFrmReady_func = bridge_is_next_frm_ready;
    movie_mwPlyGetSyncMode_func = bridge_get_sync_mode;
    movie_mwPlyGetFrmSync_func = bridge_get_frm_sync;
    movie_mwPlyIsPaused_func = bridge_is_paused;
    movie_mwPlyGetPlyInf_func = bridge_get_ply_inf;
    movie_mwPlyGetNumDropFrm_func = bridge_zero_p;
    movie_mwPlyGetNumSkipDec_func = bridge_zero_p;
    movie_mwPlyGetNumSkipDisp_func = bridge_zero_p;
    movie_mwPlyGetNumSkipEmptyB_func = bridge_zero_p;
    movie_mwPlyGetNumTotalDec_func = bridge_zero_p;
    movie_mwPlyGetNumDecPool_func = bridge_zero_p;
    movie_MWSFSVR_IsMwsfdSvrIdle_func = bridge_idle;
    movie_mwPlyGetHdrInf_func = bridge_get_hdr_inf;
    movie_mwPlyGetNumAudioCh_func = bridge_one_p;
    movie_mwPlyGetNumVideoCh_func = bridge_one_p;
    movie_mwPlySetSyncMode_func = bridge_set_sync_mode;
    movie_mwPlySetFrmSync_func = bridge_set_frm_sync;
    movie_mwPlySetBpicSkip_func = bridge_noop_pi;
    movie_mwPlySetEmptyBpicSkip_func = bridge_noop_pi;
    movie_mwPlySetLimitTime_func = bridge_noop_pi;
    movie_mwPlySetVideoCh_func = bridge_set_video_ch;
    movie_mwPlyStartFnameLp_func = bridge_start_fname_lp;
    movie_mwPlyReleaseLp_func = bridge_noop_p;
    movie_mwPlyStartAfsLp_func = bridge_noop_pi2;
    movie_mwPlyEntryFname_func = bridge_noop_ps;
    movie_mwPlyStartSeamless_func = bridge_noop_p;
    movie_mwPlyReleaseSeamless_func = bridge_noop_p;
    movie_mwPlySetLpFlg_func = bridge_noop_pi;
    movie_mwPlyEntryAfs_func = bridge_noop_pi2;
    movie_mwPlyGetNumSlFiles_func = bridge_zero_p;
    movie_mwPlyGetSlFname_func = bridge_empty_str_pi;
    movie_mwPlyStartAfs_func = bridge_noop_pi2;
    movie_mwPlyFxCnvFrmARGB8888_func = bridge_cnv_generic;
    movie_mwPlyFxCnvFrmYUV422_func = bridge_cnv_generic;
    movie_mwPlyFxCnvFrmY84C44_func = bridge_cnv_y84c44;
    movie_mwPlyFxSetOutBufSize_func = bridge_noop_pi2;
    movie_mwPlyFxGetOutBufSize_func = bridge_get_out_buf_size;
    movie_mwPlyFxSetCompoMode_func = bridge_set_compo_mode;
    movie_mwPlyFxGetCompoMode_func = bridge_get_compo_mode;
    movie_MWSFSFX_SetLuminance_func = bridge_set_lum;
    movie_MWSFSFX_GetLuminance_func = bridge_get_lum;
    movie_mwPlyFxCnvFrmZ16_func = bridge_cnv_generic;
    movie_mwPlyFxCnvFrmZ32_func = bridge_cnv_generic;
    movie_MWSFSFX_SetZclip_func = bridge_set_zclip;
    movie_MWSFSFX_GetZclip_func = bridge_get_zclip;
    movie_mwPlyCalcYccPlaneFromBuf_func = (void *)bridge_noop_p;
    movie_mwPlyGetAdxtHn_func = bridge_null_p;
    movie_mwPlyGetInputSj_func = (void *)bridge_null_p;
    movie_mwPlyGetSfdHn_func = (void *)bridge_null_p;
    movie_mwPlySetMallocFn_func = bridge_set_malloc_fn;
}
