/*
 * Copyright (c) 2026 Gian Paolo Gigante
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/**
 * @file
 * Time-Domain Video Granulator: Granulate past frames in current frame
 *
 */

#include "avfilter.h"
#include "libavutil/error.h"
#include "libavutil/attributes.h"
#include "libavutil/frame.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "libavutil/lfg.h"
#include "libavutil/pixdesc.h"
#include "libavutil/random_seed.h"
#include "formats.h"
#include "video.h"
#include <limits.h>
#include <stdint.h>

#define N_RGB_PLANES 3
#define RGB_0_OFFSET 0
#define RGB_1_OFFSET 1
#define RGB_2_OFFSET 2

static const uint32_t jitter_amount[] = {0, (1u << 15) - 1, (1u << 14) - 1, (1u << 13) - 1, (1u << 12) - 1, (1u << 11) - 1, (1u << 10) - 1, (1u << 9) - 1, (1u << 7) - 1, (1u << 5) - 1};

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
                            uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg);

typedef struct GrainPos {
    int pos_x, pos_y;
    int g_pos_x, g_pos_y;
    unsigned int time_offset, time_set, time_count;
    int zoom_offset_w, zoom_offset_h;
} GrainPos;

typedef struct GranulateContext {
    const AVClass *class;

    uint8_t log2_chroma_h, log2_chroma_w;
    copy_grain copy_grain_fn;
    AVFrame **fbuffer;
    unsigned int n_grains;
    unsigned int buffer_size, buffer_index;
    unsigned int buffer_full;
    unsigned int duration;
    unsigned int jitter;
    filter_mode mode;
    ghosting_mode ghosting;
    int grain_w, grain_h;
    unsigned int fullscreen;
    int set_grain_w, set_grain_h;
    unsigned int zoom, zoom_set, zoom_time;
    int zoom_range_w, zoom_range_h;
    unsigned int static_grains;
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
    {"n_grains", "number of grains per frame", OFFSET(n_grains), AV_OPT_TYPE_UINT, {.i64=1}, 0, UINT_MAX, FLAGS},
    {"buffer", "set the size of the buffer", OFFSET(buffer_size), AV_OPT_TYPE_UINT, {.i64=1}, 1, 8192, FLAGS},
    {"duration", "set the duration in frames of grains", OFFSET(duration), AV_OPT_TYPE_UINT, {.i64=1}, 1, UINT_MAX, FLAGS | R},
    {"jitter", "set the amount of jitter applied to grain duration", OFFSET(jitter), AV_OPT_TYPE_UINT, {.i64=0}, 0, 9, FLAGS | R},
    {"mode", "set mode", OFFSET(mode), AV_OPT_TYPE_INT, {.i64=MODE_PIXELS}, MODE_PIXELS, MODE_DITHER, FLAGS | R},
    {"ghosting", "select type of ghosting", OFFSET(ghosting), AV_OPT_TYPE_INT, {.i64=NO_GHOSTING}, NO_GHOSTING, CHROMA_GHOSTING, FLAGS | R},
    {"grain_w", "set the width of each grain in px", OFFSET(grain_w), AV_OPT_TYPE_UINT, {.i64=0}, 0, 8192, FLAGS | R},
    {"grain_h", "set the height of each grain in px", OFFSET(grain_h), AV_OPT_TYPE_UINT, {.i64=0}, 0, 8192, FLAGS | R},
    {"zoom", "set zoom amount", OFFSET(zoom), AV_OPT_TYPE_UINT, {.i64=1}, 1, 256, FLAGS | R},
    {"zoom_time", "set number of frames before zoom offset is reset", OFFSET(zoom_time), AV_OPT_TYPE_UINT, {.i64=0}, 0, UINT_MAX, FLAGS | R},
    {"static_grains", "toggle stable grain position", OFFSET(static_grains), AV_OPT_TYPE_BOOL, {.i64=0}, 0, 1, FLAGS | R},
    {"static_time","set number of frames before static grains are reset", OFFSET(static_time), AV_OPT_TYPE_UINT, {.i64=0}, 0, UINT_MAX, FLAGS | R},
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
    granulate_ctx->set_grain_w = 0;
    granulate_ctx->set_grain_h = 0;
    granulate_ctx->fullscreen = 1;
    granulate_ctx->buffer_full = 0;

    return 0;
}

static int query_formats(const AVFilterContext *ctx, AVFilterFormatsConfig **cfg_in, AVFilterFormatsConfig **cfg_out)
{
    GranulateContext *granulate_ctx = ctx->priv;
    static const enum AVPixelFormat pix_fmts[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV444P,
                                                AV_PIX_FMT_GRAY8, AV_PIX_FMT_RGB24, AV_PIX_FMT_BGR24, AV_PIX_FMT_NONE};

    if (!granulate_ctx->n_grains)
        return 0;

    return ff_set_pixel_formats_from_list2(ctx, cfg_in, cfg_out, pix_fmts);
}

static int granulate_process_command(AVFilterContext *ctx, const char *cmd, const char *arg, char *res, int res_len, int flags)
{
    return ff_filter_process_command(ctx, cmd, arg, res, res_len, flags);
}

static void copy_grain_YUV(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy, int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting, int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg);

static void copy_grain_GRAY(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy, int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting, int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg);

static void copy_grain_RGB(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy, int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting, int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg);

static int config_props(AVFilterLink *inlink)
{
    AVFilterContext *ctx = inlink->dst;
    GranulateContext *granulate_ctx = ctx->priv;
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(inlink->format);

    if (!granulate_ctx->n_grains)
        goto end_config;

    granulate_ctx->log2_chroma_h = desc->log2_chroma_h;
    granulate_ctx->log2_chroma_w = desc->log2_chroma_w;

    switch (inlink->format) {
        case AV_PIX_FMT_YUV420P:
            granulate_ctx->copy_grain_fn = copy_grain_YUV; break;
        case AV_PIX_FMT_YUV422P:
            granulate_ctx->copy_grain_fn = copy_grain_YUV; break;
        case AV_PIX_FMT_YUV444P:
            granulate_ctx->copy_grain_fn = copy_grain_YUV; break;
        case AV_PIX_FMT_GRAY8:
            granulate_ctx->copy_grain_fn = copy_grain_GRAY; break;
        case AV_PIX_FMT_RGB24:
            granulate_ctx->copy_grain_fn = copy_grain_RGB; break;
        case AV_PIX_FMT_BGR24:
            granulate_ctx->copy_grain_fn = copy_grain_RGB; break;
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

static av_always_inline void copy_px_data0(AVFrame *dst, const AVFrame *src, int d_row_offset, int s_row_offset, int d_col_offset,int s_col_offset) {
    dst->data[0][d_row_offset * dst->linesize[0] + d_col_offset] = src->data[0][s_row_offset * src->linesize[0] + s_col_offset];
}

static av_always_inline void copy_px_data1(AVFrame *dst, const AVFrame *src, int d_row_offset, int s_row_offset, int d_col_offset,int s_col_offset) {
    dst->data[1][d_row_offset * dst->linesize[1] + d_col_offset] = src->data[1][s_row_offset * src->linesize[1] + s_col_offset];
}

static av_always_inline void copy_px_data2(AVFrame *dst, const AVFrame *src, int d_row_offset, int s_row_offset, int d_col_offset,int s_col_offset) {
    dst->data[2][d_row_offset * dst->linesize[2] + d_col_offset] = src->data[2][s_row_offset * src->linesize[2] + s_col_offset];
}

static void copy_grain_YUV(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg)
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
            s_row_offset = sy + row / zoom;
            for (int col = 0; col < grain_w; col += col_step) {
                d_col_offset = dx + col;
                s_col_offset = sx + col / zoom;
                if (mode != MODE_DITHER) {
                    copy_px_data0(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                }
                else {
                    if (av_lfg_get(lfg) & 1)
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                }
            }
        }
    }
    if (ghosting != LUMA_GHOSTING) {
        for (int row = 0; row < grain_h_chroma; row += row_step) {
            d_row_offset = dy_chroma + row;
            s_row_offset = sy_chroma + row / zoom;
            for (int col = 0; col < grain_w_chroma; col += col_step) {
                d_col_offset = dx_chroma + col;
                s_col_offset = sx_chroma + col / zoom;
                if (mode != MODE_DITHER) {
                    copy_px_data1(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                    copy_px_data2(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                }
                else {
                    if (av_lfg_get(lfg) & 1) {
                        copy_px_data1(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                        copy_px_data2(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
                    }
                }
            }
        }
    }
}

static void copy_grain_GRAY(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg)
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
        s_row_offset = sy + row / zoom;
        for (int col = 0; col < grain_w; col += col_step) {
            d_col_offset = dx + col;
            s_col_offset = sx + col / zoom;
            if (mode != MODE_DITHER) {
                copy_px_data0(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
            }
            else {
                if (av_lfg_get(lfg) & 1)
                    copy_px_data0(dst, src, d_row_offset, s_row_offset, d_col_offset, s_col_offset);
            }
        }
    }
}

static void copy_grain_RGB(AVFrame *dst, const AVFrame *src, int sx, int sy, int dx, int dy,
                            int grain_w, int grain_h, filter_mode mode, ghosting_mode ghosting,
                            int zoom, uint8_t log2_chroma_h, uint8_t log2_chroma_w, AVLFG *lfg)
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
        s_row_offset = sy + row / zoom;
        for (int col = 0; col < grain_w; col += col_step) {
            d1_col_offset = (dx + col) * N_RGB_PLANES + RGB_0_OFFSET;
            s1_col_offset = (sx + col / zoom) * N_RGB_PLANES + RGB_0_OFFSET;
            d2_col_offset = (dx + col) * N_RGB_PLANES + RGB_1_OFFSET;
            s2_col_offset = (sx + col / zoom) * N_RGB_PLANES + RGB_1_OFFSET;
            d3_col_offset = (dx + col) * N_RGB_PLANES + RGB_2_OFFSET;
            s3_col_offset = (sx + col / zoom) * N_RGB_PLANES + RGB_2_OFFSET;
            if (mode != MODE_DITHER) {
                if (!ghosting) {
                    copy_px_data0(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset);
                    copy_px_data0(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset);
                    copy_px_data0(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset);
                }
                else {
                    uint32_t r = av_lfg_get(lfg);
                    if (r & 2)
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset);
                    if (r & 4)
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset);
                    if (r & 8)
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset);
                }
            }
            else {
                uint32_t r = av_lfg_get(lfg);
                if (r & 1) {
                    if (!ghosting) {
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset);
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset);
                        copy_px_data0(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset);
                        }
                    else {
                        if (r & 2)
                            copy_px_data0(dst, src, d_row_offset, s_row_offset, d1_col_offset, s1_col_offset);
                        if (r & 4)
                            copy_px_data0(dst, src, d_row_offset, s_row_offset, d2_col_offset, s2_col_offset);
                        if (r & 8)
                            copy_px_data0(dst, src, d_row_offset, s_row_offset, d3_col_offset, s3_col_offset);
                    }
                }
            }
        }
    }
}


static void granulate_rand(const GranulateContext *ctx, AVFrame *dst, AVFrame **src, int width, int height)
{
    AVFrame *src_f = NULL;

    int grain_w = ctx->grain_w;
    int grain_h = ctx->grain_h;
    unsigned n_grains = ctx->n_grains;
    unsigned g_src = 0;

    for (unsigned grain_count = 0; grain_count < n_grains; grain_count++) {
        if (!ctx->grain_pos[grain_count].time_set) {
            if (ctx->buffer_full) {
                g_src = av_lfg_get(ctx->lfg) % ctx->buffer_size;
                src_f = src[g_src];
            }
            else {
                g_src = av_lfg_get(ctx->lfg) % (ctx->buffer_index + 1);
                src_f = src[g_src];
            }
        }
        else {
            g_src = (ctx->grain_pos[grain_count].time_offset + ctx->frame_count) % ctx->buffer_size;
            src_f = src[g_src];
        }
        int sx = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
        int sy = av_lfg_get(ctx->lfg) % (height - grain_h + 1);
        int dx = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
        int dy = av_lfg_get(ctx->lfg) % (height - grain_h + 1);

        ctx->copy_grain_fn(dst, src_f, sx + ctx->grain_pos[grain_count].zoom_offset_w, sy + ctx->grain_pos[grain_count].zoom_offset_h, dx, dy, grain_w, grain_h, ctx->mode, ctx->ghosting, ctx->zoom, ctx->log2_chroma_h, ctx->log2_chroma_w, ctx->lfg);
    }
}

static void granulate_pos(const GranulateContext *ctx, AVFrame *dst, AVFrame **src, int width, int height)
{
    AVFrame *src_f = NULL;

    int grain_w = ctx->grain_w;
    int grain_h = ctx->grain_h;
    unsigned n_grains = ctx->n_grains;
    GrainPos *grain_pos = ctx->grain_pos;
    unsigned g_src = 0;

    for (unsigned grain_count = 0; grain_count < n_grains; grain_count++) {
        if (!ctx->grain_pos[grain_count].time_set) {
            if (ctx->buffer_full) {
                g_src = av_lfg_get(ctx->lfg) % ctx->buffer_size;
                src_f = src[g_src];
            }
            else {
                g_src = av_lfg_get(ctx->lfg) % (ctx->buffer_index + 1);
                src_f = src[g_src];
            }
        }
        else {
            g_src = (ctx->grain_pos[grain_count].time_offset + ctx->frame_count) % ctx->buffer_size;
            src_f = src[g_src];
        }
        ctx->copy_grain_fn(dst, src_f, grain_pos[grain_count].g_pos_x + grain_pos[grain_count].zoom_offset_w, grain_pos[grain_count].g_pos_y + grain_pos[grain_count].zoom_offset_h, grain_pos[grain_count].pos_x, grain_pos[grain_count].pos_y, grain_w, grain_h, ctx->mode, ctx->ghosting, ctx->zoom, ctx->log2_chroma_h, ctx->log2_chroma_w, ctx->lfg);
    }
}

static void set_pos(GranulateContext *ctx, int width, int height)
{
    int grain_w = ctx->grain_w;
    int grain_h = ctx->grain_h;
    unsigned n_grains = ctx->n_grains;
    GrainPos *grain_pos = ctx->grain_pos;

    for (unsigned grain_count = 0; grain_count < n_grains; grain_count++) {
        grain_pos[grain_count].g_pos_x = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
        grain_pos[grain_count].g_pos_y = av_lfg_get(ctx->lfg) % (height - grain_h + 1);
        grain_pos[grain_count].pos_x = av_lfg_get(ctx->lfg) % (width - grain_w + 1);
        grain_pos[grain_count].pos_y = av_lfg_get(ctx->lfg) % (height - grain_h + 1);
    }
    ctx->set_grain_w = ctx->grain_w;
    ctx->set_grain_h = ctx->grain_h;
}

static void set_time(GranulateContext *ctx, unsigned grain_count)
{
    GrainPos *grain_pos = ctx->grain_pos;
    grain_pos[grain_count].time_offset = 1 + (av_lfg_get(ctx->lfg) % (ctx->buffer_size - 1));
    grain_pos[grain_count].time_set = ctx->duration;
    grain_pos[grain_count].time_count = 0;
}

static void set_zoom(GranulateContext *ctx, unsigned grain_count)
{
    GrainPos *grain_pos = ctx->grain_pos;
    grain_pos[grain_count].zoom_offset_w = ctx->zoom > 1 ? av_lfg_get(ctx->lfg) % ctx->zoom_range_w : 0;
    grain_pos[grain_count].zoom_offset_h = ctx->zoom > 1 ? av_lfg_get(ctx->lfg) % ctx->zoom_range_h : 0;
    ctx->zoom_set = ctx->zoom;
}

static unsigned jitter(const GranulateContext *ctx)
{
    if (ctx->jitter && !(av_lfg_get(ctx->lfg) & (jitter_amount[ctx->jitter])))
        return 1;
    else
        return 0;
}

static int filter_frame(AVFilterLink *inlink, AVFrame *in)
{
    AVFilterContext *ctx = inlink->dst;
    GranulateContext *granulate_ctx = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    AVFrame *out = NULL;
    int ret;

    if (granulate_ctx->n_grains) {
        ret = ff_inlink_make_frame_writable(inlink, &in);
        if (ret < 0)
            goto fail;
        out = in;
    }
    else {
        out = in;
        goto filter_end;
    }

    int width = in->width;
    int height = in->height;

    granulate_ctx->fullscreen = !granulate_ctx->grain_w && !granulate_ctx->grain_h;

    if (!granulate_ctx->fullscreen) {
        if (granulate_ctx->grain_w > width || granulate_ctx->grain_w == 0)
            granulate_ctx->grain_w = width;
        if (granulate_ctx->grain_h > height || granulate_ctx->grain_h == 0)
            granulate_ctx->grain_h = height;
    } else {
        granulate_ctx->grain_w = width;
        granulate_ctx->grain_h = height;
    }

    granulate_ctx->zoom_range_w = granulate_ctx->grain_w - ((granulate_ctx->grain_w - 1) / granulate_ctx->zoom);
    granulate_ctx->zoom_range_h = granulate_ctx->grain_h - ((granulate_ctx->grain_h - 1) / granulate_ctx->zoom);

    const int general_zoom_redraw = (granulate_ctx->zoom_set != granulate_ctx->zoom || (granulate_ctx->zoom_time) && !(granulate_ctx->frame_count % granulate_ctx->zoom_time));

    for (unsigned grain_count = 0; grain_count < granulate_ctx->n_grains; grain_count++) {
        if (general_zoom_redraw || granulate_ctx->grain_pos[grain_count].zoom_offset_w >= granulate_ctx->zoom_range_w || granulate_ctx->grain_pos[grain_count].zoom_offset_h >= granulate_ctx->zoom_range_h)
            set_zoom(granulate_ctx, grain_count);
    }

    AVFrame *buf = granulate_ctx->fbuffer[granulate_ctx->buffer_index];
    ret = av_frame_copy(buf, in);
    if (ret < 0)
        goto fail;

    if (granulate_ctx->buffer_size > 1 && granulate_ctx->buffer_full) {
        for (unsigned grain_count = 0; grain_count < granulate_ctx->n_grains; grain_count++) {
            if (++granulate_ctx->grain_pos[grain_count].time_count >= granulate_ctx->grain_pos[grain_count].time_set || jitter(granulate_ctx))
                set_time(granulate_ctx, grain_count);
        }
    }

    if (granulate_ctx->static_grains) {
        if (granulate_ctx->grain_w != granulate_ctx->set_grain_w || granulate_ctx->grain_h != granulate_ctx->set_grain_h || (granulate_ctx->static_time && !(granulate_ctx->frame_count % granulate_ctx->static_time))) {
            set_pos(granulate_ctx, width, height);
            granulate_pos(granulate_ctx, out, granulate_ctx->fbuffer, width, height);
        }
        else {
            granulate_pos(granulate_ctx, out, granulate_ctx->fbuffer, width, height);
        }
    }
    else {
        granulate_rand(granulate_ctx, out, granulate_ctx->fbuffer, width, height);
    }

    granulate_ctx->buffer_index = (granulate_ctx->buffer_index + 1) % granulate_ctx->buffer_size;

    if (!granulate_ctx->buffer_index)
        granulate_ctx->buffer_full = 1;


filter_end:
    granulate_ctx->frame_count++;

    return ff_filter_frame(outlink, out);

fail:
    av_frame_free(&in);

    return ret;
}

static av_cold void uninit(AVFilterContext *ctx)
{
    unsigned i;
    GranulateContext *granulate_ctx = ctx->priv;

    if (granulate_ctx->n_grains) {
        for (i = 0; i < granulate_ctx->buffer_size; i++)
            av_frame_free(&granulate_ctx->fbuffer[i]);
        av_freep(&granulate_ctx->fbuffer);
        av_freep(&granulate_ctx->grain_pos);
    }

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
