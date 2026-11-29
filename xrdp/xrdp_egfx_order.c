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
 * The order in which GFX codecs are tried for one client
 */

#if defined(HAVE_CONFIG_H)
#include <config_ac.h>
#endif

#include "xrdp_egfx.h"
#include "xrdp_egfx_order.h"

#define MAX_SET_CODECS 2

/*****************************************************************************/
/* Where a set stands in the natural order: the Microsoft versions
 * ascending, then FreeRDP's FRDP_1 and FRDP_2 (whose numbers are lower) */
static unsigned int
natural_key(int version)
{
    switch (version)
    {
        case XR_RDPGFX_CAPVERSION_FRDP_1:
            return 0xFFFF0001u;
        case XR_RDPGFX_CAPVERSION_FRDP_2:
            return 0xFFFF0002u;
        default:
            return (unsigned int)version;
    }
}

/*****************************************************************************/
/* The codecs a set carries; returns how many */
static int
set_codecs(int version, int flags, enum xrdp_tconfig_codecs *codecs)
{
    switch (version)
    {
        case XR_RDPGFX_CAPVERSION_FRDP_2:
            codecs[0] = XTC_AV2;
            return 1;
        case XR_RDPGFX_CAPVERSION_FRDP_1:
            codecs[0] = XTC_AV1;
            return 1;
        case XR_RDPGFX_CAPVERSION_8: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_101:
            codecs[0] = XTC_RFX;
            return 1;
        case XR_RDPGFX_CAPVERSION_81:
            if (flags & XR_RDPGFX_CAPS_FLAG_AVC420_ENABLED)
            {
                codecs[0] = XTC_H264;
                codecs[1] = XTC_RFX;
                return 2;
            }
            codecs[0] = XTC_RFX;
            return 1;
        case XR_RDPGFX_CAPVERSION_10: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_102: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_103: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_104: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_105: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_106: /* FALLTHROUGH */
        case XR_RDPGFX_CAPVERSION_107:
            if (!(flags & XR_RDPGFX_CAPS_FLAG_AVC_DISABLED))
            {
                codecs[0] = XTC_H264;
                codecs[1] = XTC_RFX;
                return 2;
            }
            codecs[0] = XTC_RFX;
            return 1;
        default:
            return 0;
    }
}

/*****************************************************************************/
static int
has_codec(const struct xrdp_tconfig_gfx_codec_order *order,
          enum xrdp_tconfig_codecs codec)
{
    int index;

    for (index = 0; index < order->codec_count; index++)
    {
        if (order->codecs[index] == codec)
        {
            return 1;
        }
    }
    return 0;
}

/*****************************************************************************/
int
xrdp_egfx_client_codec_order(const int *versions, const int *flags,
                             int count,
                             const struct xrdp_tconfig_gfx_codec_order *server,
                             struct xrdp_tconfig_gfx_codec_order *order)
{
    enum xrdp_tconfig_codecs codecs[MAX_SET_CODECS];
    const int max = (int)(sizeof(order->codecs) / sizeof(order->codecs[0]));
    int natural = 1;
    int index;
    int jndex;
    int found;

    for (index = 1; index < count; index++)
    {
        if (natural_key(versions[index - 1]) > natural_key(versions[index]))
        {
            natural = 0;
            break;
        }
    }
    if (natural)
    {
        *order = *server;
        return 0;
    }

    order->codec_count = 0;
    /* the client's most preferred set is its last */
    for (index = count - 1; index >= 0; index--)
    {
        found = set_codecs(versions[index], flags[index], codecs);
        /* the codecs of one set in gfx.toml's order, only those it lists */
        for (jndex = 0; jndex < server->codec_count; jndex++)
        {
            enum xrdp_tconfig_codecs codec = server->codecs[jndex];
            int k;
            int in_set = 0;

            for (k = 0; k < found; k++)
            {
                if (codecs[k] == codec)
                {
                    in_set = 1;
                }
            }
            if (in_set && !has_codec(order, codec) &&
                    order->codec_count < max)
            {
                order->codecs[order->codec_count++] = codec;
            }
        }
    }
    return 1;
}
