// SPDX-License-Identifier: GPL-2.0-only
/* Loader-side contract in specs/libviddrv/viddec-boot.md. */
#include "vid_stream.h"
#include "vid_dev.h"

#define VID_INIT_NO_CODEC	(-135)	/* the original's INIT result without a codec */

struct vid_input {
	void *mutex;
	uint8_t *bytes;
	size_t capacity, head, tail, end, records;
	size_t body_size; /* next record expected by the consumer */
	bool eos_taken;
};

struct vid_stream {
	const struct cr_vid_output *out;
	void *ctx;
	struct vid_input input;
	enum { OPEN, PREPARED, PAUSED, RUNNING } state;
	uint32_t default_limit;
	AvPktHd pending; /* next body expected from the producer */
	void *extra;
	size_t extra_size;
	bool eos_queued, freerun;
	unsigned int no_picture_polls;
};

/* Records cannot straddle the end of the allocation. end marks the first
 * unused tail byte when the writer wrapped before the end of the buffer. */
static int enqueue(struct vid_input *q, const void *src, size_t len)
{
	size_t span = (len + 31) & ~(size_t)31;
	int rc = -EAGAIN;

	xSemaphoreTake(q->mutex, portMAX_DELAY);
	if (q->records && q->tail <= q->head) {
		if (span > q->head - q->tail)
			goto out;
	} else if (span > q->capacity - q->tail) {
		if (span > q->head)
			goto out;
		q->end = q->tail;
		q->tail = 0;
	}
	memcpy(q->bytes + q->tail, src, len);
	q->tail += span;
	q->records++;
	rc = (int)len;
out:
	xSemaphoreGive(q->mutex);
	return rc;
}

int vid_input_read(struct vid_input *q, void *dst, size_t len)
{
	int rc = -EAGAIN;

	if (!q || !dst)
		return -EINVAL;
	xSemaphoreTake(q->mutex, portMAX_DELAY);
	if (!q->records)
		goto out;
	if (len != (q->body_size ? q->body_size : sizeof(AvPktHd))) {
		rc = -EINVAL;
		goto out;
	}
	memcpy(dst, q->bytes + q->head, len);
	if (q->body_size) {
		q->body_size = 0;
	} else {
		AvPktHd h;
		memcpy(&h, dst, sizeof(h));
		q->body_size = h.size;
		q->eos_taken = h.flag == AV_PACKET_EOS;
	}
	q->head += (len + 31) & ~(size_t)31;
	if (--q->records == 0) {
		q->head = q->tail = 0;
		q->end = q->capacity;
	} else if (q->head == q->end) {
		q->head = 0;
		q->end = q->capacity;
	}
	rc = (int)len;
out:
	xSemaphoreGive(q->mutex);
	return rc;
}

struct vid_stream *vid_stream_open(uint32_t limit, const struct cr_vid_output *out)
{
	struct vid_stream *s = calloc(1, sizeof(*s));

	if (s) {
		s->input.mutex = xSemaphoreCreateMutex();
		s->out = out;
		s->default_limit = limit;
	}
	return s;
}

static void release(struct vid_stream *s, const vdec_rls_param_t *how)
{
	struct vid_input *q = &s->input;
	const vdec_rls_param_t keep_window = {0};

	if (s->state != OPEN) {
		if (!how)
			how = &keep_window;
		(void)s->out->running(s->ctx, false);
		if (how->closevp || how->fillblack)
			(void)hc_dis_win_onoff(hc_dev_get_by_id(VID_CLASS_DIS, 0), 0);
		s->out->release(s->ctx, how);
		/* The producer holds the fd lock and release has joined the reader. */
		q->records = q->body_size = q->head = q->tail = 0;
		q->end = q->capacity;
		q->eos_taken = false;
	}
	if (s->extra)
		free(s->extra); /* also covers abandoned pre-INIT staging */
	s->extra = NULL;
	s->extra_size = 0;
	s->pending.size = 0;
	s->state = OPEN;
	s->ctx = NULL;
	s->eos_queued = false;
	s->no_picture_polls = 0;
}

void vid_stream_close(struct vid_stream *s)
{
	if (s) {
		const vdec_rls_param_t close_window = {.closevp = true};
		release(s, &close_window);
		free(s->input.bytes);
		if (s->input.mutex)
			vSemaphoreDelete(s->input.mutex);
		free(s);
	}
}

static int configure(struct vid_stream *s, const struct video_config *cfg)
{
	struct vid_input *q = &s->input;
	void *inline_extra = NULL, *ctx = NULL;
	size_t capacity;
	int rc;

	if (s->state != OPEN || s->pending.size)
		return -EBUSY;
	if (!cfg || cfg->extradata_size < 0 || cfg->kshm_size < 0)
		return -EINVAL;
	/* No plugin for the codec: the original's message and result (-135,
	 * the code its factory MPEG-2-only build returns for an H.264 config,
	 * viddec-boot.md; black-box run of the boot build, 28 Nov). The
	 * loader's container path meets it with a non-H.264 logo track. */
	if (cfg->codec_id != HC_AVCODEC_ID_H264) {
		printf("codec type %d not support\n", (int)cfg->codec_id);
		return VID_INIT_NO_CODEC;
	}
	if (cfg->decode_mode != VDEC_WORK_MODE_KSHM)
		return -ENOTSUP;
	if (cfg->extradata_mode == 0) {
		if ((size_t)cfg->extradata_size > sizeof(cfg->extra_data) || s->extra)
			return -EINVAL;
	} else if (cfg->extradata_mode == 1) {
		if (s->extra_size != (size_t)cfg->extradata_size)
			return -EINVAL;
	} else {
		return -ENOTSUP;
	}
	if (!s->out || !s->out->init || !s->out->running || !s->out->status ||
	    !s->out->release) {
		printf("/dev/viddec: H.264 decode/display backend unavailable\n");
		return -ENOSYS;
	}
	capacity = cfg->kshm_size ? (uint32_t)cfg->kshm_size : s->default_limit;
	capacity &= ~(size_t)31;
	if (capacity < 32)
		return -EINVAL;
	if (!q->mutex)
		q->mutex = xSemaphoreCreateMutex();
	if (!q->mutex)
		return -ENOMEM;
	if (q->capacity != capacity) {
		void *bytes = realloc(q->bytes, capacity);
		if (!bytes)
			return -ENOMEM;
		q->bytes = bytes;
	}
	q->capacity = q->end = capacity;
	if (!cfg->extradata_mode && cfg->extradata_size) {
		inline_extra = malloc(cfg->extradata_size);
		if (!inline_extra)
			return -ENOMEM;
		memcpy(inline_extra, cfg->extra_data, cfg->extradata_size);
	}
	rc = s->out->init(cfg, inline_extra ? inline_extra : s->extra, q, &ctx);
	if (rc < 0 && !ctx) {
		free(inline_extra);
		return rc;
	}
	if (inline_extra)
		s->extra = inline_extra;
	s->ctx = ctx;
	s->freerun = cfg->sync_mode == 0;
	s->state = rc < 0 ? PREPARED : PAUSED;
	return rc;
}

static int check_eos(struct vid_stream *s, int *done)
{
	struct cr_vid_status status = {0};
	bool taken;
	int rc;

	if (!done)
		return -EINVAL;
	*done = 0;
	if (s->state == OPEN)
		return -EINVAL;
	if (!s->eos_queued || s->state != RUNNING)
		return 0;
	xSemaphoreTake(s->input.mutex, portMAX_DELAY);
	taken = s->input.eos_taken;
	xSemaphoreGive(s->input.mutex);
	if (!taken)
		return 0;
	rc = s->out->status(s->ctx, &status);
	if (rc)
		return rc;
	if (status.eos_drained) {
		/* Loader video-only grace period after genuine decoder drain. */
		if (status.first_shown || (s->freerun && s->no_picture_polls == 100))
			*done = 1;
		else if (s->freerun)
			s->no_picture_polls++;
	}
	return 0;
}

int vid_stream_ioctl(struct vid_stream *s, unsigned int cmd, unsigned long arg)
{
	bool run;
	int rc;

	if (!s)
		return cmd == VIDDEC_START || cmd == VIDDEC_PAUSE || cmd == VIDDEC_RLS ?
			-ENODEV : -EBADF;
	switch (cmd) {
	case VIDDEC_INIT:
		return configure(s, (const struct video_config *)arg);
	case VIDDEC_START:
	case VIDDEC_PAUSE:
		run = cmd == VIDDEC_START;
		rc = 0;
		if ((run && s->state == PAUSED) || (!run && s->state == RUNNING)) {
			rc = s->out->running(s->ctx, run);
			if (rc < 0)
				return rc;
			s->state = run ? RUNNING : PAUSED;
		}
		if (!run)
			s->no_picture_polls = 0;
		return rc;
	case VIDDEC_CHECK_EOS:
		return check_eos(s, (int *)arg);
	case VIDDEC_RLS:
		release(s, (const vdec_rls_param_t *)arg);
		return 0;
	default:
		return -ENOTTY;
	}
}

int vid_stream_write(struct vid_stream *s, const char *buf, size_t len)
{
	AvPktHd h;
	int rc;

	if (!s)
		return -EBADF;
	if (!buf || !len)
		return -EINVAL;
	if (s->pending.size) {
		if (len != s->pending.size)
			return -EINVAL;
		if (s->pending.flag == AV_PACKET_EXTRA_DATA) {
			void *copy = malloc(len);
			if (!copy)
				return -ENOMEM;
			memcpy(copy, buf, len);
			free(s->extra);
			s->extra = copy;
			s->extra_size = len;
		} else {
			rc = enqueue(&s->input, buf, len);
			if (rc < 0)
				return rc;
		}
		s->pending.size = 0;
		return (int)len;
	}
	if (len != sizeof(h))
		return -EINVAL;
	memcpy(&h, buf, sizeof(h));
	if (h.flag == AV_PACKET_ES_DATA_POINTER)
		return -ENOTSUP;
	if (h.flag == AV_PACKET_EXTRA_DATA) {
		if (s->state != OPEN || !h.size)
			return -EINVAL;
		if (h.size > s->default_limit)
			return -EMSGSIZE;
	} else {
		if (s->state != RUNNING || s->eos_queued ||
		    ((h.flag == AV_PACKET_EOS) != (h.size == 0)))
			return -EINVAL;
		if (h.size > s->input.capacity)
			return -EMSGSIZE;
		rc = enqueue(&s->input, buf, len);
		if (rc < 0)
			return rc;
		s->eos_queued = h.flag == AV_PACKET_EOS;
	}
	s->pending = h;
	return sizeof(h);
}


#ifdef CR_HOST_TEST
int cr_vid_session_state(const struct vid_stream *s)
{
	static const int states[] = {[OPEN] = 1, [PREPARED] = 2, [PAUSED] = 4, [RUNNING] = 8};
	return s ? states[s->state] : 0;
}
#endif
