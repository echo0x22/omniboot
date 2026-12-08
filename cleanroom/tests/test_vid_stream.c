// SPDX-License-Identifier: GPL-2.0-only
/* Public loader requests through the registered fops, with an independently
 * scheduled consumer and controlled decoder status. No hardware services. */
#include "vid_stream.h"
#include "vid_dev.h"
#undef printf
#include "harness/test.h"
#include "viddec_vectors.h"
#include "h264dec.h"

static struct {
	struct vid_input *input;
	const void *extra;
	const void *expected_extra;
	size_t extra_len;
	int init, starts, pauses, releases, init_error, control_error, status_error;
	int initial_pause_error;
	vdec_rls_param_t how;
	struct cr_vid_status status;
} decoder;

static int output_init(const struct video_config *cfg, const void *data,
		       struct vid_input *input, void **ctx)
{
	if (decoder.init_error)
		return decoder.init_error;
	CHECK_EQ(cfg->extradata_size, decoder.extra_len);
	if (decoder.extra_len) {
		CHECK(data && data != cfg->extra_data && data != decoder.expected_extra);
		CHECK(!memcmp(data, decoder.expected_extra, decoder.extra_len));
	} else CHECK(data == NULL);
	decoder.init++;
	decoder.input = input;
	decoder.extra = data;
	decoder.status = (struct cr_vid_status){0};
	*ctx = &decoder;
	return decoder.initial_pause_error;
}

static int output_running(void *ctx, bool run)
{
	CHECK(ctx == &decoder);
	if (decoder.control_error < 0)
		return decoder.control_error;
	if (run)
		decoder.starts++;
	else
		decoder.pauses++;
	return decoder.control_error;
}

static int output_status(void *ctx, struct cr_vid_status *status)
{
	CHECK(ctx == &decoder);
	*status = decoder.status;
	return decoder.status_error;
}

static void output_release(void *ctx, const vdec_rls_param_t *how)
{
	CHECK(ctx == &decoder);
	if (decoder.extra_len)
		CHECK(!memcmp(decoder.extra, decoder.expected_extra, decoder.extra_len));
	decoder.input = NULL;
	decoder.extra = NULL;
	decoder.releases++;
	CHECK(how != NULL);
	decoder.how = *how;
}

static const struct cr_vid_output output = {
	.init = output_init, .running = output_running, .status = output_status,
	.release = output_release,
};

#define WRITE(p, n) ops->write(fd, (const char *)(p), (n))
#define IO(req, p) ops->ioctl(fd, req, (unsigned long)(p))

static void raw_config(struct video_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->codec_id = HC_AVCODEC_ID_H264;
	cfg->decode_mode = VDEC_WORK_MODE_KSHM;
	cfg->rotate_enable = 1;
	cfg->frame_rate = 25000;
	cfg->pic_width = 1280;
	cfg->pic_height = 720;
	cfg->pixel_aspect_x = cfg->pixel_aspect_y = 1;
	cfg->quick_mode = 3;
	cfg->kshm_size = 0x200000;
}

static void read_record(const void *expected, size_t len)
{
	uint8_t data[sizeof(raw_clip)];
	CHECK(len <= sizeof(data));
	if (len <= sizeof(data)) {
		memset(data, 0x5a, len);
		CHECK_EQ(vid_input_read(decoder.input, data, len), len);
		CHECK(!memcmp(expected, data, len));
	}
}

/* Exercise the software path from the loader FIFO to VE records using two
 * modeled surfaces, register file, and a synchronous test consumer.
 * Each call owns its packet bytes until its register checks are complete. */
static void check_clip_packet(struct h264_dec *d, struct h264_q *q,
			      unsigned int packet, const uint8_t *bytes, size_t len)
{
	static const uint8_t types[][4] = {{9, 7, 8, 5}, {9, 1}, {9}};
	struct h264_slot_info slots[] = {
		{1, 0, 0x01000000, 0x010e6000, 0, 0, 0},
		{1, 1, 0x01200000, 0x012e6000, 2, 2, 0},
	};
	struct h264_picture_buffers fb = {slots, 2, packet, 0x02200000, 0x02300000, 0};
	struct h264_slice_window w;
	struct h264_bs b;
	uint32_t cursor = 0;
	unsigned int n = 0, slices = 0;
	uint8_t header, list0[] = {0};
	int rc;

	q->used = 0;
	while ((rc = h264_annexb_next(bytes, len, &cursor, &header, &b)) == 1) {
		uint8_t type = header & 31;
		CHECK(n < 4 && types[packet][n] == type);
		n++;
		if (type == 9) {
			if (packet == 2)
				CHECK_EQ(b.nal_len, 0); /* release caller's bare AUD */
		} else if (type == 7) {
			CHECK_EQ(h264_parse_sps(d, &b), 0);
		} else if (type == 8) {
			CHECK_EQ(h264_parse_pps(d, &b), 0);
		} else if (type == 1 || type == 5) {
			struct h264_slice sl;
			int32_t top, bottom;
			uint32_t phys = (packet + 1) * 0x100000;
			if (h264_parse_slice(d, &b, header >> 5, type, &sl)) {
				CHECK(0 && "fixture slice header");
				return;
			}
			CHECK_EQ(sl.slice_type, packet ? H264_P : H264_I);
			CHECK_EQ(sl.frame_num, packet);
			CHECK_EQ(sl.header_bits, packet ? 27 : 28);
			CHECK_EQ(h264_activate(d, sl.pps_id), 0);
			CHECK_EQ(h264_poc(d, &sl, &top, &bottom), 0);
			CHECK_EQ(top, packet * 2);
			CHECK_EQ(bottom, top);
			if (h264_cavlc_window(&b, phys, &w)) {
				CHECK(0 && "fixture slice window");
				return;
			}
			CHECK_EQ(w.offset, packet ? 107 : 412);
			CHECK_EQ(w.length, packet ? 23 : 21794);
			CHECK_EQ(w.base, 0x70000000 | phys);
			CHECK_EQ(w.end, phys + (packet ? 0 : 0xa00));
			CHECK_EQ(h264_q_slice(q, d, &sl, &fb, list0, packet, &w, 1), 0);
			/* Verify emitted offset, length, end and base at the
			 * register positions immediately before START and waits. */
			if (q->used >= 64) {
				const uint32_t expected[] = {w.offset, w.length, w.end, w.base};
				for (unsigned int j = 0; j < 4; j++) {
					const uint8_t *r = q->buf + q->used - 64 + 8*j;
					uint32_t word = r[0] | (uint32_t)r[1] << 8 |
						(uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
					CHECK_EQ(word, expected[j]);
				}
			}
			slices++;
		}
	}
	CHECK_EQ(rc, 0);
	CHECK_EQ(n, packet == 0 ? 4 : packet == 1 ? 2 : 1);
	CHECK_EQ(slices, packet < 2);
	CHECK_EQ(q->used, packet == 0 ? 32*8 : packet == 1 ? 43*8 : 0);
}

static void play_twice(const struct file_operations *ops, struct file *fd)
{
	static const size_t sizes[] = {2776, 17, 5};
	uint8_t source[sizeof(raw_clip)], h[16], tail[sizeof(raw_tail)];
	static struct h264_dec dec;
	uint8_t data[sizeof(raw_clip)], records[512];
	struct h264_q q = {.buf = records, .size = sizeof(records)};

	h264_dec_reset(&dec);

	for (int play = 0; play < 2; play++) {
		memcpy(source, raw_clip, sizeof(source));
		memcpy(tail, raw_tail, sizeof(tail));
		size_t offset = 0;
		for (size_t i = 0; i < 3; i++) {
			memcpy(h, raw_headers + 16*i, 16);
			CHECK_EQ(WRITE(h, sizeof(h)), 16);
			memset(h, 0xa5, sizeof(h));
			CHECK_EQ(WRITE(i == 2 ? tail : source + offset, sizes[i]), sizes[i]);
			offset += sizes[i];
		}
		memset(source, 0xa5, sizeof(source));
		memset(tail, 0xa5, sizeof(tail));
		offset = 0;
		for (size_t i = 0; i < 3; i++) {
			read_record(raw_headers + 16*i, 16);
			CHECK_EQ(vid_input_read(decoder.input, data, sizes[i]), sizes[i]);
			CHECK(!memcmp(data, i == 2 ? raw_tail : raw_clip + offset, sizes[i]));
			check_clip_packet(&dec, &q, i, data, sizes[i]);
			offset += sizes[i];
		}
	}
	CHECK_EQ(decoder.init, 1);
}

static void eos_poll(const struct file_operations *ops, struct file *fd, int rc, int value)
{
	int done = 17;
	CHECK_EQ(IO(VIDDEC_CHECK_EOS, &done), rc);
	CHECK_EQ(done, value);
}

static void eos(const struct file_operations *ops, struct file *fd)
{
	eos_poll(ops, fd, 0, 0);
	CHECK_EQ(WRITE(eos_header, 16), 16);
	decoder.status = (struct cr_vid_status){ .eos_drained = true, .first_shown = true };
	eos_poll(ops, fd, 0, 0); /* queued, consumer has not reached EOS */
	read_record(eos_header, 16);
	decoder.status.eos_drained = false;
	eos_poll(ops, fd, 0, 0); /* output still pending */
	decoder.status.eos_drained = true;
	decoder.status_error = -EIO;
	eos_poll(ops, fd, -EIO, 0);
	decoder.status_error = 0;
	eos_poll(ops, fd, 0, 1);
	CHECK_EQ(WRITE(raw_headers, 16), -EINVAL);
}

static void pressure(const struct file_operations *ops, struct file *fd)
{
	AvPktHd h20 = {.pts = 0, .dur = 40, .size = 20};
	AvPktHd h33 = {.pts = 40, .dur = 40, .size = 33};
	uint8_t body[33], scratch[33];
	for (size_t i = 0; i < sizeof(body); i++)
		body[i] = i;
	CHECK_EQ(WRITE(&h20, 16), 16);
	CHECK_EQ(WRITE(body, 20), 20);
	CHECK_EQ(WRITE(&h33, 16), 16);
	CHECK_EQ(WRITE(body, 33), -EAGAIN);
	CHECK_EQ(vid_input_read(decoder.input, scratch, 20), -EINVAL);
	read_record(&h20, 16);
	read_record(body, 20);
	read_record(&h33, 16);
	CHECK_EQ(vid_input_read(decoder.input, scratch, 33), -EAGAIN);
	CHECK_EQ(WRITE(body, 33), 33);
	read_record(body, 33);
	CHECK_EQ(vid_input_read(decoder.input, scratch, 16), -EAGAIN);

	/* Wrap early into a 64-byte head gap while an unread header remains. */
	CHECK_EQ(WRITE(&h20, 16), 16);
	CHECK_EQ(WRITE(body, 20), 20);
	CHECK_EQ(WRITE(&h33, 16), 16);
	read_record(&h20, 16);
	read_record(body, 20);
	CHECK_EQ(WRITE(body, 33), 33);
	CHECK_EQ(WRITE(&h20, 16), -EAGAIN);
	read_record(&h33, 16);
	CHECK_EQ(WRITE(&h20, 16), 16);
	read_record(body, 33);
	read_record(&h20, 16);
	CHECK_EQ(WRITE(body, 20), 20);
	read_record(body, 20);
}

static void extras(const struct file_operations *ops, struct file *fd, struct video_config *cfg)
{
	uint8_t pattern[513], caller[513];
	const uint8_t small[] = {1, 0x64, 0, 0x1f};
	AvPktHd h = { .size = 513, .flag = AV_PACKET_EXTRA_DATA };
	vdec_rls_param_t fallback = {.closevp = true};
	struct file other = {0};

	for (size_t i = 0; i < sizeof(pattern); i++)
		pattern[i] = 11 + 37*i;
	memcpy(caller, pattern, sizeof(pattern));
	CHECK_EQ(WRITE(&h, sizeof(h)), 16);
	CHECK_EQ(IO(VIDDEC_INIT, cfg), -EBUSY);
	CHECK_EQ(WRITE(caller, 17), -EINVAL);
	CHECK_EQ(WRITE(caller, sizeof(caller)), 513);
	memset(caller, 0xa5, sizeof(caller));
	cfg->extradata_mode = 1;
	cfg->extradata_size = 512;
	CHECK_EQ(IO(VIDDEC_INIT, cfg), -EINVAL);
	cfg->extradata_size = 513;
	CHECK_EQ(ops->open(&other), 0);
	CHECK_EQ(ops->ioctl(&other, VIDDEC_INIT, (unsigned long)cfg), -EINVAL);
	CHECK_EQ(ops->close(&other), 0);
	decoder.init_error = -ENOMEM;
	CHECK_EQ(IO(VIDDEC_INIT, cfg), -ENOMEM);
	decoder.init_error = 0;
	decoder.expected_extra = pattern;
	decoder.extra_len = 513;
	CHECK_EQ(IO(VIDDEC_INIT, cfg), 0);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	h = (AvPktHd){.pts = 120, .dur = 40, .size = 513};
	AvPktHd saved = h;
	CHECK_EQ(WRITE(&h, 16), 16);
	memset(&h, 0xa5, sizeof(h));
	memcpy(caller, pattern, sizeof(caller));
	CHECK_EQ(WRITE(caller, 513), 513);
	memset(caller, 0xa5, sizeof(caller));
	read_record(&saved, 16);
	read_record(pattern, 513);
	CHECK_EQ(IO(VIDDEC_RLS, &fallback), 0);
	CHECK(decoder.how.closevp && !decoder.how.fillblack);
	cfg->extradata_mode = 0;
	CHECK_EQ(IO(VIDDEC_INIT, cfg), -EINVAL); /* 513 exceeds inline capacity */
	cfg->extradata_size = sizeof(small);
	memcpy(cfg->extra_data, small, sizeof(small));
	decoder.expected_extra = small;
	decoder.extra_len = sizeof(small);
	CHECK_EQ(IO(VIDDEC_INIT, cfg), 0);
	memset(cfg->extra_data, 0xa5, sizeof(cfg->extra_data));
	CHECK_EQ(ops->close(fd), 0); /* callback checks retained copy during release */
	CHECK(decoder.how.closevp && !decoder.how.fillblack);
	CHECK_EQ(ops->open(fd), 0);
	cfg->extradata_size = sizeof(cfg->extra_data);
	memcpy(cfg->extra_data, pattern, sizeof(cfg->extra_data));
	decoder.expected_extra = pattern;
	decoder.extra_len = sizeof(cfg->extra_data);
	CHECK_EQ(IO(VIDDEC_INIT, cfg), 0);
	memset(cfg->extra_data, 0xa5, sizeof(cfg->extra_data));
	vdec_rls_param_t stock = {0};
	CHECK_EQ(IO(VIDDEC_RLS, &stock), 0);
	CHECK(!decoder.how.closevp && !decoder.how.fillblack);
	CHECK_EQ(ops->close(fd), 0);
	decoder.extra_len = 0;
	decoder.expected_extra = NULL;
}

void test_vid_session(const struct file_operations *ops, const struct video_config *raw);

void test_vid_stream(const struct file_operations *ops)
{
	struct file file = { .inode_priv = &output };
	struct file *fd = &file;
	struct video_config cfg;
	vdec_rls_param_t cut = {.closevp = true, .fillblack = true};
	AvPktHd pointer = {.size = 4, .flag = AV_PACKET_ES_DATA_POINTER};
	uint8_t scratch[16];

	raw_config(&cfg);
	test_vid_session(ops, &cfg);
#if UINTPTR_MAX == UINT32_MAX
	CHECK_EQ(sizeof(cfg), sizeof(raw_cfg_o32));
	CHECK(!memcmp(&cfg, raw_cfg_o32, sizeof(cfg)));
#endif
	CHECK_EQ(ops->open(fd), 0);
	CHECK_EQ(viddec_driver_exit(), -EBUSY);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(IO(VIDDEC_INIT, 0), -EINVAL);
	CHECK_EQ(WRITE(raw_headers, 16), -EINVAL);
	eos_poll(ops, fd, -EINVAL, 0);
	/* a codec without a plugin: the original prints "codec type N not
	 * support" and returns -135 (black-box run, 28 Nov; the loader's
	 * container path reaches it with the factory MPEG-2 logo) */
	cfg.codec_id = HC_AVCODEC_ID_MJPEG;
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), -135);
	cfg.codec_id = HC_AVCODEC_ID_MPEG2VIDEO;
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), -135);
	cfg.codec_id = HC_AVCODEC_ID_H264;
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), 0);
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), -EBUSY);
	decoder.control_error = -EIO;
	CHECK_EQ(IO(VIDDEC_START, 0), -EIO);
	CHECK_EQ(WRITE(raw_headers, 16), -EINVAL);
	decoder.control_error = 0;
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(IO(VIDDEC_PAUSE, 0), 0);
	CHECK_EQ(WRITE(raw_headers, 16), -EINVAL);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(decoder.starts, 2);
	CHECK_EQ(decoder.pauses, 1);
	CHECK_EQ(WRITE(&pointer, 16), -ENOTSUP);
	AvPktHd bad = {.size = 1, .flag = AV_PACKET_EOS};
	CHECK_EQ(WRITE(&bad, 16), -EINVAL);
	bad = (AvPktHd){.size = 0x200001};
	CHECK_EQ(WRITE(&bad, 16), -EMSGSIZE);
	CHECK_EQ(IO(VIDDEC_FLUSH, 0), -ENOTTY);
	play_twice(ops, fd);
	eos(ops, fd);
	CHECK_EQ(IO(VIDDEC_RLS, &cut), 0);
	CHECK(decoder.how.closevp && decoder.how.fillblack);

	cfg.kshm_size = 128;
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), 0);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	pressure(ops, fd);
	CHECK_EQ(WRITE(eos_header, 16), 16);
	read_record(eos_header, 16);
	decoder.status.eos_drained = true;
	for (int i = 0; i < 100; i++)
		eos_poll(ops, fd, 0, 0);
	eos_poll(ops, fd, 0, 1);
	CHECK_EQ(IO(VIDDEC_RLS, &cut), 0);

	raw_config(&cfg);
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), 0);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(WRITE(raw_headers, 16), 16);
	CHECK_EQ(IO(VIDDEC_RLS, &cut), 0); /* unread header, body never arrived */
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), 0);
	CHECK_EQ(vid_input_read(decoder.input, scratch, 16), -EAGAIN);
	CHECK_EQ(IO(VIDDEC_RLS, &cut), 0);
	extras(ops, fd, &cfg);
	CHECK_EQ(decoder.releases, decoder.init);
	CHECK_EQ(ops->open(fd), 0);
	CHECK_EQ(WRITE(raw_tail, sizeof(raw_tail)), -EINVAL);
	CHECK_EQ(ops->close(fd), 0);
	CHECK_EQ(decoder.releases, decoder.init);
}
