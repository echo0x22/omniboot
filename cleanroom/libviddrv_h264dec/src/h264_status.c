// SPDX-License-Identifier: GPL-2.0-only
/* Command 7 from specs/libviddrv_h264dec_status.md. */
#include "h264dec.h"
#include <hcuapi/avsync.h>
#include <hcuapi/vidmp.h>

_Static_assert(sizeof(struct vdec_decore_status) == 104 &&
	       offsetof(struct vdec_decore_status, frame_last_pts) == 0x30 &&
	       offsetof(struct vdec_decore_status, output_mode) == 0x4c &&
	       offsetof(struct vdec_decore_status, get_pkt_eos) == 0x61,
	       "H.264 player status ABI");

int h264_player_status(const struct h264_player_state *p, struct vdec_decore_status *out)
{
	if (!p)
		return 3;
	if (!out)
		return -1;
	out->decode_status = p->decode_status;
	out->pic_width = p->width;
	out->pic_height = p->height;
	out->sar_width = p->sar_width;
	out->sar_height = p->sar_height;
	out->frame_rate = p->frame_rate;
	out->interlaced_frame = p->interlaced;
	out->top_field_first = !p->bottom_field_first;
	out->first_header_got = (p->flags >> 8) & 1;
	out->first_pic_showed = (p->flags >> 3) & 1;
	out->frames_decoded = p->decoded;
	out->frames_displayed = p->displayed;
	out->frame_last_pts = (uint32_t)avsync_stc_tick_to_ms(AVSYNC_STCID_0,
							     (uint32_t)p->last_pts_ticks);
	out->decode_error = p->decode_error;
	if (p->output_mode == 0)
		out->output_mode = p->dual_output ? 6 : 0;
	else if (p->output_mode == 2)
		out->output_mode = p->dual_output ? 7 : 2;
	out->get_pkt_eos = p->pending_main ? 0 : p->packet_eos;
	return 0;
}
