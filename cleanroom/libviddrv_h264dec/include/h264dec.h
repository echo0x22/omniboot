/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libviddrv_h264dec.md and ITU-T H.264
 *
 * Software side of the hardware H.264 decoder: bit reader (spec 8.2),
 * parameter sets, slice header, POC (ITU-T H.264 8.2.1), activation and
 * the "stream changed" test, scaling-matrix selection, the register words
 * and command-queue record encodings (spec 4-7), frame-buffer sizing (9).
 */
#ifndef CR_H264DEC_H
#define CR_H264DEC_H

#include <stdint.h>
#include <stddef.h>

/* ---- bit reader (spec 8.2) ---- */
struct h264_bs {
	const uint8_t *ring;	/* packet ring */
	uint32_t ring_size;
	uint32_t nal;		/* ring offset of the first byte after the NAL header */
	uint32_t nal_len;	/* bytes from there to the NAL end */
	uint32_t pos;		/* raw bit position (emulation-prevention bytes included) */
	unsigned int zeros;	/* zero counter */
	int64_t last_zero;	/* ring offset of the last counted zero, -1 none */
	int err;		/* a read went past the NAL end */
};

void h264_bs_init(struct h264_bs *b, const uint8_t *ring, uint32_t ring_size,
		  uint32_t nal, uint32_t nal_len);
int h264_bs_u(struct h264_bs *b, unsigned int n, uint32_t *v);
int h264_bs_ue(struct h264_bs *b, uint32_t *v);
int h264_bs_se(struct h264_bs *b, int32_t *v);
int h264_bs_more_data_pps(const struct h264_bs *b);	/* 1 more, 0 none, -1 past end */

/* Iterate whole Annex B packets, starting at cursor 0. A result of 1 gives
 * the NAL header and a reader positioned just after it (also for a bare AUD).
 * Zero means end of packet; a malformed prefix/header returns -1. */
int h264_annexb_next(const uint8_t *packet, uint32_t size, uint32_t *cursor,
		     uint8_t *header, struct h264_bs *b);

/* ---- parameter sets ---- */
#define H264_MAX_SPS	32
#define H264_MAX_PPS	256

struct h264_hrd {
	uint32_t cpb_cnt_minus1, bit_rate_scale, cpb_size_scale;
	uint32_t initial_cpb_removal_delay_length_minus1,
		 cpb_removal_delay_length_minus1, dpb_output_delay_length_minus1,
		 time_offset_length;
};

struct h264_vui {
	uint32_t aspect_ratio_info_present_flag, aspect_ratio_idc;
	uint32_t sar_width, sar_height;
	uint32_t overscan_info_present_flag, overscan_appropriate_flag;
	uint32_t video_signal_type_present_flag, video_format;
	uint32_t video_full_range_flag, colour_description_present_flag;
	uint32_t colour_primaries, transfer_characteristics, matrix_coefficients;
	uint32_t chroma_loc_info_present_flag, chroma_sample_loc_type_top,
		 chroma_sample_loc_type_bottom;
	uint32_t timing_info_present_flag, num_units_in_tick, time_scale,
		 fixed_frame_rate_flag;
	uint32_t nal_hrd_present, vcl_hrd_present, low_delay_hrd_flag;
	struct h264_hrd nal_hrd, vcl_hrd;
	uint32_t pic_struct_present_flag, bitstream_restriction_flag;
	uint32_t motion_vectors_over_pic_boundaries_flag,
		 max_bytes_per_pic_denom, max_bits_per_mb_denom,
		 log2_max_mv_length_horizontal, log2_max_mv_length_vertical,
		 max_num_reorder_frames, max_dec_frame_buffering;
};

struct h264_scaling {
	uint8_t present[12];	/* list present */
	uint8_t use_default[12];
	uint8_t l4[6][16];	/* raster order */
	uint8_t l8[6][64];
};

struct h264_sps {
	uint32_t valid;
	uint32_t profile_idc, constraint_flags, level_idc, id;
	uint32_t chroma_format_idc, separate_colour_plane_flag;
	uint32_t bit_depth_luma_minus8, bit_depth_chroma_minus8;
	uint32_t qpprime_y_zero_transform_bypass_flag;
	uint32_t seq_scaling_matrix_present_flag;
	struct h264_scaling sl;
	uint32_t log2_max_frame_num_minus4, pic_order_cnt_type;
	uint32_t log2_max_pic_order_cnt_lsb_minus4;
	uint32_t delta_pic_order_always_zero_flag;
	int32_t offset_for_non_ref_pic, offset_for_top_to_bottom_field;
	uint32_t num_ref_frames_in_pic_order_cnt_cycle;
	int32_t offset_for_ref_frame[256];
	uint32_t max_num_ref_frames, gaps_in_frame_num_value_allowed_flag;
	uint32_t pic_width_in_mbs_minus1, pic_height_in_map_units_minus1;
	uint32_t frame_mbs_only_flag, mb_adaptive_frame_field_flag;
	uint32_t direct_8x8_inference_flag, frame_cropping_flag;
	uint32_t crop_left, crop_right, crop_top, crop_bottom;
	uint32_t vui_parameters_present_flag;
	struct h264_vui vui;
};

struct h264_pps {
	uint32_t valid;
	uint32_t id, sps_id;
	uint32_t entropy_coding_mode_flag;
	uint32_t bottom_field_pic_order_in_frame_present_flag;
	uint32_t num_slice_groups_minus1;
	uint32_t num_ref_idx_l0_default_active_minus1,
		 num_ref_idx_l1_default_active_minus1;
	uint32_t weighted_pred_flag, weighted_bipred_idc;
	int32_t pic_init_qp_minus26, pic_init_qs_minus26;
	int32_t chroma_qp_index_offset, second_chroma_qp_index_offset;
	uint32_t deblocking_filter_control_present_flag;
	uint32_t constrained_intra_pred_flag, redundant_pic_cnt_present_flag;
	uint32_t transform_8x8_mode_flag, pic_scaling_matrix_present_flag;
	struct h264_scaling sl;
};

/* ---- slice header ---- */
#define H264_MMCO_MAX	33

struct h264_mmco {
	uint32_t op, difference_of_pic_nums_minus1, long_term_pic_num,
		 long_term_frame_idx, max_long_term_frame_idx_plus1;
};

struct h264_rplm {
	uint32_t idc, value;
};

struct h264_slice {
	uint32_t nal_ref_idc, nal_unit_type, idr;
	uint32_t first_mb_in_slice, slice_type, pps_id, colour_plane_id;
	uint32_t frame_num, field_pic_flag, bottom_field_flag, idr_pic_id;
	uint32_t pic_order_cnt_lsb;
	int32_t delta_pic_order_cnt_bottom, delta_pic_order_cnt[2];
	uint32_t redundant_pic_cnt, direct_spatial_mv_pred_flag;
	uint32_t num_ref_idx_active_override_flag;
	uint32_t num_ref_idx_l0_active_minus1, num_ref_idx_l1_active_minus1;
	uint32_t rplm_flag[2], n_rplm[2];
	struct h264_rplm rplm[2][33];
	uint32_t luma_log2_weight_denom, chroma_log2_weight_denom;
	int32_t luma_weight[2][32], luma_offset[2][32];
	int32_t chroma_weight[2][32][2], chroma_offset[2][32][2];
	uint8_t luma_weight_flag[2][32], chroma_weight_flag[2][32];
	uint32_t no_output_of_prior_pics_flag, long_term_reference_flag;
	uint32_t adaptive_ref_pic_marking_mode_flag, n_mmco;
	struct h264_mmco mmco[H264_MMCO_MAX];
	uint32_t has_mmco5;
	uint32_t cabac_init_idc;
	int32_t slice_qp_delta, slice_qs_delta;
	uint32_t sp_for_switch_flag;
	uint32_t disable_deblocking_filter_idc;
	int32_t slice_alpha_c0_offset_div2, slice_beta_offset_div2;
	uint32_t header_bits;	/* raw bit position after the header */
};

enum { H264_P = 0, H264_B = 1, H264_I = 2, H264_SP = 3, H264_SI = 4 };

/* decoder-wide state */
struct h264_dec {
	struct h264_sps sps[H264_MAX_SPS];
	struct h264_pps pps[H264_MAX_PPS];
	struct h264_sps sps_scratch;
	struct h264_pps pps_scratch;
	int active_sps, active_pps;
	uint32_t transform_8x8_mode;		/* copied on PPS activation */
	uint32_t lossless_qpprime, residue_transform;
	/* POC state (ITU-T H.264 8.2.1) */
	int32_t prev_poc_msb, prev_poc_lsb;
	int32_t prev_frame_num_offset, prev_frame_num;
	int32_t prev_ref_has_mmco5, prev_ref_top_poc, prev_ref_bottom_field;
	/* current stream parameters for the "stream changed" test */
	uint32_t cur_profile, cur_level, cur_width, cur_height, cur_dpb_frames,
		 cur_max_frame_num, cur_sar_w, cur_sar_h;
};

void h264_dec_reset(struct h264_dec *d);
int h264_parse_sps(struct h264_dec *d, struct h264_bs *b);
int h264_parse_pps(struct h264_dec *d, struct h264_bs *b);
int h264_parse_slice(struct h264_dec *d, struct h264_bs *b, uint32_t nal_ref_idc,
		     uint32_t nal_unit_type, struct h264_slice *s);
int h264_activate(struct h264_dec *d, uint32_t pps_id);
int h264_stream_changed(const struct h264_dec *d, const struct h264_sps *s);
void h264_stream_adopt(struct h264_dec *d, const struct h264_sps *s);
int h264_sar(const struct h264_sps *s, uint32_t *w, uint32_t *h);
int h264_poc(struct h264_dec *d, const struct h264_slice *s, int32_t *top,
	     int32_t *bottom);
int h264_select_matrices(const struct h264_sps *sps, const struct h264_pps *pps,
			 uint8_t l4[6][16], uint8_t l8[2][64]);

/* ---- hardware words and command-queue records (spec 4-7) ---- */
struct h264_q {
	uint8_t *buf;		/* 8-byte records */
	uint32_t size;		/* bytes */
	uint32_t used;		/* bytes */
	uint32_t refmap_shadow;	/* REF_LIST_MAP carry bits */
	uint32_t override_shadow; /* SHS2 override on the last P slice */
};

int h264_q_write(struct h264_q *q, uint32_t off, uint32_t value);
int h264_q_wait(struct h264_q *q, uint32_t value, uint32_t be);

struct h264_slot_info {
	int in_use;
	uint32_t slot, y, c;
	int32_t top_poc, bottom_poc;
	uint32_t ref_info;
};
int h264_q_slot(struct h264_q *q, const struct h264_slot_info *si);

struct h264_refmap_entry {
	uint32_t l0_slot, l0_field, l1_slot, l1_field;
};
int h264_q_refmap(struct h264_q *q, const struct h264_refmap_entry *e,
		  unsigned int n);
int h264_q_weights(struct h264_q *q, uint32_t pwt1, const uint32_t *entries,
		   unsigned int n, int apply);
uint32_t h264_weight_entry(int exist, uint32_t waddr, int32_t weight,
			   int32_t offset);
int h264_q_scaling(struct h264_q *q, const uint8_t l4[6][16],
		   const uint8_t l8[2][64], int flat);
int h264_q_bitstream(struct h264_q *q, uint32_t offset, uint32_t length,
		     uint32_t end, uint32_t base);

uint32_t h264_reg_sps(const struct h264_sps *s);
uint32_t h264_reg_pps(const struct h264_pps *p, const struct h264_dec *d);
uint32_t h264_reg_shs1(const struct h264_slice *s, uint32_t width_mbs,
		       int first_slice, uint32_t stale_direct);
uint32_t h264_reg_qp(int32_t qp, int32_t cqp, int32_t cqp2);
uint32_t h264_reg_ctrl(uint32_t width, int scaled_copy);

/* Progressive I/P picture queue (spec 5). The DPB supplies all allocated
 * buffers in index order, the current index and resolved list0 indices.
 * The bitstream words describe a VBV window owned until VE completion.
 * Zero both shadows at stream initialization. For a new picture reset used
 * to 0 and retain both shadows. Seed its
 * table only after buffer allocation. Pass first on the first appended slice.
 * Supports native-size progressive 8-bit 4:2:0 I/P, unweighted prediction.
 * Caller owns the enabled VF320 VE exclusively during queue construction. */
struct h264_picture_buffers {
	const struct h264_slot_info *slots;
	unsigned int count, current;
	uint32_t colocated, neighbour;
	int scaled;			/* CTRL bit 8: the secondary scaler copy */
};

struct h264_slice_window {
	uint32_t offset, length, end, base;
};

/* The reader spans one contiguous CAVLC packet. nal points just after the
 * NAL header and pos includes every EPB in its slice header. The caller maps
 * the enclosing 256-byte blocks, including the end padding, for VE access. */
int h264_cavlc_window(const struct h264_bs *b, uint32_t packet_phys,
		      struct h264_slice_window *window);

int h264_q_seed_slots(struct h264_q *q, const struct h264_slot_info *slots,
		      unsigned int count);
int h264_q_slice(struct h264_q *q, const struct h264_dec *d,
		 const struct h264_slice *s, const struct h264_picture_buffers *fb,
		 const uint8_t *list0, unsigned int refs,
		 const struct h264_slice_window *window, int first);

/* ---- frame stores and output order (spec 9; ITU-T H.264 8.2.4, 8.2.5) ----
 * Progressive frames only. begin picks the lowest free buffer that the
 * display does not hold; finish marks references and emits every frame the
 * original's output rule releases, through out(). Each emitted frame gains
 * one display reference that h264_dpb_retire drops. */
#define H264_MAX_FB	19
enum { H264_REF_NONE, H264_REF_SHORT, H264_REF_LONG };

struct h264_frame_mem {
	uint32_t y, c;			/* VE addresses, 512-byte aligned */
};

struct h264_frame {
	uint32_t y, c, slot;
	uint8_t state, ref, output_pending, error, nal_ref;
	uint16_t display;		/* references held by the display */
	uint32_t frame_num, long_term_frame_idx;
	int32_t top_poc, bottom_poc, poc;
	uint64_t pts;
};

struct h264_dpb {
	struct h264_frame f[H264_MAX_FB];
	unsigned int count, size, max_refs;
	uint32_t max_frame_num, max_long_idx_plus1;
	int cur;			/* buffer being decoded, -1 none */
	int32_t expect_poc;		/* next POC released in sequence */
	int expect_valid, poc_odd, show_errors;
	uint32_t decoded;
};

typedef void (*h264_dpb_out_fn)(void *arg, unsigned int idx);

int h264_dpb_setup(struct h264_dpb *p, const struct h264_frame_mem *mem,
		   unsigned int count, unsigned int dpb_size,
		   unsigned int max_refs, uint32_t max_frame_num);
int h264_dpb_begin(struct h264_dpb *p, const struct h264_slice *s,
		   int32_t top, int32_t bottom);
int h264_dpb_list0(const struct h264_dpb *p, const struct h264_slice *s,
		   uint8_t *list0, unsigned int *n);
uint32_t h264_dpb_ref_info(const struct h264_dpb *p, unsigned int idx);
void h264_dpb_slots(const struct h264_dpb *p, struct h264_slot_info *si);
int h264_dpb_finish(struct h264_dpb *p, const struct h264_slice *s, int error,
		    h264_dpb_out_fn out, void *arg);
int h264_dpb_free_buffer(struct h264_dpb *p);	/* begin's choice, or -1 */
int h264_dpb_abort(struct h264_dpb *p);
int h264_dpb_flush(struct h264_dpb *p, h264_dpb_out_fn out, void *arg);
int h264_dpb_retire(struct h264_dpb *p, unsigned int idx);
void h264_dpb_reset(struct h264_dpb *p);

/* ---- VE command-queue engine (spec 3.2, 4.1, 4.3; playback 2.4, 5) ----
 * kick starts one complete queue; the interrupt half latches the result;
 * complete judges it (1 = failed picture, core reset) in task context. */
struct h264_ve {
	uint32_t queue_phys;		/* 256-byte aligned */
	volatile int busy, done;
	volatile uint32_t state, mbs, mba_y;
	uint32_t pic_mbs, height_mbs, kicks, errors;
};

void h264_ve_unmask(void);
void h264_ve_enable(void);
int h264_ve_reset_a(void);
int h264_ve_kick(struct h264_ve *ve, const struct h264_q *q, uint32_t pic_mbs,
		 uint32_t height_mbs);
int h264_ve_isr(struct h264_ve *ve);
/* secondary scaler, written before the queue start of a picture whose
 * queue has CTRL bit 8 set */
void h264_ve_scaler(uint32_t y, uint32_t c, uint32_t width, uint32_t orient);
/* scaler orientation word for ROTATE_TYPE_* / MIRROR_TYPE_* (hcuapi
 * vidmp.h); 0 = no copy needed; ROTATE_TYPE_90/270 are not supported */
uint32_t h264_orientation(uint32_t rotate, uint32_t mirror);
int h264_ve_complete(struct h264_ve *ve);
void h264_ve_timeout(struct h264_ve *ve);
int h264_ve_stop(void);

/* ---- decoder instance (spec 2.2; libviddrv_h264dec_playback.md) ---- */
enum {
	H264_STEP_PROGRESS,	/* call again */
	H264_STEP_IDLE,		/* no complete input record yet */
	H264_STEP_VE,		/* a queue runs: wait for its interrupt */
	H264_STEP_PAUSED,
	H264_STEP_WAIT_DISPLAY,	/* every buffer is on screen or queued */
	H264_STEP_ERROR,
};

#define H264_FLAG_FIRST_SHOWN	(1u << 3)	/* status record 0x24 */
#define H264_FLAG_FIRST_HEADER	(1u << 8)	/* status record 0x20 */

struct h264_pkt {
	int32_t pts;
	uint32_t size, type;
	uint16_t rotate, mirror;	/* header bytes 12, 14 (viddec-boot.md) */
};

/* Services of the framework (libviddrv). read returns len or a negative
 * error; it is called with the 16-byte header, then with header.size.
 * detach runs at release after the hardware is stopped and the pool is
 * freed, before the instance memory goes: the display must stop calling
 * the source by then. */
struct h264_ops {
	int (*read)(void *input, void *dst, size_t len);
	void *input;
	void *ctx;
	void (*detach)(void *ctx);
};

struct h264_create {
	struct h264_ops ops;
	uint32_t frame_rate, quick_mode;
	uint32_t extra_fb, queue_size, vbv_size, nei_size, mem_size;
	/* video_config rotate_enable, rotate_by_cfg, rotate_type, mirror_type */
	uint32_t rotate_enable, rotate_by_cfg, rotate_type, mirror_type;
	unsigned int task_prio, task_stack;
	int no_task;				/* host tests step the worker */
};

/* Pool layout (playback 1.2): VBV, queue, neighbour buffer, then the
 * frame-store area; frame buffers end at the pool end. */
#define H264_COLOC_BELOW_FB	0x78d800u	/* co-located base below frame 0 */

struct h264_player {
	struct h264_dec dec;
	struct h264_dpb dpb;
	struct h264_ve ve;
	struct h264_q q;
	struct h264_ops ops;
	uint8_t *pool;
	uint32_t pool_phys, pool_size, mem_off;
	uint8_t *vbv;
	uint32_t vbv_phys, vbv_size, vbv_head, vbv_keep;
	uint32_t nei_phys, col_phys;
	int vbv_live;
	uint32_t width, height, mbs, frame_rate, extra_fb, quick_mode;
	int fb_ready, seed, irq;
	void *ve_sem, *wake_sem, *ack_sem, *done_sem, *task;
	volatile int exit, paused, display_paused, pause_acked;
	struct h264_pkt pkt;
	int hdr_ok, pkt_open, eos_pending, last_aud;
	uint32_t pkt_off, cursor, pics_counted, pic_slices;
	int pic_open, pic_running;
	struct h264_slice pic_first;
	uint32_t pic_pts;			/* STC ticks, all ones = none */
	/* status (command 7) */
	uint32_t decoded, displayed, decode_error, flags;
	uint32_t last_pts;
	uint8_t packet_eos;
	/* main display queue, the frame on screen and retirements; the
	 * display side runs in the DE interrupt */
	uint8_t dq[H264_MAX_FB];
	volatile unsigned int dq_head, dq_len;
	volatile int showing;
	volatile uint32_t retired;
	/* orientation: the secondary scaler writes a transformed copy of each
	 * picture and the display shows the copy (one copy per frame store) */
	uint32_t rotate_enable, rotate_by_cfg, rotate_type, mirror_type;
	uint32_t pic_orient;
	unsigned int copies;
	uint32_t copy_y[H264_MAX_FB], copy_c[H264_MAX_FB];
	uint8_t copied[H264_MAX_FB];
};

struct h264_player_state;
struct cr_dis_frame;
struct h264_player *h264_player_create(const struct h264_create *c);
int h264_player_extradata(struct h264_player *pl, const void *data, uint32_t size);
int h264_player_step(struct h264_player *pl);
void h264_player_ve_timeout(struct h264_player *pl);
int h264_player_pause(struct h264_player *pl, int pause, int display_pause);
int h264_player_release(struct h264_player *pl);
void h264_player_snapshot(struct h264_player *pl, struct h264_player_state *st);
/* display source callbacks (cr_vdec.h), from the DE interrupt */
int h264_player_request(void *pl, struct cr_dis_frame *f);
int h264_player_frame_release(void *pl, uint32_t index);
#ifdef CR_HOST_TEST
void h264_player_irq(struct h264_player *pl);
#endif

/* frame-buffer geometry (spec 9) */
uint32_t h264_fb_y_size(uint32_t w, uint32_t h);
uint32_t h264_fb_c_size(uint32_t w, uint32_t h);
uint32_t h264_colocated_size(uint32_t w, uint32_t h, int direct_8x8);
uint32_t h264_fb_count(uint32_t dpb, uint32_t extra, uint32_t w, uint32_t h);

/* Snapshot of the player fields observed by command 7. The caller takes
 * the snapshot under its frame-manager lock. Only main queue occupancy
 * participates in EOS. The status record itself belongs to the caller. */
struct h264_player_state {
	uint32_t decode_status, width, height, sar_width, sar_height, frame_rate;
	int32_t interlaced, bottom_field_first;
	uint32_t flags, decoded, displayed, decode_error;
	uint64_t last_pts_ticks;
	uint32_t output_mode, dual_output, pending_main;
	uint8_t packet_eos;
};
struct vdec_decore_status;
int h264_player_status(const struct h264_player_state *p, struct vdec_decore_status *out);

/* plugin interface (spec 2) */
int h264_decore(void *handle, int cmd, void *p1, void *p2);
void viddec_h264_attach(void);

#endif /* CR_H264DEC_H */
