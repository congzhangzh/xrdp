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
 * Tests for the GFX codec order of one client (xrdp_egfx_order.c)
 */

#if defined(HAVE_CONFIG_H)
#include "config_ac.h"
#endif

#include "xrdp_egfx.h"
#include "xrdp_egfx_order.h"
#include "test_xrdp.h"

#define AVC_ON 0
#define AVC_OFF XR_RDPGFX_CAPS_FLAG_AVC_DISABLED
/* a version xrdp does not know: HEVC's 11.x */
#define CAPVERSION_111 0x000B0100

/* the Microsoft sets a FreeRDP client sends, ascending */
static const int classic[] =
{
    XR_RDPGFX_CAPVERSION_8, XR_RDPGFX_CAPVERSION_81,
    XR_RDPGFX_CAPVERSION_10, XR_RDPGFX_CAPVERSION_101,
    XR_RDPGFX_CAPVERSION_102, XR_RDPGFX_CAPVERSION_103,
    XR_RDPGFX_CAPVERSION_104, XR_RDPGFX_CAPVERSION_105,
    XR_RDPGFX_CAPVERSION_106, XR_RDPGFX_CAPVERSION_107
};
#define CLASSIC_COUNT ((int)(sizeof(classic) / sizeof(classic[0])))

/* gfx.toml's orders: the kit's until now, and AV1 first */
static const struct xrdp_tconfig_gfx_codec_order av2_first =
{
    { XTC_AV2, XTC_AV1, XTC_H264, XTC_RFX }, 4
};
static const struct xrdp_tconfig_gfx_codec_order av1_first =
{
    { XTC_AV1, XTC_AV2, XTC_H264, XTC_RFX }, 4
};

struct client
{
    int versions[16];
    int flags[16];
    int count;
};

static void
add(struct client *c, int version, int flags)
{
    c->versions[c->count] = version;
    c->flags[c->count] = flags;
    c->count++;
}

static void
add_classic(struct client *c, int avc_flags)
{
    int index;

    for (index = 0; index < CLASSIC_COUNT; index++)
    {
        int flags = avc_flags;

        if (classic[index] == XR_RDPGFX_CAPVERSION_81)
        {
            flags = (avc_flags == AVC_ON) ?
                    XR_RDPGFX_CAPS_FLAG_AVC420_ENABLED : 0;
        }
        add(c, classic[index], flags);
    }
}

static void
expect(const struct client *c,
       const struct xrdp_tconfig_gfx_codec_order *server,
       int own, int count, const enum xrdp_tconfig_codecs *codecs)
{
    struct xrdp_tconfig_gfx_codec_order order;
    int index;

    ck_assert_int_eq(xrdp_egfx_client_codec_order(c->versions, c->flags,
                     c->count, server, &order), own);
    ck_assert_int_eq(order.codec_count, count);
    for (index = 0; index < count; index++)
    {
        ck_assert_int_eq(order.codecs[index], codecs[index]);
    }
}

/******************************************************************************/
/* An old FreeRDP 3 client: no order of its own, the natural order */
START_TEST(test_natural_order_takes_gfx_toml)
{
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_ON);
    expect(&c, &av2_first, 0, 4, av2_first.codecs);
    expect(&c, &av1_first, 0, 4, av1_first.codecs);
}
END_TEST

/* mstsc: the Microsoft sets only, ascending */
START_TEST(test_microsoft_client_takes_gfx_toml)
{
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_ON);
    expect(&c, &av2_first, 0, 4, av2_first.codecs);
}
END_TEST

/* The kit's default client (HEVC, AV1, AV2): the sets with no codec of
 * their own, FRDP_2, FRDP_1, 11.x last. xrdp has no HEVC: AV1. */
START_TEST(test_default_kit_client_gets_av1)
{
    const enum xrdp_tconfig_codecs want[] =
    {
        XTC_AV1, XTC_AV2, XTC_H264, XTC_RFX
    };
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_ON);
    add(&c, CAPVERSION_111, AVC_ON);
    expect(&c, &av2_first, 1, 4, want);
    expect(&c, &av1_first, 1, 4, want);
}
END_TEST

/* /gfx:AV2 alone: no FRDP_1, FRDP_2 last, which is the natural order:
 * gfx.toml's order, and AV1 has no set, so AV2 is the first match
 * (xrdp_mm checks that a codec has a set) */
START_TEST(test_av2_alone_is_natural)
{
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_OFF);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_OFF);
    expect(&c, &av1_first, 0, 4, av1_first.codecs);
}
END_TEST

/* /gfx:AV2,AV1 sends FRDP_1 then FRDP_2: the natural order too, so it
 * cannot be told from a client without an order: gfx.toml decides. With
 * AV1 first there, it gets AV1. /gfx:AV2 alone is the way to AV2. */
START_TEST(test_av2_then_av1_cannot_be_told_from_natural)
{
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_OFF);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_OFF);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_OFF);
    expect(&c, &av1_first, 0, 4, av1_first.codecs);
}
END_TEST

/* /gfx:AV1,AV2: FRDP_2 before FRDP_1, AV1 first even with AV2 first in
 * gfx.toml */
START_TEST(test_av1_then_av2)
{
    const enum xrdp_tconfig_codecs want[] = { XTC_AV1, XTC_AV2, XTC_RFX };
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_OFF);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_OFF);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_OFF);
    expect(&c, &av2_first, 1, 3, want);
}
END_TEST

/* /gfx:AVC420,AV1: the Microsoft sets last, H.264 before RFX (gfx.toml's
 * order within one set), AV1 after them */
START_TEST(test_h264_then_av1)
{
    const enum xrdp_tconfig_codecs want[] = { XTC_H264, XTC_RFX, XTC_AV1 };
    struct client c = { { 0 }, { 0 }, 0 };
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_ON);
    add_classic(&c, AVC_ON);
    expect(&c, &av2_first, 1, 3, want);
}
END_TEST

/* AVC disabled in the Microsoft sets: RFX only from them */
START_TEST(test_avc_disabled_gives_rfx)
{
    const enum xrdp_tconfig_codecs want[] = { XTC_RFX, XTC_AV1 };
    struct client c = { { 0 }, { 0 }, 0 };
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_OFF);
    add_classic(&c, AVC_OFF);
    expect(&c, &av2_first, 1, 2, want);
}
END_TEST

/* A codec gfx.toml does not list is never in the order */
START_TEST(test_gfx_toml_is_the_allowed_set)
{
    const struct xrdp_tconfig_gfx_codec_order no_av1 =
    {
        { XTC_AV2, XTC_H264, XTC_RFX }, 3
    };
    const enum xrdp_tconfig_codecs want[] = { XTC_AV2, XTC_H264, XTC_RFX };
    struct client c = { { 0 }, { 0 }, 0 };
    add_classic(&c, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_2, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1, AVC_ON);
    expect(&c, &no_av1, 1, 3, want);
}
END_TEST

/* No sets, or only unknown ones in the client's order: an empty order */
START_TEST(test_only_unknown_sets)
{
    struct client c = { { 0 }, { 0 }, 0 };
    add(&c, CAPVERSION_111, AVC_ON);
    add(&c, XR_RDPGFX_CAPVERSION_FRDP_1 + 7, AVC_ON); /* not a set */
    expect(&c, &av2_first, 1, 0, NULL);
    c.count = 0;
    expect(&c, &av2_first, 0, 4, av2_first.codecs);
}
END_TEST

/******************************************************************************/
Suite *
make_suite_egfx_client_codec_order(void)
{
    Suite *s;
    TCase *tc;

    s = suite_create("test_xrdp_egfx_client_codec_order");
    tc = tcase_create("xrdp_egfx_client_codec_order");
    tcase_add_test(tc, test_natural_order_takes_gfx_toml);
    tcase_add_test(tc, test_microsoft_client_takes_gfx_toml);
    tcase_add_test(tc, test_default_kit_client_gets_av1);
    tcase_add_test(tc, test_av2_alone_is_natural);
    tcase_add_test(tc, test_av2_then_av1_cannot_be_told_from_natural);
    tcase_add_test(tc, test_av1_then_av2);
    tcase_add_test(tc, test_h264_then_av1);
    tcase_add_test(tc, test_avc_disabled_gives_rfx);
    tcase_add_test(tc, test_gfx_toml_is_the_allowed_set);
    tcase_add_test(tc, test_only_unknown_sets);
    suite_add_tcase(s, tc);
    return s;
}
