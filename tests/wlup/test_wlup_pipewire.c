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
 * wlup unit tests: cursor metadata on a buffer with stale video
 */

#if defined(HAVE_CONFIG_H)
#include "config_ac.h"
#endif

#include <stddef.h>
#include <pipewire/pipewire.h>

#include "wlup.h"
#include "test_wlup.h"

/* Run the stream callback with up to two buffers and no PipeWire daemon. */
static struct pw_buffer *pending;
static struct pw_buffer *pending_next;
static struct pw_buffer *in_flight;
static int pointers;

static struct pw_buffer *
dequeue_buffer(struct pw_stream *stream)
{
    ck_assert_ptr_null(in_flight);
    in_flight = pending;
    pending = pending_next;
    pending_next = NULL;
    return in_flight;
}

static int
queue_buffer(struct pw_stream *stream, struct pw_buffer *pb)
{
    ck_assert_ptr_nonnull(pb);
    ck_assert_ptr_eq(pb, in_flight);
    in_flight = NULL;
    return 0;
}

#define pw_stream_dequeue_buffer dequeue_buffer
#define pw_stream_queue_buffer queue_buffer
/* No real stream to negotiate buffers with in the test. */
static int
update_params(struct pw_stream *stream, const struct spa_pod **params,
              uint32_t count)
{
    return 0;
}

#define pw_stream_update_params update_params
#include "backends/pipewire/capture.c"
#undef pw_stream_update_params
#undef pw_stream_queue_buffer
#undef pw_stream_dequeue_buffer

/******************************************************************************/
static int
set_pointer(struct wlup *v, int x, int y, char *data, char *mask,
            int bpp, int width, int height)
{
    ck_assert_ptr_nonnull(in_flight);
    ck_assert_int_eq(bpp, 32);
    pointers++;
    return 0;
}

struct cursor_image
{
    struct spa_meta_cursor cursor;
    struct spa_meta_bitmap bitmap;
    uint8_t rgba[4];
};

START_TEST(test_cursor_only_buffer)
{
    struct wlup *v = mock_module_create(64, 48);
    struct wlup_pwc c = {.v = v, .who = "test", .width = 64, .height = 48};
    uint8_t pixels[64 * 48 * 4] = {0};
    struct spa_chunk chunk = {.size = sizeof(pixels), .stride = 64 * 4};
    struct spa_data plane =
    {
        .type = SPA_DATA_MemPtr, .maxsize = sizeof(pixels),
        .data = pixels, .chunk = &chunk
    };
    struct cursor_image image =
    {
        .cursor = {.bitmap_offset = offsetof(struct cursor_image, bitmap)},
        .bitmap = {
            .format = SPA_VIDEO_FORMAT_RGBA, .size = {1, 1},
            .stride = 4, .offset = sizeof(struct spa_meta_bitmap)
        },
        .rgba = {255, 0, 0, 255}
    };
    struct spa_meta_header header = {0};
    struct spa_meta_region damage = {0};
    struct spa_meta metas[3] = {{SPA_META_Cursor, sizeof(image), &image}};
    const struct spa_meta hdr = {SPA_META_Header, sizeof(header), &header};
    const struct spa_meta dmg = {SPA_META_VideoDamage, sizeof(damage), &damage};
    struct spa_buffer buf =
    {
        .n_metas = 1, .n_datas = 1, .metas = metas, .datas = &plane
    };
    struct pw_buffer pb = {.buffer = &buf};

    ck_assert_int_eq(v->mod_connect(v, -1), 0);
    server.frame_marker_rv = 1; /* No frame acknowledgements */
    v->server_set_pointer_large = set_pointer;
    pointers = 0;
    if (_i & 1)
    {
        metas[buf.n_metas++] = hdr;
    }
    if (_i & 2)
    {
        metas[buf.n_metas++] = dmg;
    }

    /* A reused buffer still holds A, while the desktop already shows B. */
    v->need_full_paint = 0;
    v->pixels[0] = 'B';
    pixels[0] = 'A';
    chunk.flags = SPA_CHUNK_FLAG_CORRUPTED;
    image.cursor.id = 1;
    pending = &pb;
    on_process(&c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(pointers, 1);
    ck_assert_int_eq(v->pixels[0], 'B');
    ck_assert_int_eq(server.paints, 0);

    /* A valid picture can carry a new cursor too. */
    pixels[0] = 'C';
    chunk.flags = 0;
    image.cursor.id = 2;
    damage.region.size.width = damage.region.size.height = 1;
    pending = &pb;
    on_process(&c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(pointers, 2);
    ck_assert_int_eq(v->pixels[0], 'C');
    ck_assert_int_eq(server.paints, 1);
    mock_module_destroy(v);
}
END_TEST

/******************************************************************************/
START_TEST(test_wait_for_first_picture)
{
    struct wlup *v = mock_module_create(64, 48);
    struct wlup_pwc c = {.v = v, .who = "test"};
    uint64_t storage[128];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_video_info_raw info =
    {
        .format = SPA_VIDEO_FORMAT_BGRx, .size = {64, 48}
    };
    const struct spa_pod *format =
        spa_format_video_raw_build(&b, SPA_PARAM_Format, &info);
    uint8_t pixels[64 * 48 * 4] = {0};
    struct spa_chunk chunk = {.size = sizeof(pixels), .stride = 64 * 4};
    struct spa_data plane =
    {
        .type = SPA_DATA_MemPtr, .maxsize = sizeof(pixels),
        .data = pixels, .chunk = &chunk
    };
    struct spa_buffer buf = {.n_datas = 1, .datas = &plane};
    struct pw_buffer pb = {.buffer = &buf};

    /* Let the stream allocate its own mapping instead of the mock backend. */
    ck_assert_ptr_null(v->pixels);
    ck_assert_ptr_nonnull(format);
    on_param_changed(&c, SPA_PARAM_Format, format);
    ck_assert_ptr_nonnull(v->pixels);
    chunk.flags = SPA_CHUNK_FLAG_CORRUPTED;
    pixels[0] = 'A';
    pending = &pb;
    on_process(&c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(v->need_full_paint, 1);
    ck_assert_int_eq(server.paints, 0);
    ck_assert_int_eq(v->pixels[0], 0);

    /* A valid black frame must replace even the last pixel. */
    v->pixels[sizeof(pixels) - 1] = 'Z';
    pixels[0] = 0;
    chunk.flags = 0;
    pending = &pb;
    on_process(&c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(v->need_full_paint, 0);
    ck_assert_int_eq(server.paints, 1);
    ck_assert_int_eq(server.last_paint_cx, 64);
    ck_assert_int_eq(server.last_paint_cy, 48);
    ck_assert_int_eq(v->pixels[sizeof(pixels) - 1], 0);

    /* A format withdrawal must invalidate a live mapping and all damage. */
    c.num_held = c.held_box = 1;
    v->gfx_num_damage = v->gfx_damage_overflow = 1;
    on_param_changed(&c, SPA_PARAM_Format, NULL);
    ck_assert_ptr_null(v->pixels);
    ck_assert_int_eq(v->pixels_size, 0);
    ck_assert_int_eq(v->buffer_width, 0);
    ck_assert_int_eq(v->buffer_height, 0);
    ck_assert_int_eq(c.width, 0);
    ck_assert_int_eq(c.height, 0);
    ck_assert_int_eq(c.num_held, 0);
    ck_assert_int_eq(c.held_box, 0);
    ck_assert_int_eq(v->gfx_num_damage, 0);
    ck_assert_int_eq(v->gfx_damage_overflow, 0);
    on_param_changed(&c, SPA_PARAM_Format, format);
    ck_assert_ptr_nonnull(v->pixels);
    ck_assert_int_eq(v->need_full_paint, 1);
    ck_assert_int_eq(wlup_can_paint(v), 0);

    /* Resume owns the repaint if the first picture arrived while hidden. */
    v->mod_suppress_output(v, 1, 0, 0, 0, 0);
    pixels[0] = 'B';
    pending = &pb;
    on_process(&c);
    ck_assert_int_eq(v->pixels[0], 'B');
    ck_assert_int_eq(server.paints, 1);
    v->mod_suppress_output(v, 0, 0, 0, 64, 48);
    ck_assert_int_eq(server.paints, 2);
    v->mod_frame_ack(v, 0, v->bitmap_frame_id);
    chunk.flags = SPA_CHUNK_FLAG_CORRUPTED;
    pixels[0] = 'A';
    pending = &pb;
    on_process(&c);
    ck_assert_int_eq(v->pixels[0], 'B');
    ck_assert_int_eq(server.paints, 2);
    ck_assert_int_eq(c.num_held, 0);

    /* The size property is optional in the SPA parser. A new format
     * without it must not inherit the previous dimensions. */
    info.size.width = info.size.height = 0;
    format = spa_format_video_raw_build(&b, SPA_PARAM_Format, &info);
    ck_assert_ptr_nonnull(format);
    on_param_changed(&c, SPA_PARAM_Format, format);
    ck_assert_ptr_null(v->pixels);
    ck_assert_int_eq(v->need_full_paint, 1);
    mock_module_destroy(v);
}
END_TEST

/*****************************************************************************/
/* Two disjoint 34-row runs used to force a full paint. Also check two
 * queued pictures touching the same or partially overlapping columns.
 * No valid damage metadata, odd right edge and padded source stride. */
START_TEST(test_stacked_runs)
{
    enum { W = 317, H = 2160, STRIDE = W * 4 + 16 };
    static uint8_t pixels[2][H][STRIDE];
    struct wlup *v = mock_module_create(W, H);
    struct wlup_pwc c = {.v = v, .who = "test", .width = W, .height = H};
    struct spa_chunk chunk = {.size = H * STRIDE, .stride = STRIDE};
    struct spa_data planes[2] = {0};
    struct spa_meta_region region = {0};
    struct spa_meta meta = {SPA_META_VideoDamage, sizeof(region), &region};
    struct spa_buffer buf[2] = {0};
    struct pw_buffer pb[2] = {0};
    int i;
    int y;
    int last = _i != 0;

    ck_assert_int_eq(alloc_pixels(v, W, H), 0);
    v->need_full_paint = 0;
    server.frame_marker_rv = 1;
    memset(pixels, 0, sizeof(pixels));
    for (i = 0; i <= last; ++i)
    {
        planes[i].type = SPA_DATA_MemPtr;
        planes[i].data = pixels[i];
        planes[i].maxsize = sizeof(pixels[i]);
        planes[i].chunk = &chunk;
        buf[i].n_metas = buf[i].n_datas = 1;
        buf[i].metas = &meta;
        buf[i].datas = &planes[i];
        pb[i].buffer = &buf[i];
    }
    for (y = 0; y < H; ++y)
    {
        if (_i == 0)
        {
            memset(pixels[0][y], 1, 64 * 4);
        }
        memset(pixels[0][y] + 128 * 4, 2, ((_i == 2 ? 256 : W) - 128) * 4);
        memcpy(pixels[1][y], pixels[0][y], STRIDE);
        if (last)
        {
            int left = _i == 2 ? 192 : 128;

            memset(pixels[1][y] + left * 4, 3, (W - left) * 4);
        }
    }
    pending = &pb[0];
    pending_next = last ? &pb[1] : NULL;
    on_process(&c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(pending_next);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(server.paints, last ? 1 : 2);
    ck_assert_int_eq(server.last_paint_x, 128);
    ck_assert_int_eq(server.last_paint_y, 0);
    ck_assert_int_eq(server.last_paint_cx, W - 128);
    ck_assert_int_eq(server.last_paint_cy, H);
    for (y = 0; y < H; ++y)
    {
        ck_assert_int_eq(memcmp(v->pixels + y * W * 4, pixels[last][y], W * 4), 0);
    }
    /* A new callback starts with an empty map. */
    pending = &pb[last];
    on_process(&c);
    ck_assert_int_eq(server.paints, last ? 1 : 2);
    discard_picture(&c);
    mock_module_destroy(v);
}
END_TEST

/* Queue complete pictures with empty damage hints. All pixels are
 * owned by the caller and checked after on_process() releases them. */
static void
process_pictures(struct wlup_pwc *c, uint8_t *first, uint8_t *second)
{
    struct spa_chunk chunk =
    {
        .size = c->width * c->height * 4,
        .stride = c->width * 4
    };
    struct spa_meta_region region = {0};
    struct spa_meta meta = {SPA_META_VideoDamage, sizeof(region), &region};
    struct spa_data planes[2] = {0};
    struct spa_buffer buf[2] = {0};
    struct pw_buffer pb[2] = {0};
    int i;

    for (i = 0; i < (second == NULL ? 1 : 2); ++i)
    {
        planes[i].type = SPA_DATA_MemPtr;
        planes[i].data = i == 0 ? first : second;
        planes[i].maxsize = chunk.size;
        planes[i].chunk = &chunk;
        buf[i].n_metas = buf[i].n_datas = 1;
        buf[i].metas = &meta;
        buf[i].datas = &planes[i];
        pb[i].buffer = &buf[i];
    }
    pending = &pb[0];
    pending_next = second == NULL ? NULL : &pb[1];
    on_process(c);
    ck_assert_ptr_null(pending);
    ck_assert_ptr_null(pending_next);
    ck_assert_ptr_null(in_flight);
    ck_assert_int_eq(memcmp(c->v->pixels, second == NULL ? first : second,
                            chunk.size), 0);
}

START_TEST(test_gfx_stacked_runs_4k)
{
    enum { W = 3840, H = 2160 };
    const short expected[] = {64, 0, 64, H, W - 128, 0, 128, H};
    struct wlup *v = mock_module_create(W, H);
    struct wlup_pwc c = {.v = v, .who = "test", .width = W, .height = H};
    uint8_t *pixels = g_malloc(W * H * 4, 1);
    int y;

    ck_assert_ptr_nonnull(pixels);
    ck_assert_int_eq(alloc_pixels(v, W, H), 0);
    v->need_full_paint = 0;
    v->gfx_h264 = 1;
    for (y = 0; y < H; ++y)
    {
        memset(pixels + (y * W + 64) * 4, 1, 64 * 4);
        memset(pixels + (y * W + W - 128) * 4, 2, 128 * 4);
    }
    process_pictures(&c, pixels, NULL);
    ck_assert_int_eq(server.paints, 0);
    ck_assert_int_eq(v->gfx_damage_overflow, 0);
    ck_assert_int_eq(v->gfx_num_damage, 2);
    ck_assert_int_eq(memcmp(v->gfx_damage, expected, sizeof(expected)), 0);
    g_free(pixels);
    discard_picture(&c);
    mock_module_destroy(v);
}
END_TEST

START_TEST(test_full_paint_on_run_overflow)
{
    enum { W = 27 * 64, H = 11 * 64, BYTES = W * H * 4 };
    struct wlup *v = mock_module_create(W, H);
    struct wlup_pwc c = {.v = v, .who = "test", .width = W, .height = H};
    uint8_t *first = g_malloc(BYTES, 1);
    uint8_t *second = g_malloc(BYTES, 0);
    int i;

    ck_assert_ptr_nonnull(first);
    ck_assert_ptr_nonnull(second);
    ck_assert_int_eq(alloc_pixels(v, W, H), 0);
    v->need_full_paint = 0;
    server.frame_marker_rv = 1;

    /* 13 x 5 isolated tiles, with a clean margin on all four sides.
     * The final buffer adds tile 65 and replaces the first pixel. */
    for (i = 0; i < 64; ++i)
    {
        int x = (1 + 2 * (i % 13)) * 64;
        int y = (1 + 2 * (i / 13)) * 64;

        first[(y * W + x) * 4] = i + 1;
    }
    memcpy(second, first, BYTES);
    second[(64 * W + 64) * 4] = 127;
    second[((9 * 64 + 63) * W + 25 * 64 + 63) * 4] = 65;
    process_pictures(&c, first, second);
    ck_assert_int_eq(server.paints, 1);
    ck_assert_int_eq(server.last_paint_x, 0);
    ck_assert_int_eq(server.last_paint_y, 0);
    ck_assert_int_eq(server.last_paint_cx, W);
    ck_assert_int_eq(server.last_paint_cy, H);
    ck_assert_int_eq(v->need_full_paint, 0);
    g_free(second);
    g_free(first);
    discard_picture(&c);
    mock_module_destroy(v);
}
END_TEST
START_TEST(test_run_limit)
{
    struct damage_map map = {0};
    short rects[WLUP_MAX_DAMAGE * 4];
    int n = 0;
    int i;

    /* 64 columns, including the last tile. All can still grow down. */
    memset(map.rows, 0xaa, sizeof(map.rows));
    ck_assert_int_eq(collect_damage(&map, 8192, 8192, rects, &n), 0);
    ck_assert_int_eq(n, 64);
    for (i = 0; i < n; ++i)
    {
        ck_assert_int_eq(rects[i * 4], (2 * i + 1) * 64);
        ck_assert_int_eq(rects[i * 4 + 1], 0);
        ck_assert_int_eq(rects[i * 4 + 2], 64);
        ck_assert_int_eq(rects[i * 4 + 3], 8192);
    }

    /* A wider run on the last row cannot extend its predecessor. */
    n = 0;
    map.rows[127][0] |= 1;
    ck_assert_int_eq(collect_damage(&map, 8192, 8192, rects, &n), 1);
    ck_assert_int_eq(n, 64);
}
END_TEST

START_TEST(test_run_gaps)
{
    struct damage_map map = {0};
    const short expected[] =
    {
        0, 0, 128, 64,
        0, 64, 64, 64,
        0, 192, 64, 1
    };
    short rects[WLUP_MAX_DAMAGE * 4];
    int n = 0;

    /* Neither the inside of the L nor the blank row may be painted. */
    map.rows[0][0] = 3;
    map.rows[1][0] = 1;
    map.rows[3][0] = 1;
    ck_assert_int_eq(collect_damage(&map, 128, 193, rects, &n), 0);
    ck_assert_int_eq(n, 3);
    ck_assert_int_eq(memcmp(rects, expected, sizeof(expected)), 0);
}
END_TEST
/******************************************************************************/
Suite *
make_suite_wlup_pipewire(void)
{
    Suite *s = suite_create("wlup PipeWire");
    TCase *tc = tcase_create("with and without header and damage metadata");

    tcase_add_loop_test(tc, test_cursor_only_buffer, 0, 4);
    tcase_add_test(tc, test_wait_for_first_picture);
    tcase_add_loop_test(tc, test_stacked_runs, 0, 3);
    tcase_add_test(tc, test_gfx_stacked_runs_4k);
    tcase_add_test(tc, test_full_paint_on_run_overflow);
    tcase_add_test(tc, test_run_limit);
    tcase_add_test(tc, test_run_gaps);
    suite_add_tcase(s, tc);
    return s;
}
