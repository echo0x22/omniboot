// SPDX-License-Identifier: GPL-2.0-only
/* Replay viddec-session.json at the registered file operations. */
#include "vid_stream.h"
#include "vid_dev.h"
#include "h264dec.h"
#undef printf
#include "harness/test.h"

enum operation { OP_OPEN, OP_CLOSE, OP_INIT, OP_START, OP_PAUSE, OP_POLL, OP_RLS };
struct step {
	enum operation op;
	int result, state, slot, control_rc, repeat, output, closevp, fillblack;
	const char *events;
};
struct scenario {
	const char *name;
	unsigned int begin, end;
	int audio_fd, initial_pause_rc, extra, fail_alloc, fail_mutex;
};
#include "viddec_session_vectors.h"

int cr_vid_session_state(const struct vid_stream *s);

static const struct scenario *scenario;
static const struct step *step;
static struct backend {
	struct vid_input *input;
	const uint8_t *extra;
	bool eos;
} backends[2];
static const uint8_t extra[] = {1, 0x64, 0, 0x1f};
static char trace[16];
static size_t length;
static int fail_next_alloc;
int vid_test_audio_fd = 7, vid_test_fail_mutex;

void vid_test_event(char event)
{
	if (scenario && length < sizeof(trace) - 1) {
		trace[length++] = event;
		trace[length] = '\0';
	}
}

void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t count, size_t size)
{
	if (fail_next_alloc) {
		fail_next_alloc = 0;
		return NULL;
	}
	return __real_calloc(count, size);
}

static int init(const struct video_config *cfg, const void *data, struct vid_input *in,
		void **ctx)
{
	struct backend *b = &backends[step->slot];
	vid_test_event('i');
	CHECK(b->input == NULL);
	CHECK_EQ(cfg->extradata_size, scenario->extra ? sizeof(extra) : 0);
	if (scenario->extra)
		CHECK(data && data != cfg->extra_data && !memcmp(data, extra, sizeof(extra)));
	b->extra = data;
	b->input = in;
	*ctx = b;
	return scenario->initial_pause_rc;
}

static int running(void *ctx, bool run)
{
	CHECK(ctx == &backends[step->slot]);
	vid_test_event(run ? 's' : 'p');
	return step->control_rc;
}

static int status(void *ctx, struct cr_vid_status *out)
{
	CHECK(ctx == &backends[step->slot]);
	vid_test_event('t');
	struct backend *b = ctx;
	struct h264_player_state p = {.packet_eos = b->eos};
	struct vdec_decore_status record = {0};
	int rc = h264_player_status(&p, &record);
	out->eos_drained = record.get_pkt_eos;
	out->first_shown = record.first_pic_showed;
	return rc;
}

static void release(void *ctx, const vdec_rls_param_t *how)
{
	struct backend *b = ctx;
	CHECK(b == &backends[step->slot]);
	CHECK_EQ(how->closevp, step->op == OP_CLOSE || step->closevp);
	CHECK_EQ(how->fillblack, step->fillblack);
	if (scenario->extra)
		CHECK(b->extra && !memcmp(b->extra, extra, sizeof(extra)));
	vid_test_event('r');
	*b = (struct backend){0};
}

static int window_off(struct dis_device *dev, uint32_t on)
{
	CHECK_EQ(on, 0);
	vid_test_event('w');
	return -9;
}

static int perform(const struct file_operations *ops, struct file *fd, struct video_config *cfg)
{
	struct backend *b = &backends[step->slot];
	vdec_rls_param_t how = {.closevp = step->closevp, .fillblack = step->fillblack};
	AvPktHd eos = {.flag = AV_PACKET_EOS}, taken;
	int done = -1, rc;
	switch (step->op) {
	case OP_OPEN:  return ops->open(fd);
	case OP_CLOSE: return ops->close(fd);
	case OP_INIT:  return ops->ioctl(fd, VIDDEC_INIT, (unsigned long)cfg);
	case OP_START: return ops->ioctl(fd, VIDDEC_START, 0);
	case OP_PAUSE: return ops->ioctl(fd, VIDDEC_PAUSE, 0);
	case OP_RLS:   return ops->ioctl(fd, VIDDEC_RLS, (unsigned long)&how);
	case OP_POLL:
		if (!b->eos) {
			CHECK_EQ(ops->write(fd, (const char *)&eos, sizeof(eos)), sizeof(eos));
			CHECK_EQ(vid_input_read(b->input, &taken, sizeof(taken)), sizeof(taken));
			CHECK_EQ(taken.flag, AV_PACKET_EOS);
			b->eos = true;
		}
		rc = ops->ioctl(fd, VIDDEC_CHECK_EOS, (unsigned long)&done);
		CHECK_EQ(done, step->output);
		return rc;
	}
	return -EINVAL;
}

void test_vid_session(const struct file_operations *ops, const struct video_config *raw)
{
	static const struct cr_vid_output out = {
		.init = init, .running = running, .status = status, .release = release,
	};
	struct dis_device *dis = hc_dev_get_by_id(VID_CLASS_DIS, 0);
	bool own_dis = !dis;
	if (own_dis) {
		dis = dev_alloc("session-dis", VID_CLASS_DIS, sizeof(*dis));
		CHECK(dis && dev_register(dis) == 0);
	}
	int (*saved_win)(struct dis_device *, uint32_t) = dis->win_onoff;
	dis->win_onoff = window_off;
	for (unsigned int k = 0; k < sizeof(scenarios)/sizeof(scenarios[0]); k++) {
		struct file fds[] = {{.inode_priv = &out}, {.inode_priv = &out}};
		struct video_config cfg = *raw;
		scenario = &scenarios[k];
		vid_test_audio_fd = scenario->audio_fd;
		vid_test_fail_mutex = scenario->fail_mutex;
		fail_next_alloc = scenario->fail_alloc;
		if (scenario->extra) {
			cfg.extradata_size = sizeof(extra);
			memcpy(cfg.extra_data, extra, sizeof(extra));
		}
		for (unsigned int i = scenario->begin; i < scenario->end; i++) {
			step = &steps[i];
			struct file *fd = &fds[step->slot];
			for (int j = 0; j < step->repeat; j++) {
				trace[0] = '\0';
				length = 0;
				CHECK_EQ(perform(ops, fd, &cfg), step->result);
				CHECK_EQ(cr_vid_session_state(fd->f_priv), step->state);
				if (strcmp(trace, step->events))
					printf("%s step %u: expected %s, got %s\n",
					       scenario->name, i - scenario->begin, step->events, trace);
				CHECK(!strcmp(trace, step->events));
			}
		}
		CHECK(!backends[0].input && !backends[1].input);
		CHECK(!fail_next_alloc && !vid_test_fail_mutex);
	}
	scenario = NULL;
	dis->win_onoff = saved_win;
	if (own_dis)
		dev_free(dis);
}
