/**
 * xrdp: A Remote Desktop Protocol server.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * wlup: frames to xrdp's GFX H.264 encoder
 *
 * When xrdp has chosen GFX H.264 for the client (capture code
 * CC_GFX_A2), frames go the way xorgxrdp sends them, rather than
 * through server_paint_rect(), which xrdp sends as planar bitmaps:
 *
 *   - the damage collected since the last frame is cut per client
 *     monitor: xrdp made a GFX surface for each, and keeps an H.264
 *     stream per surface. Each monitor with damage gets a frame of its
 *     own, with the monitor's index as the surface id and in the top 4
 *     bits of the WIRETOSURFACE_1 flags, and its damage relative to it
 *   - a monitor's damage is converted to NV12 (BT.709, full range), or
 *     to yuv444 when xrdp asks for it (AV1 in 4:4:4), in a
 *     new anonymous mapping the size of the monitor. Only the damaged
 *     rectangles, widened to even coordinates, are filled in: the
 *     encoder copies just those into its own picture
 *   - STARTFRAME, WIRETOSURFACE_1 (AVC420) and ENDFRAME go to
 *     server_egfx_cmd(), which hands the mapping to the encoder thread
 *     and unmaps it once the frame is encoded
 *   - the next update waits for mod_frame_ack() of the last frame sent.
 *     xrdp acknowledges a frame once it is encoded and the client has
 *     not fallen more than a few frames behind, so a slow link lowers
 *     the frame rate instead of filling up with frames: damage keeps
 *     collecting meanwhile
 */

#if defined(HAVE_CONFIG_H)
#include <config_ac.h>
#endif

#include <string.h>
#include <sys/mman.h>

#include "wlup.h"
#include "wlup_gfx.h"
#include "log.h"
#include "xrdp_constants.h"

/* Codec and pixel format of WIRETOSURFACE_1 (MS-RDPEGFX) */
#define GFX_CODECID_PLANAR 0x000A
#define GFX_CODECID_AVC420 0x000B
#define GFX_PIXEL_FORMAT_XRGB_8888 0x20

/* Commands understood by xrdp's encoder (xrdp_encoder.c) */
#define GFX_CMDID_WIRETOSURFACE_1 0x0001
#define GFX_CMDID_STARTFRAME 0x000B
#define GFX_CMDID_ENDFRAME 0x000C

/******************************************************************************/
void
wlup_gfx_init(struct wlup *v, const struct xrdp_client_info *ci)
{
    /* A GFX surface per client monitor, each cut from the one output */
    v->gfx_h264 = ci->capture_code == CC_GFX_A2 &&
                  (ci->capture_format == XRDP_nv12_709fr ||
                   ci->capture_format == XRDP_yuv444_709fr);
    /* AV1 in 4:4:4: xrdp asks for full colour resolution */
    v->gfx_yuv444 = ci->capture_format == XRDP_yuv444_709fr;
    memset(&v->refine, 0, sizeof(v->refine));
    v->gfx_frame_id = 0;
    v->gfx_frame_acked = 0;
    v->gfx_num_damage = 0;
    v->gfx_damage_overflow = 0;
    LOG(LOG_LEVEL_INFO, "wlup: frames go to %s",
        !v->gfx_h264 ? "server_paint_rect()" : v->gfx_yuv444 ?
        "the GFX encoder, as yuv444" : "the GFX H.264 encoder");
}

/******************************************************************************/
void
wlup_gfx_add_damage(struct wlup *v, int x, int y, int cx, int cy)
{
    short *d = v->gfx_damage;
    int i;

    if (!v->gfx_damage_overflow && v->gfx_num_damage < WLUP_MAX_DAMAGE)
    {
        i = v->gfx_num_damage++ * 4;
        d[i] = x;
        d[i + 1] = y;
        d[i + 2] = cx;
        d[i + 3] = cy;
        return;
    }
    if (!v->gfx_damage_overflow)
    {
        /* Collapse everything into a bounding box, kept in d[0..3] */
        for (i = 1; i < v->gfx_num_damage; ++i)
        {
            int right = MAX(d[0] + d[2], d[i * 4] + d[i * 4 + 2]);
            int bottom = MAX(d[1] + d[3], d[i * 4 + 1] + d[i * 4 + 3]);
            d[0] = MIN(d[0], d[i * 4]);
            d[1] = MIN(d[1], d[i * 4 + 1]);
            d[2] = right - d[0];
            d[3] = bottom - d[1];
        }
        v->gfx_num_damage = 1;
        v->gfx_damage_overflow = 1;
    }
    {
        int right = MAX(d[0] + d[2], x + cx);
        int bottom = MAX(d[1] + d[3], y + cy);
        d[0] = MIN(d[0], x);
        d[1] = MIN(d[1], y);
        d[2] = right - d[0];
        d[3] = bottom - d[1];
    }
}

/******************************************************************************/
void
wlup_gfx_copy_damage(struct wlup *v, int x, int y, int cx, int cy)
{
    size_t stride = (size_t)v->buffer_width * 4;
    size_t size = stride * v->buffer_height;
    int right;
    int bottom;
    char *src;
    char *dst;

    if (v->gfx_shadow_size != size)
    {
        /* A new buffer: the copy starts as all of it */
        g_free(v->gfx_shadow);
        v->gfx_shadow = (char *)g_malloc(size, 0);
        v->gfx_shadow_size = v->gfx_shadow != NULL ? size : 0;
        if (v->gfx_shadow != NULL)
        {
            g_memcpy(v->gfx_shadow, v->pixels, size);
        }
        return;
    }
    /* send_frame() widens the rectangles to even coordinates */
    right = MIN((x + cx + 1) & ~1, v->buffer_width);
    bottom = MIN((y + cy + 1) & ~1, v->buffer_height);
    x &= ~1;
    y &= ~1;
    src = v->pixels + (size_t)y * stride + (size_t)x * 4;
    dst = v->gfx_shadow + (size_t)y * stride + (size_t)x * 4;
    for (; y < bottom; ++y)
    {
        g_memcpy(dst, src, (size_t)(right - x) * 4);
        src += stride;
        dst += stride;
    }
}

/******************************************************************************/
void
wlup_gfx_free_shadow(struct wlup *v)
{
    g_free(v->gfx_shadow);
    v->gfx_shadow = NULL;
    v->gfx_shadow_size = 0;
}

/******************************************************************************/
/* Converts a rectangle with even coordinates from 32-bit xRGB to NV12,
 * BT.709 full range: the format xrdp asks for with XRDP_nv12_709fr */
static void
xrgb_to_nv12_709fr(const uint8_t *src, int src_stride,
                   uint8_t *dst_y, uint8_t *dst_uv, int dst_stride,
                   int x1, int y1, int x2, int y2)
{
    int x;
    int y;
    int i;

    for (y = y1; y < y2; y += 2)
    {
        const uint32_t *s[2];
        uint8_t *dy[2];
        uint8_t *duv = dst_uv + (size_t)(y / 2) * dst_stride + x1;

        s[0] = (const uint32_t *)(src + (size_t)y * src_stride) + x1;
        s[1] = (const uint32_t *)(src + (size_t)(y + 1) * src_stride) + x1;
        dy[0] = dst_y + (size_t)y * dst_stride + x1;
        dy[1] = dst_y + (size_t)(y + 1) * dst_stride + x1;
        for (x = x1; x < x2; x += 2)
        {
            int u_sum = 0;
            int v_sum = 0;

            /* the 2x2 block shares one U and one V */
            for (i = 0; i < 4; ++i)
            {
                uint32_t pixel = s[i >> 1][i & 1];
                int r = (pixel >> 16) & 0xff;
                int g = (pixel >> 8) & 0xff;
                int b = pixel & 0xff;

                dy[i >> 1][i & 1] = (54 * r + 183 * g + 18 * b) >> 8;
                u_sum += ((-29 * r - 99 * g + 128 * b) >> 8) + 128;
                v_sum += ((128 * r - 116 * g - 12 * b) >> 8) + 128;
            }
            duv[0] = MIN(MAX((u_sum + 2) >> 2, 0), 255);
            duv[1] = MIN(MAX((v_sum + 2) >> 2, 0), 255);
            s[0] += 2;
            s[1] += 2;
            dy[0] += 2;
            dy[1] += 2;
            duv += 2;
        }
    }
}

/******************************************************************************/
/* Converts a rectangle from 32-bit xRGB to XRDP_yuv444_709fr: a 32-bit
 * pixel each, 0xff << 24 | V << 16 | U << 8 | Y, as xrdp_accel_assist's
 * shader writes it. BT.709 full range, as xrgb_to_nv12_709fr(), but with
 * a U and a V for every pixel */
static void
xrgb_to_yuv444_709fr(const uint8_t *src, int src_stride,
                     uint8_t *dst, int dst_stride,
                     int x1, int y1, int x2, int y2)
{
    int x;
    int y;

    for (y = y1; y < y2; ++y)
    {
        const uint32_t *s = (const uint32_t *)(src + (size_t)y * src_stride);
        uint32_t *d = (uint32_t *)(dst + (size_t)y * dst_stride);

        for (x = x1; x < x2; ++x)
        {
            int r = (s[x] >> 16) & 0xff;
            int g = (s[x] >> 8) & 0xff;
            int b = s[x] & 0xff;
            int yy = (54 * r + 183 * g + 18 * b) >> 8;
            int u = ((-29 * r - 99 * g + 128 * b) >> 8) + 128;
            int vv = ((128 * r - 116 * g - 12 * b) >> 8) + 128;

            d[x] = 0xff000000u | (uint32_t)MIN(MAX(vv, 0), 255) << 16 |
                   (uint32_t)MIN(MAX(u, 0), 255) << 8 | (uint32_t)yy;
        }
    }
}

/******************************************************************************/
/* One GFX surface: a client monitor, at x, y in the desktop */
struct gfx_monitor
{
    int index; /* surface id and encoder index */
    int x;
    int y;
    int width;
    int height;
};

/* Fills in the client's monitors, as xrdp made a GFX surface for each
 * (xrdp_mm_egfx_create_surfaces()), and returns how many. Without a
 * monitor list, the desktop is one surface */
static int
get_monitors(struct wlup *v, struct gfx_monitor *mons)
{
    const struct display_size_description *ds;
    int count = 0;
    int i;

    ds = v->client_info != NULL ? &v->client_info->display_sizes : NULL;
    if (ds == NULL || ds->monitorCount < 1)
    {
        mons[0].index = 0;
        mons[0].x = 0;
        mons[0].y = 0;
        mons[0].width = v->server_width;
        mons[0].height = v->server_height;
        return 1;
    }
    for (i = 0; i < ds->monitorCount && i < WLUP_MAX_MONITORS; ++i)
    {
        const struct monitor_info *mi = &ds->minfo_wm[i];

        mons[count].index = i;
        mons[count].x = mi->left;
        mons[count].y = mi->top;
        mons[count].width = mi->right - mi->left + 1;
        mons[count].height = mi->bottom - mi->top + 1;
        if (mons[count].width > 0 && mons[count].height > 0)
        {
            ++count;
        }
    }
    return count;
}

/******************************************************************************/
/* Writes the damage inside a monitor as rects (x, y, cx, cy) relative to
 * the monitor, either as they are (destination rects) or widened to even
 * coordinates (copy rects, for the 2x2 chroma blocks). Only the part the
 * capture buffer covers counts. Returns the number of rects written */
static int
out_damage_rects(struct wlup *v, struct stream *s,
                 const struct gfx_monitor *m, int even, short *copy_rects)
{
    int width = MIN(m->width, v->buffer_width - m->x);
    int height = MIN(m->height, v->buffer_height - m->y);
    int count = 0;
    int i;

    for (i = 0; i < v->gfx_num_damage; ++i)
    {
        int x1 = MAX(v->gfx_damage[i * 4] - m->x, 0);
        int y1 = MAX(v->gfx_damage[i * 4 + 1] - m->y, 0);
        int x2 = MIN(v->gfx_damage[i * 4] + v->gfx_damage[i * 4 + 2] - m->x,
                     width);
        int y2 = MIN(v->gfx_damage[i * 4 + 1] + v->gfx_damage[i * 4 + 3] -
                     m->y, height);

        if (even)
        {
            x1 &= ~1;
            y1 &= ~1;
            x2 = MIN((x2 + 1) & ~1, width & ~1);
            y2 = MIN((y2 + 1) & ~1, height & ~1);
        }
        if (x2 <= x1 || y2 <= y1)
        {
            continue;
        }
        if (s != NULL)
        {
            out_uint16_le(s, x1);
            out_uint16_le(s, y1);
            out_uint16_le(s, x2 - x1);
            out_uint16_le(s, y2 - y1);
        }
        if (copy_rects != NULL)
        {
            copy_rects[count * 4] = x1;
            copy_rects[count * 4 + 1] = y1;
            copy_rects[count * 4 + 2] = x2;
            copy_rects[count * 4 + 3] = y2;
        }
        ++count;
    }
    return count;
}

/******************************************************************************/
/* Both codecs use the same encoder FIFO, frame sequence and ack window.
 * Never call the window manager's synchronous bitmap sender from wlup. */
static void
begin_frame(struct wlup *v, struct stream *s)
{
    out_uint16_le(s, GFX_CMDID_STARTFRAME);
    out_uint16_le(s, 0);
    out_uint32_le(s, 16);
    out_uint32_le(s, v->gfx_frame_id + 1);
    out_uint32_le(s, 0);
}

/* server_egfx_cmd takes ownership of the mapping, including on failure. */
static int
submit_frame(struct wlup *v, struct stream *s, uint8_t *data, int bytes)
{
    int rv;

    out_uint16_le(s, GFX_CMDID_ENDFRAME);
    out_uint16_le(s, 0);
    out_uint32_le(s, 12);
    out_uint32_le(s, v->gfx_frame_id + 1);
    s_mark_end(s);
    rv = v->server_egfx_cmd(v, s->data, (int)(s->end - s->data),
                            (char *)data, bytes);
    free_stream(s);
    if (rv == 0)
    {
        ++v->gfx_frame_id;
        v->gfx_sent_time = g_get_elapsed_ms();
    }
    return rv;
}

#define REFINE_IDLE_MS 350
#define REFINE_MAX_TILES 16
#define REFINE_TILE 64
#define REFINE_COMMAND_BYTES 27

static int
can_refine(const struct wlup *v)
{
    const struct display_size_description *ds;

    if (!v->gfx_planar_refine || !v->gfx_h264 || v->gfx_yuv444 ||
            v->backend != WLUP_BACKEND_KWIN ||
            v->client_info == NULL || v->gfx_shadow != NULL ||
            v->client_info->capture_format != XRDP_nv12_709fr ||
            !wlup_can_paint(v) || v->resize_pending ||
            v->buffer_width < 1 || v->buffer_width > 8192 ||
            v->buffer_height < 1 || v->buffer_height > 8192 ||
            v->server_width != v->buffer_width || v->server_height != v->buffer_height ||
            v->pixels_size != (size_t)v->buffer_width * v->buffer_height * 4)
    {
        return 0;
    }
    ds = &v->client_info->display_sizes;
    return ds->session_width == (unsigned int)v->buffer_width &&
           ds->session_height == (unsigned int)v->buffer_height &&
           (ds->monitorCount == 0 ||
            (ds->monitorCount == 1 && ds->minfo_wm[0].left == 0 &&
             ds->minfo_wm[0].top == 0 && ds->minfo_wm[0].right == v->buffer_width - 1 &&
             ds->minfo_wm[0].bottom == v->buffer_height - 1));
}

/* Cover the one-pixel border added by out_RFX_AVC420_METABLOCK().
 * A blinking caret must not postpone unrelated parts of the desktop. */
static void
remember_tiles(struct wlup *v)
{
    const int cols = (v->buffer_width + REFINE_TILE - 1) / REFINE_TILE;
    const unsigned int now = v->gfx_sent_time;
    int i;

    for (i = 0; i < v->gfx_num_damage; ++i)
    {
        const short *d = v->gfx_damage + 4 * i;
        int x0 = MAX(0, d[0] - 1) / REFINE_TILE;
        int y0 = MAX(0, d[1] - 1) / REFINE_TILE;
        int x1 = MIN(v->buffer_width - 1, d[0] + d[2]) / REFINE_TILE;
        int y1 = MIN(v->buffer_height - 1, d[1] + d[3]) / REFINE_TILE;
        int y;

        for (y = y0; y <= y1; ++y)
        {
            int x;

            for (x = x0; x <= x1; ++x)
            {
                unsigned int *stamp = &v->refine.changed[y * cols + x];
                if (*stamp == 0)
                {
                    ++v->refine.pending;
                }
                /* Reserve zero for a clean tile, even at timer wrap. */
                *stamp = now ? now : (unsigned int) -1;
            }
        }
    }
}

/* Return the time until a batch is ready, or -1 for no work. When
 * requested, collect due tiles in circular order. While other parts
 * of the screen are moving, allow one tile per 64 ms, not a full batch. */
static int
next_tiles(struct wlup *v, int *ids, int *count)
{
    unsigned int now = g_get_elapsed_ms();
    unsigned int elapsed = now - v->refine.last;
    int active = now - v->refine.last_avc < 80;
    int interval = active ? 64 : 8;
    int n = 0;
    int wait = -1;
    int cols;
    int total;
    int i;

    if (v->refine.pending == 0 || !can_refine(v) || !wlup_wants_frames(v))
    {
        return -1;
    }
    cols = (v->buffer_width + REFINE_TILE - 1) / REFINE_TILE;
    total = cols * ((v->buffer_height + REFINE_TILE - 1) / REFINE_TILE);
    for (i = 0; i < total; ++i)
    {
        int id = (v->refine.cursor + i) % total;
        unsigned int stamp = v->refine.changed[id];

        if (stamp != 0)
        {
            unsigned int age = now - stamp;
            int left = age >= REFINE_IDLE_MS ? 0 : (int)(REFINE_IDLE_MS - age);

            if (wait < 0 || left < wait)
            {
                wait = left;
            }
            if (left == 0)
            {
                if (ids == NULL)
                {
                    break;
                }
                ids[n++] = id;
                if (active || n == REFINE_MAX_TILES)
                {
                    break;
                }
            }
        }
    }
    if (count != NULL)
    {
        *count = n;
    }
    if (wait >= 0 && elapsed < (unsigned int)interval)
    {
        wait = MAX(wait, interval - (int)elapsed);
    }
    return wait;
}

/* Snapshot only the selected tiles, bottom-up, at most 256 KiB. */
static int
send_tiles(struct wlup *v)
{
    int ids[REFINE_MAX_TILES];
    int count = 0;
    int cols;
    int bytes;
    int offset = 0;
    int i;
    uint8_t *data;
    struct stream *s;

    if (next_tiles(v, ids, &count) != 0 || count == 0)
    {
        return 0;
    }
    cols = (v->buffer_width + REFINE_TILE - 1) / REFINE_TILE;
    bytes = 0;
    for (i = 0; i < count; ++i)
    {
        int x = ids[i] % cols * REFINE_TILE;
        int y = ids[i] / cols * REFINE_TILE;

        bytes += MIN(REFINE_TILE, v->buffer_width - x) *
                 MIN(REFINE_TILE, v->buffer_height - y) * 4;
    }
    data = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (data == MAP_FAILED)
    {
        LOG(LOG_LEVEL_ERROR, "wlup: cannot allocate refinement batch");
        return 1;
    }
    make_stream(s);
    init_stream(s, 16 + count * REFINE_COMMAND_BYTES + 12);
    begin_frame(v, s);
    for (i = 0; i < count; ++i)
    {
        int x = ids[i] % cols * REFINE_TILE;
        int y = ids[i] / cols * REFINE_TILE;
        int cx = MIN(REFINE_TILE, v->buffer_width - x);
        int cy = MIN(REFINE_TILE, v->buffer_height - y);
        int row;

        out_uint16_le(s, GFX_CMDID_WIRETOSURFACE_1);
        out_uint16_le(s, 0);
        out_uint32_le(s, REFINE_COMMAND_BYTES);
        out_uint16_le(s, 0); /* single surface */
        out_uint16_le(s, GFX_CODECID_PLANAR);
        out_uint8(s, GFX_PIXEL_FORMAT_XRGB_8888);
        out_uint32_le(s, offset);
        out_uint16_le(s, 0); /* not an AVC rectangle list */
        out_uint16_le(s, x);
        out_uint16_le(s, y);
        out_uint16_le(s, cx);
        out_uint16_le(s, cy);
        for (row = y + cy - 1; row >= y; --row)
        {
            memcpy(data + offset, v->pixels + (row * v->buffer_width + x) * 4,
                   cx * 4);
            offset += cx * 4;
        }
    }
    if (submit_frame(v, s, data, bytes) != 0)
    {
        LOG(LOG_LEVEL_ERROR, "wlup: cannot submit refinement batch");
        return 1;
    }
    for (i = 0; i < count; ++i)
    {
        v->refine.changed[ids[i]] = 0;
        --v->refine.pending;
    }
    v->refine.cursor = ids[count - 1] + 1;
    v->refine.last = v->gfx_sent_time;
    return 0;
}

/******************************************************************************/

/* Sends one monitor's damage as a frame of its own, as xorgxrdp does: the
 * encoder keeps an H.264 stream per monitor. Sets *sent if a frame went
 * out. return error */
static int
send_monitor_frame(struct wlup *v, const struct gfx_monitor *m, int *sent)
{
    short copy_rects[WLUP_MAX_DAMAGE * 4];
    const uint8_t *src;
    struct stream *s;
    int num_d;
    int num_c;
    int start_bytes;
    int w2s_bytes;
    int end_bytes;
    int data_bytes;
    uint8_t *data;
    int i;
    int rv;

    num_d = out_damage_rects(v, NULL, m, 0, NULL);
    num_c = out_damage_rects(v, NULL, m, 1, copy_rects);
    if (num_d < 1 || num_c < 1)
    {
        return 0;
    }

    /* NV12 (or yuv444) of the whole monitor; untouched pages are never
     * allocated */
    data_bytes = v->gfx_yuv444 ? m->width * m->height * 4 :
                 m->width * m->height + m->width * ((m->height + 1) / 2);
    data = (uint8_t *)mmap(NULL, data_bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (data == MAP_FAILED)
    {
        LOG(LOG_LEVEL_ERROR, "wlup: no memory for a %dx%d NV12 frame",
            m->width, m->height);
        return 1;
    }
    src = (const uint8_t *)(v->gfx_shadow != NULL ? v->gfx_shadow : v->pixels);
    src += ((size_t)m->y * v->buffer_width + m->x) * 4;
    for (i = 0; i < num_c; ++i)
    {
        if (v->gfx_yuv444)
        {
            xrgb_to_yuv444_709fr(src, v->buffer_width * 4,
                                 data, m->width * 4,
                                 copy_rects[i * 4], copy_rects[i * 4 + 1],
                                 copy_rects[i * 4 + 2], copy_rects[i * 4 + 3]);
        }
        else
        {
            xrgb_to_nv12_709fr(src, v->buffer_width * 4,
                               data, data + (size_t)m->width * m->height,
                               m->width,
                               copy_rects[i * 4], copy_rects[i * 4 + 1],
                               copy_rects[i * 4 + 2], copy_rects[i * 4 + 3]);
        }
    }

    start_bytes = 8 + 8;
    w2s_bytes = 8 + 9 + 2 + num_d * 8 + 2 + num_c * 8 + 8;
    end_bytes = 8 + 4;
    make_stream(s);
    init_stream(s, start_bytes + w2s_bytes + end_bytes);
    begin_frame(v, s);
    out_uint16_le(s, GFX_CMDID_WIRETOSURFACE_1);
    out_uint16_le(s, 0); /* flags */
    out_uint32_le(s, w2s_bytes);
    out_uint16_le(s, m->index); /* surface id */
    out_uint16_le(s, GFX_CODECID_AVC420);
    out_uint8(s, GFX_PIXEL_FORMAT_XRGB_8888);
    /* flags: the monitor in the top 4 bits, not compressed yet */
    out_uint32_le(s, (uint32_t)(m->index & 0xF) << 28);
    out_uint16_le(s, num_d);
    out_damage_rects(v, s, m, 0, NULL);
    out_uint16_le(s, num_c);
    out_damage_rects(v, s, m, 1, NULL);
    out_uint16_le(s, m->x); /* left */
    out_uint16_le(s, m->y); /* top */
    out_uint16_le(s, m->width);
    out_uint16_le(s, m->height);

    rv = submit_frame(v, s, data, data_bytes);
    if (rv == 0)
    {
        *sent = 1;
        if (can_refine(v) && m->index == 0 && m->x == 0 && m->y == 0 &&
                m->width == v->buffer_width && m->height == v->buffer_height)
        {
            v->refine.last_avc = v->gfx_sent_time;
            remember_tiles(v);
        }
    }
    return rv;
}

/******************************************************************************/
/* Sends the damage collected so far, a frame per monitor it touches.
 * return error */
static int
send_frame(struct wlup *v)
{
    struct gfx_monitor mons[WLUP_MAX_MONITORS];
    int num_mons;
    int sent = 0;
    int first = v->gfx_frame_id == 0;
    int rv = 0;
    int i;

    {
        const short *d = v->gfx_damage;
        int x1 = d[0];
        int y1 = d[1];
        int x2 = d[0] + d[2];
        int y2 = d[1] + d[3];

        for (i = 1; i < v->gfx_num_damage; ++i)
        {
            x1 = MIN(x1, d[i * 4]);
            y1 = MIN(y1, d[i * 4 + 1]);
            x2 = MAX(x2, d[i * 4] + d[i * 4 + 2]);
            y2 = MAX(y2, d[i * 4 + 1] + d[i * 4 + 3]);
        }
        LOG(LOG_LEVEL_DEBUG, "wlup: H.264 update, %d damage rects%s in "
            "%d,%d-%d,%d", v->gfx_num_damage,
            v->gfx_damage_overflow ? " (bounding box)" : "", x1, y1, x2, y2);
    }
    num_mons = get_monitors(v, mons);
    for (i = 0; i < num_mons && rv == 0; ++i)
    {
        rv = send_monitor_frame(v, &mons[i], &sent);
    }
    /* Damage outside every monitor (between them) is dropped too */
    v->gfx_num_damage = 0;
    v->gfx_damage_overflow = 0;
    if (sent && first)
    {
        LOG(LOG_LEVEL_INFO, "wlup: first H.264 frames sent, %d monitor%s",
            num_mons, num_mons == 1 ? "" : "s");
    }
    return rv;
}

/******************************************************************************/
int
wlup_gfx_poll(struct wlup *v)
{
    if (!v->gfx_h264 || !wlup_can_paint(v) ||
            (v->gfx_num_damage == 0 && v->refine.pending == 0))
    {
        return 0;
    }
    if (v->gfx_frame_acked < v->gfx_frame_id)
    {
        unsigned int waited = g_get_elapsed_ms() - v->gfx_sent_time;

        if (waited < WLUP_ACK_TIMEOUT_MS)
        {
            /* The damage goes into the next frame */
            return 0;
        }
        LOG(LOG_LEVEL_INFO, "wlup: no ack for frame %d after %u ms, "
            "sending the next one anyway", v->gfx_frame_id, waited);
        v->gfx_frame_acked = v->gfx_frame_id;
    }
    /* Never put a refinement ahead of new AVC damage. */
    return v->gfx_num_damage ? send_frame(v) : send_tiles(v);
}

/******************************************************************************/
void
wlup_gfx_frame_ack(struct wlup *v, int frame_id)
{
    if (frame_id > v->gfx_frame_acked)
    {
        /* INT_MAX when xrdp has no encoder: every frame is done */
        v->gfx_frame_acked = MIN(frame_id, v->gfx_frame_id);
    }
    wlup_gfx_poll(v);
}

/******************************************************************************/
void
wlup_gfx_reset(struct wlup *v)
{
    memset(&v->refine, 0, sizeof(v->refine));
    v->gfx_frame_acked = v->gfx_frame_id;
    v->gfx_num_damage = 0;
    v->gfx_damage_overflow = 0;
}

/******************************************************************************/
void
wlup_gfx_get_timeout(struct wlup *v, int *timeout)
{
    int left;

    if (!v->gfx_h264 || !wlup_can_paint(v))
    {
        return;
    }
    left = v->gfx_num_damage ? 0 : next_tiles(v, NULL, NULL);
    if (left < 0)
    {
        return;
    }
    if (v->gfx_frame_acked < v->gfx_frame_id)
    {
        unsigned int waited = g_get_elapsed_ms() - v->gfx_sent_time;

        if (waited < WLUP_ACK_TIMEOUT_MS)
        {
            left = MAX(left, (int)(WLUP_ACK_TIMEOUT_MS - waited));
        }
    }
    else if (v->gfx_num_damage)
    {
        /* Ready AVC damage is flushed by the normal poll in this cycle. */
        return;
    }
    if (*timeout < 0 || *timeout > left)
    {
        *timeout = left;
    }
}
