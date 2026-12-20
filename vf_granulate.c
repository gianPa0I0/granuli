// Copyright (c) 2026 Gian Paolo Gigante
// License: LGPL-2.1-or-later

#include "avfilter.h"
#include "libavutil/error.h"
#include "libavutil/attributes.h"
#include "libavutil/frame.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "libavutil/lfg.h"
#include "libavutil/pixdesc.h"
#include "libavutil/pixfmt.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/random_seed.h"
#include "formats.h"
#include "video.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define N_RGB_PLANES 3
#define RGB_0_OFFSET 0
#define RGB_1_OFFSET 1
#define RGB_2_OFFSET 2

#define LCG_A 1664525u
#define LCG_C 1013904223u

static const uint32_t jitter_amount[] = {0, (1u << 15) - 1, (1u << 14) - 1, (1u << 13) - 1, (1u << 12) - 1,
                                        (1u << 11) - 1, (1u << 10) - 1, (1u << 9) - 1, (1u << 8) - 1,
                                        (1u << 7) - 1, (1u << 6) - 1, (1u << 5) - 1, (1u << 4) - 1};

typedef enum FilterMode {
    MODE_PIXELS,
    MODE_INTERLACED_H,
    MODE_INTERLACED_V,
    MODE_DITHER
} filter_mode;

typedef enum GhostingMode {
    NO_GHOSTING,
    LUMA_GHOSTING,
    CHROMA_GHOSTING
} ghosting_mode;

typedef void (*copy_grain)(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int w, int h, filter_mode mode, ghosting_mode ghosting, int zoom,
                            uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

typedef struct GrainPos {
    int pos_x, pos_y;
    int g_pos_x, g_pos_y;
    unsigned int time_offset, time_set, time_count, time_acc;
    int zoom_offset_w, zoom_offset_h;
    uint32_t rand;
} GrainPos;

typedef struct GranulateContext {
    const AVClass *class;

    uint8_t log2_chroma_h, log2_chroma_w;
    copy_grain copy_grain_fn;
    AVFrame **fbuffer;
    unsigned int n_grains, max_grains;
    unsigned int buffer_size, buffer_index, buffer_full;
    unsigned int feedback;
    unsigned int grain_rate;
    unsigned int duration;
    unsigned int jitter;
    filter_mode mode;
    ghosting_mode ghosting;
    unsigned int pos_lock;
    int grain_w, grain_h;
    int eff_grain_w, eff_grain_h;
    int set_grain_w, set_grain_h;
    unsigned int zoom, zoom_set, zoom_time;
    int zoom_range_w, zoom_range_h;
    unsigned int static_time;
    AVLFG *lfg;
    int64_t seed;
    GrainPos *grain_pos;
    uint64_t frame_count;
} GranulateContext;

#define OFFSET(x) offsetof(GranulateContext, x)
#define FLAGS AV_OPT_FLAG_FILTERING_PARAM|AV_OPT_FLAG_VIDEO_PARAM
#define R AV_OPT_FLAG_RUNTIME_PARAM

static const AVOption granulate_options[] = {
    {"n_grains", "number of grains per frame", OFFSET(n_grains), AV_OPT_TYPE_UINT, {.i64=1}, 0, 1 << 24, FLAGS | R},
    {"buffer", "set the size of the buffer", OFFSET(buffer_size), AV_OPT_TYPE_UINT, {.i64=8}, 1, 1 << 12, FLAGS},
    {"feedback", "feedback granulation effect in the buffer", OFFSET(feedback), AV_OPT_TYPE_UINT, {.i64=0}, 0, 1, FLAGS | R},
    {"duration", "set the duration in frames of grains", OFFSET(duration), AV_OPT_TYPE_UINT, {.i64=1}, 1, UINT_MAX, FLAGS | R},
    {"grain_rate", "set number of frames for which a grain keeps the same position in the buffer", OFFSET(grain_rate), AV_OPT_TYPE_UINT, {.i64=1}, 1, 1 << 12, FLAGS | R},
    {"jitter", "set the amount of jitter applied to grain duration", OFFSET(jitter), AV_OPT_TYPE_UINT, {.i64=0}, 0, 12, FLAGS | R},
    {"mode", "set granulation mode", OFFSET(mode), AV_OPT_TYPE_INT, {.i64=MODE_PIXELS}, MODE_PIXELS, MODE_DITHER, FLAGS | R},
    {"ghosting", "select type of ghosting", OFFSET(ghosting), AV_OPT_TYPE_INT, {.i64=NO_GHOSTING}, NO_GHOSTING, CHROMA_GHOSTING, FLAGS | R},
    {"pos_lock", "lock position of grains to the origin position in the buffered frame", OFFSET(pos_lock), AV_OPT_TYPE_UINT, {.i64=0}, 0, 1, FLAGS | R},
    {"grain_w", "set the width of each grain in px", OFFSET(grain_w), AV_OPT_TYPE_UINT, {.i64=0}, 0, 1 << 14, FLAGS | R},
    {"grain_h", "set the height of each grain in px", OFFSET(grain_h), AV_OPT_TYPE_UINT, {.i64=0}, 0, 1 << 14, FLAGS | R},
    {"zoom", "set zoom amount", OFFSET(zoom), AV_OPT_TYPE_UINT, {.i64=0}, 0, 12, FLAGS | R},
    {"zoom_time", "set number of frames before zoom offset is reset", OFFSET(zoom_time), AV_OPT_TYPE_UINT, {.i64=0}, 0, UINT_MAX, FLAGS | R},
    {"static_time","set number of frames before grain positions are reset", OFFSET(static_time), AV_OPT_TYPE_UINT, {.i64=0}, 0, UINT_MAX, FLAGS | R},
    {"seed", "set seed for AVlfg", OFFSET(seed), AV_OPT_TYPE_INT64, {.i64=-1}, -1, UINT32_MAX, FLAGS},
    { NULL }
};

AVFILTER_DEFINE_CLASS(granulate);

static av_cold int init(AVFilterContext *ctx)
{
    GranulateContext *granulate_ctx = ctx->priv;

    granulate_ctx->lfg = av_calloc(1, sizeof(AVLFG));
    if (!granulate_ctx->lfg)
        return AVERROR(ENOMEM);

    if (granulate_ctx->seed < 0)
        granulate_ctx->seed = av_get_random_seed();
    av_lfg_init(granulate_ctx->lfg, granulate_ctx->seed);

    if (granulate_ctx->n_grains) {
        granulate_ctx->grain_pos = av_calloc(granulate_ctx->n_grains, sizeof(GrainPos));

        if (!granulate_ctx->grain_pos)
            return AVERROR(ENOMEM);

        granulate_ctx->fbuffer = av_calloc(granulate_ctx->buffer_size, sizeof(AVFrame *));

        if (!granulate_ctx->fbuffer)
            return AVERROR(ENOMEM);

        for (unsigned i = 0; i < granulate_ctx->buffer_size; i++) {
            granulate_ctx->fbuffer[i] = av_frame_alloc();

            if (!granulate_ctx->fbuffer[i])
                return AVERROR(ENOMEM);
        }
    }
    granulate_ctx->buffer_index = 0;
    granulate_ctx->frame_count = 0;
    granulate_ctx->zoom_set = 0;
    granulate_ctx->eff_grain_w = 0;
    granulate_ctx->eff_grain_h = 0;
    granulate_ctx->set_grain_w = 0;
    granulate_ctx->set_grain_h = 0;
    granulate_ctx->buffer_full = 0;
    granulate_ctx->max_grains = granulate_ctx->n_grains;

    return 0;
}

static int query_formats(const AVFilterContext *ctx, AVFilterFormatsConfig **cfg_in, AVFilterFormatsConfig **cfg_out)
{
    GranulateContext *granulate_ctx = ctx->priv;
    static const enum AVPixelFormat pix_fmts[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV444P,
                                                AV_PIX_FMT_YUV420P10, AV_PIX_FMT_YUV422P10, AV_PIX_FMT_YUV444P10,
                                                AV_PIX_FMT_GRAY8, AV_PIX_FMT_GRAY10, AV_PIX_FMT_RGB24, AV_PIX_FMT_BGR24,
                                                AV_PIX_FMT_NONE};

    if (!granulate_ctx->max_grains)
        return 0;

    return ff_set_pixel_formats_from_list2(ctx, cfg_in, cfg_out, pix_fmts);
}

static int granulate_process_command(AVFilterContext *ctx, const char *cmd, const char *arg, char *res, int res_len, int flags)
{
    return ff_filter_process_command(ctx, cmd, arg, res, res_len, flags);
}

static void copy_grain_YUV8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

static void copy_grain_YUV16(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

static void copy_grain_GRAY8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

static void copy_grain_GRAY16(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

static void copy_grain_RGB8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand);

static int config_props(AVFilterLink *inlink)
{
    AVFilterContext *ctx = inlink->dst;
    GranulateContext *granulate_ctx = ctx->priv;
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(inlink->format);

    if (!granulate_ctx->max_grains)
        goto end_config;

    granulate_ctx->log2_chroma_h = desc->log2_chroma_h;
    granulate_ctx->log2_chroma_w = desc->log2_chroma_w;

    switch (inlink->format) {
        case AV_PIX_FMT_YUV420P:
        case AV_PIX_FMT_YUV422P:
        case AV_PIX_FMT_YUV444P:
            granulate_ctx->copy_grain_fn = copy_grain_YUV8; break;
        case AV_PIX_FMT_YUV420P10:
        case AV_PIX_FMT_YUV422P10:
        case AV_PIX_FMT_YUV444P10:
            granulate_ctx->copy_grain_fn = copy_grain_YUV16; break;
        case AV_PIX_FMT_GRAY8:
            granulate_ctx->copy_grain_fn = copy_grain_GRAY8; break;
        case AV_PIX_FMT_GRAY10:
            granulate_ctx->copy_grain_fn = copy_grain_GRAY16; break;
        case AV_PIX_FMT_RGB24:
            granulate_ctx->copy_grain_fn = copy_grain_RGB8; break;
        case AV_PIX_FMT_BGR24:
            granulate_ctx->copy_grain_fn = copy_grain_RGB8; break;
        default:
            return AVERROR(EINVAL);
    }

    for (unsigned i = 0; i < granulate_ctx->buffer_size; i++) {
        AVFrame *f = granulate_ctx->fbuffer[i];

        av_frame_unref(f);
        f->format = inlink->format;
        f->width  = inlink->w;
        f->height = inlink->h;

        int ret = av_frame_get_buffer(f, 0);
        if (ret < 0)
            return ret;
    }
end_config:
    return 0;
}

static av_always_inline void copy_px_data(AVFrame *dst, const AVFrame *src, int d_row_offset, int s_row_offset,
                                            int d_col_offset, int s_col_offset, const int step, unsigned char plane)
{
    uint8_t *d = dst->data[plane] + (ptrdiff_t)d_row_offset * dst->linesize[plane] + d_col_offset * step;
    const uint8_t *s = src->data[plane] + (ptrdiff_t)s_row_offset * src->linesize[plane] + s_col_offset * step;
    if (step == 2) {
        AV_COPY16U(d, s);
    } else {
        *d = *s;
    }
}

static av_always_inline void copy_grain_YUV(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, const int step, uint32_t rand)
{
    int grain_w_chroma = AV_CEIL_RSHIFT(grain_w, log2_chroma_w);
    int grain_h_chroma = AV_CEIL_RSHIFT(grain_h, log2_chroma_h);
    int sx_chroma = sx >> log2_chroma_w;
    int sy_chroma = sy >> log2_chroma_h;
    int dx_chroma = dx >> log2_chroma_w;
    int dy_chroma = dy >> log2_chroma_h;

    int row_step = 1;
    int col_step = 1;

    if (mode == MODE_INTERLACED_H)
        row_step++;

    if (mode == MODE_INTERLACED_V)
        col_step++;

    int d_row_offset, d_col_offset;
    int s_row_offset, s_col_offset;

    if (ghosting != CHROMA_GHOSTING) {
        for (int row = 0; row < grain_h; row += row_step) {
            d_row_offset = dy + row;
            s_row_offset = sy + (row >> zoom);
            for (int col = 0; col < grain_w; col += col_step) {
                d_col_offset = dx + col;
                s_col_offset = sx + (col >> zoom);
                if (mode != MODE_DITHER) {
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 0);
                }
                else {
                    rand = rand * LCG_A + LCG_C;
                    if (rand >> 31)
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 0);
                }
            }
        }
    }
    if (ghosting != LUMA_GHOSTING) {
        for (int row = 0; row < grain_h_chroma; row += row_step) {
            d_row_offset = dy_chroma + row;
            s_row_offset = sy_chroma + (row >> zoom);
            for (int col = 0; col < grain_w_chroma; col += col_step) {
                d_col_offset = dx_chroma + col;
                s_col_offset = sx_chroma + (col >> zoom);
                if (mode != MODE_DITHER) {
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 1);
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 2);
                }
                else {
                    rand = rand * LCG_A + LCG_C;
                    if (rand >> 31) {
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 1);
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 2);
                    }
                }
            }
        }
    }
}

static av_always_inline void copy_grain_GRAY(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, const int step, uint32_t rand)
{
    int row_step = 1;
    int col_step = 1;

    if (mode == MODE_INTERLACED_H)
        row_step++;

    if (mode == MODE_INTERLACED_V)
        col_step++;

    int d_row_offset, d_col_offset;
    int s_row_offset, s_col_offset;

    for (int row = 0; row < grain_h; row += row_step) {
        d_row_offset = dy + row;
        s_row_offset = sy + (row >> zoom);
        for (int col = 0; col < grain_w; col += col_step) {
            d_col_offset = dx + col;
            s_col_offset = sx + (col >> zoom);
            if (mode != MODE_DITHER) {
                copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 0);
            }
            else {
                rand = rand * LCG_A + LCG_C;
                if (rand >> 31)
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset, step, 0);
            }
        }
    }
}

static av_always_inline void copy_grain_RGB(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, const int step, uint32_t rand)
{
    int row_step = 1;
    int col_step = 1;

    if (mode == MODE_INTERLACED_H)
        row_step++;

    if (mode == MODE_INTERLACED_V)
        col_step++;

    int d_row_offset, s_row_offset;
    int d1_col_offset, d2_col_offset, d3_col_offset;
    int s1_col_offset, s2_col_offset, s3_col_offset;

    for (int row = 0; row < grain_h; row += row_step) {
        d_row_offset = dy + row;
        s_row_offset = sy + (row >> zoom);
        for (int col = 0; col < grain_w; col += col_step) {
            int zoom_col = col >> zoom;
            d1_col_offset = (dx + col) * N_RGB_PLANES + RGB_0_OFFSET;
            s1_col_offset = (sx + zoom_col) * N_RGB_PLANES + RGB_0_OFFSET;
            d2_col_offset = (dx + col) * N_RGB_PLANES + RGB_1_OFFSET;
            s2_col_offset = (sx + zoom_col) * N_RGB_PLANES + RGB_1_OFFSET;
            d3_col_offset = (dx + col) * N_RGB_PLANES + RGB_2_OFFSET;
            s3_col_offset = (sx + zoom_col) * N_RGB_PLANES + RGB_2_OFFSET;
            if (mode != MODE_DITHER) {
                if (!ghosting) {
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset, step, 0);
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset, step, 0);
                    copy_px_data(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset, step, 0);
                }
                else {
                    rand = rand * LCG_A + LCG_C;
                    if (rand >> 30 & 1)
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset, step, 0);
                    if (rand >> 29 & 1)
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset, step, 0);
                    if (rand >> 28 & 1)
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset, step, 0);
                }
            }
            else {
                rand = rand * LCG_A + LCG_C;
                if (rand >> 31) {
                    if (!ghosting) {
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset, step, 0);
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset, step, 0);
                        copy_px_data(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset, step, 0);
                    }
                    else {
                        if (rand >> 30 & 1)
                            copy_px_data(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset, step, 0);
                        if (rand >> 29 & 1)
                            copy_px_data(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset, step, 0);
                        if (rand >> 28 & 1)
                            copy_px_data(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset, step, 0);
                    }
                }
            }
        }
    }
}

static void copy_grain_YUV8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand)
{
    copy_grain_YUV(dst, src, sx, sy, dx, dy, grain_w, grain_h, mode, ghosting, zoom, log2_chroma_h, log2_chroma_w, 1, rand);
}

static void copy_grain_YUV16(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand)
{
    copy_grain_YUV(dst, src, sx, sy, dx, dy, grain_w, grain_h, mode, ghosting, zoom, log2_chroma_h, log2_chroma_w, 2, rand);
}

static void copy_grain_GRAY8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand)
{
    copy_grain_GRAY(dst, src, sx, sy, dx, dy, grain_w, grain_h, mode, ghosting, zoom, log2_chroma_h, log2_chroma_w, 1, rand);
}

static void copy_grain_GRAY16(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand)
{
    copy_grain_GRAY(dst, src, sx, sy, dx, dy, grain_w, grain_h, mode, ghosting, zoom, log2_chroma_h, log2_chroma_w, 2, rand);
}

static void copy_grain_RGB8(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, uint32_t rand)
{
    copy_grain_RGB(dst, src, sx, sy, dx, dy, grain_w, grain_h, mode, ghosting, zoom, log2_chroma_h, log2_chroma_w, 1, rand);
}

static void granulate(const GranulateContext *ctx, AVFrame *dst, AVFrame **src, int width, int height)
{
    AVFrame *src_f = NULL;

    int grain_w = ctx->eff_grain_w;
    int grain_h = ctx->eff_grain_h;
    unsigned n_grains = ctx->n_grains;
    GrainPos *grain_pos = ctx->grain_pos;
    unsigned g_src = 0;

    for (unsigned grain_count = 0; grain_count < n_grains; grain_count++) {
        g_src = (ctx->buffer_index + ctx->buffer_size - ctx->grain_pos[grain_count].time_offset) % ctx->buffer_size;
        src_f = src[g_src];

        ctx->copy_grain_fn(dst, src_f,
                        grain_pos[grain_count].g_pos_x + grain_pos[grain_count].zoom_offset_w,
                        grain_pos[grain_count].g_pos_y + grain_pos[grain_count].zoom_offset_h,
                        grain_pos[grain_count].pos_x, grain_pos[grain_count].pos_y,
                        grain_w, grain_h, ctx->mode, ctx->ghosting, ctx->zoom,
                        ctx->log2_chroma_h, ctx->log2_chroma_w, ctx->grain_pos[grain_count].rand);
    }
}

static void grain_step(GranulateContext *ctx, unsigned grain_count)
{
    if (++ctx->grain_pos[grain_count].time_acc < ctx->grain_rate) {
        if (++ctx->grain_pos[grain_count].time_offset == ctx->buffer_size)
            ctx->grain_pos[grain_count].time_offset = 0;
    } else
        ctx->grain_pos[grain_count].time_acc = 0;
}

static void set_pos(GranulateContext *ctx, int width, int height)
{
    int grain_w = ctx->eff_grain_w;
    int grain_h = ctx->eff_grain_h;
    unsigned max_grains = ctx->max_grains;
    GrainPos *grain_pos = ctx->grain_pos;
    for (unsigned grain_count = 0; grain_count < max_grains; grain_count++) {
        grain_pos[grain_count].g_pos_x = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
        grain_pos[grain_count].g_pos_y = av_lfg_get(ctx->lfg) % (height - grain_h + 1);
        if (!ctx->pos_lock) {
            grain_pos[grain_count].pos_x = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
            grain_pos[grain_count].pos_y = av_lfg_get(ctx->lfg) % (height - grain_h + 1);
        }
        else {
            grain_pos[grain_count].pos_x = grain_pos[grain_count].g_pos_x;
            grain_pos[grain_count].pos_y = grain_pos[grain_count].g_pos_y;
        }
    }
    ctx->set_grain_w = grain_w;
    ctx->set_grain_h = grain_h;
}

static void set_time(GranulateContext *ctx, unsigned grain_count)
{
    GrainPos *grain_pos = ctx->grain_pos;
    if (ctx->buffer_full)
        grain_pos[grain_count].time_offset = (av_lfg_get(ctx->lfg) % (ctx->buffer_size));
    else
        grain_pos[grain_count].time_offset = (av_lfg_get(ctx->lfg) % (ctx->buffer_index + 1));
    grain_pos[grain_count].time_set = ctx->duration;
    grain_pos[grain_count].time_count = 0;
    grain_pos[grain_count].time_acc = 0;
}

static void set_zoom(GranulateContext *ctx, unsigned grain_count)
{
    GrainPos *grain_pos = ctx->grain_pos;
    grain_pos[grain_count].zoom_offset_w = ctx->zoom > 0 ? av_lfg_get(ctx->lfg) % ctx->zoom_range_w : 0;
    grain_pos[grain_count].zoom_offset_h = ctx->zoom > 0 ? av_lfg_get(ctx->lfg) % ctx->zoom_range_h : 0;
    ctx->zoom_set = ctx->zoom;
}

static int jitter(const GranulateContext *ctx)
{
    if (ctx->jitter && !(av_lfg_get(ctx->lfg) & (jitter_amount[ctx->jitter])))
        return 1;
    else
        return 0;
}

static void set_rand(GranulateContext *ctx)
{
    for (unsigned grain_count = 0; grain_count < ctx->max_grains; grain_count++) {
        ctx->grain_pos[grain_count].rand = av_lfg_get(ctx->lfg);
    }
}

static int filter_frame(AVFilterLink *inlink, AVFrame *in)
{
    AVFilterContext *ctx = inlink->dst;
    GranulateContext *granulate_ctx = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    int ret;

    if (granulate_ctx->n_grains > granulate_ctx->max_grains)
        granulate_ctx->n_grains = granulate_ctx->max_grains;
    if (!granulate_ctx->max_grains)
        goto filter_end;

    if (granulate_ctx->n_grains) {
        ret = ff_inlink_make_frame_writable(inlink, &in);
        if (ret < 0)
            goto fail;
    }

    int width = in->width;
    int height = in->height;

    granulate_ctx->eff_grain_w = (!granulate_ctx->grain_w || granulate_ctx->grain_w > width) ? width : granulate_ctx->grain_w;
    granulate_ctx->eff_grain_h = (!granulate_ctx->grain_h || granulate_ctx->grain_h > height) ? height : granulate_ctx->grain_h;

    granulate_ctx->zoom_range_w = granulate_ctx->eff_grain_w - ((granulate_ctx->eff_grain_w - 1) >> granulate_ctx->zoom);
    granulate_ctx->zoom_range_h = granulate_ctx->eff_grain_h - ((granulate_ctx->eff_grain_h - 1) >> granulate_ctx->zoom);

    const int general_zoom_redraw = granulate_ctx->zoom_set != granulate_ctx->zoom ||
                                    (granulate_ctx->zoom_time && !(granulate_ctx->frame_count % granulate_ctx->zoom_time));

    for (unsigned grain_count = 0; grain_count < granulate_ctx->max_grains; grain_count++) {
        if (general_zoom_redraw ||
            granulate_ctx->grain_pos[grain_count].zoom_offset_w >= granulate_ctx->zoom_range_w ||
            granulate_ctx->grain_pos[grain_count].zoom_offset_h >= granulate_ctx->zoom_range_h)
            set_zoom(granulate_ctx, grain_count);
    }

    AVFrame *buf = granulate_ctx->fbuffer[granulate_ctx->buffer_index];
    ret = av_frame_copy(buf, in);
    if (ret < 0)
        goto fail;

    for (unsigned grain_count = 0; grain_count < granulate_ctx->max_grains; grain_count++) {
        grain_step(granulate_ctx, grain_count);
        if (!granulate_ctx->grain_pos[grain_count].time_set ||
            ++granulate_ctx->grain_pos[grain_count].time_count >= granulate_ctx->duration ||
            jitter(granulate_ctx))
            set_time(granulate_ctx, grain_count);
    }

    if (granulate_ctx->eff_grain_w != granulate_ctx->set_grain_w ||
        granulate_ctx->eff_grain_h != granulate_ctx->set_grain_h ||
        (granulate_ctx->static_time && !(granulate_ctx->frame_count % granulate_ctx->static_time)))
        set_pos(granulate_ctx, width, height);

    set_rand(granulate_ctx);
    granulate(granulate_ctx, in, granulate_ctx->fbuffer, width, height);

    if (granulate_ctx->feedback && granulate_ctx->n_grains) {
        ret = av_frame_copy(buf, in);
        if (ret < 0)
            goto fail;
    }

    granulate_ctx->buffer_index = (granulate_ctx->buffer_index + 1) % granulate_ctx->buffer_size;

    if (!granulate_ctx->buffer_index)
        granulate_ctx->buffer_full = 1;


filter_end:
    granulate_ctx->frame_count++;

    return ff_filter_frame(outlink, in);

fail:
    av_frame_free(&in);

    return ret;
}

static av_cold void uninit(AVFilterContext *ctx)
{
    unsigned i;
    GranulateContext *granulate_ctx = ctx->priv;

    if (granulate_ctx->fbuffer) {
        for (i = 0; i < granulate_ctx->buffer_size; i++)
            av_frame_free(&granulate_ctx->fbuffer[i]);
    }
    av_freep(&granulate_ctx->fbuffer);
    av_freep(&granulate_ctx->grain_pos);
    av_freep(&granulate_ctx->lfg);
}

static const AVFilterPad granulate_inputs[] = {
    {
        .name         = "default",
        .type         = AVMEDIA_TYPE_VIDEO,
        .config_props = config_props,
        .filter_frame = filter_frame,
    },
};

const FFFilter ff_vf_granulate = {
    .p.name        = "granulate",
    .p.description = NULL_IF_CONFIG_SMALL("Granulate past frames in current frame"),
    .p.priv_class  = &granulate_class,
    .p.flags       = 0,
    .priv_size     = sizeof(GranulateContext),
    .init          = init,
    .uninit        = uninit,
    .process_command = granulate_process_command,
    FILTER_INPUTS(granulate_inputs),
    FILTER_OUTPUTS(ff_video_default_filterpad),
    FILTER_QUERY_FUNC2(query_formats),
};
