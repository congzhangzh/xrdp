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

/* Run the stream callback with one buffer and no PipeWire daemon. */
static struct pw_buffer *pending;
static struct pw_buffer *in_flight;
static int pointers;

static struct pw_buffer *
dequeue_buffer(struct pw_stream *stream)
{
    ck_assert_ptr_null(in_flight);
    in_flight = pending;
    pending = NULL;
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

/******************************************************************************/
Suite *
make_suite_wlup_pipewire(void)
{
    Suite *s = suite_create("wlup PipeWire");
    TCase *tc = tcase_create("with and without header and damage metadata");

    tcase_add_loop_test(tc, test_cursor_only_buffer, 0, 4);
    tcase_add_test(tc, test_wait_for_first_picture);
    suite_add_tcase(s, tc);
    return s;
}
