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

#ifndef _XRDP_EGFX_ORDER_H
#define _XRDP_EGFX_ORDER_H

#include "xrdp_tconfig.h"

/**
 * The codec order for one client, from the capability sets it advertised
 * (in the order it sent them) and gfx.toml's order.
 *
 * A client lists its sets from the least to the most preferred (FreeRDP's
 * /gfx: list puts the codec it wants last). A client without an order of
 * its own sends them in their natural order: 8.0 ... 10.7 ascending, then
 * FreeRDP's FRDP_1 (AV1) and FRDP_2 (AV2). Such a client gets gfx.toml's
 * order, as before.
 *
 * Any other client gets its own order: its sets from the last to the
 * first, each giving the codecs it carries (FRDP_2: AV2, FRDP_1: AV1,
 * 8.1 and 10.x: H.264 when not disabled, and RFX). gfx.toml's order is the
 * set of codecs that may be sent, and it orders the codecs of one set.
 * Sets xrdp does not know (11.x) give none.
 *
 * @param versions the client's capability set versions, as sent
 * @param flags their flags
 * @param count the number of sets
 * @param server gfx.toml's codec order
 * @param order the order for this client (a subset of server)
 * @return 1 when the client's own order was used, 0 for gfx.toml's
 */
int
xrdp_egfx_client_codec_order(const int *versions, const int *flags,
                             int count,
                             const struct xrdp_tconfig_gfx_codec_order *server,
                             struct xrdp_tconfig_gfx_codec_order *order);

#endif
