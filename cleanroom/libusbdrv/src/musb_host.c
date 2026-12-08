// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv.md
 * (spec pending when written; written from the public MUSB host-mode
 *  programming model as documented by mainline Linux drivers/usb/musb
 *  (GPL-2.0) and the USB 2.0 specification -- see SOURCES.md)
 *
 * Polled MUSB host transfers.  No interrupt handler is installed: the
 * engine is driven by reading the CSR registers, and INTRUSB (clear on
 * read) is latched into m->usb_ev so connect/disconnect events seen during
 * a transfer are not lost for the port monitor.
 *
 * CSR write discipline: some status bits are "write zero to clear".  Every
 * read-modify-write below sets those bits to 1 unless the intent is to
 * clear them, so no unrelated status is lost.
 */
#include <stddef.h>
#include "cr_io.h"
#include "cr_musb_regs.h"
#include "cr_musb.h"

#define CSR0_H_WZC	(MUSB_CSR0_H_NAKTIMEOUT | MUSB_CSR0_H_RXSTALL | \
			 MUSB_CSR0_RXPKTRDY)
#define TXCSR_H_WZC	(MUSB_TXCSR_H_NAKTIMEOUT | MUSB_TXCSR_H_RXSTALL | \
			 MUSB_TXCSR_H_ERROR | MUSB_TXCSR_FIFONOTEMPTY)
#define RXCSR_H_WZC	(MUSB_RXCSR_H_RXSTALL | MUSB_RXCSR_H_ERROR | \
			 MUSB_RXCSR_DATAERROR | MUSB_RXCSR_RXPKTRDY)

#define R8(m, o)	cr_rd8((m)->base + (o))
#define R16(m, o)	cr_rd16((m)->base + (o))
#define W8(m, o, v)	cr_wr8((m)->base + (o), (v))
#define W16(m, o, v)	cr_wr16((m)->base + (o), (v))

static uint8_t speed_bits(uint8_t speed)
{
	switch (speed) {
	case CR_USB_SPEED_HIGH:
		return MUSB_TYPE_SPEED_HIGH;
	case CR_USB_SPEED_LOW:
		return MUSB_TYPE_SPEED_LOW;
	default:
		return MUSB_TYPE_SPEED_FULL;
	}
}

/*
 * VBUS error is dropped as soon as it is read, as HiChip's glue does in its
 * interrupt handler (libusbdrv spec 5.5: bit 7 always cleared; vector 4):
 * on this SoC it is a spurious event, not a lost device.
 */
static uint8_t read_intrusb(struct cr_musb *m)
{
	return R8(m, MUSB_INTRUSB) & (uint8_t)~MUSB_INTR_VBUSERROR;
}

uint8_t cr_musb_take_events(struct cr_musb *m)
{
	uint8_t ev = m->usb_ev | read_intrusb(m);

	m->usb_ev = 0;
	return ev;
}

static void latch_events(struct cr_musb *m)
{
	m->usb_ev |= read_intrusb(m);
}

int cr_musb_attached(struct cr_musb *m)
{
	return (R8(m, MUSB_DEVCTL) &
		(MUSB_DEVCTL_FSDEV | MUSB_DEVCTL_LSDEV)) != 0;
}

/*
 * Controller state after the platform reset/PHY sequence: interrupts
 * masked at the endpoint level (nothing is serviced by IRQ), bulk FIFOs
 * laid out behind the 64-byte endpoint-0 FIFO, high-speed negotiation
 * enabled and a host session started.
 */
void cr_musb_hw_init(struct cr_musb *m)
{
	W16(m, MUSB_INTRTXE, 0);
	W16(m, MUSB_INTRRXE, 0);
	W8(m, MUSB_INTRUSBE, MUSB_INTR_CONNECT | MUSB_INTR_DISCONNECT |
			     MUSB_INTR_BABBLE | MUSB_INTR_VBUSERROR);
	(void)R16(m, MUSB_INTRTX);
	(void)R16(m, MUSB_INTRRX);
	m->usb_ev = 0;
	(void)R8(m, MUSB_INTRUSB);

	/* FIFO size code = log2(bytes / 8); addresses in 8-byte units */
	W8(m, MUSB_INDEX, CR_MUSB_BULK_HWEP);
	W8(m, MUSB_TXFIFOSZ, 6);
	W16(m, MUSB_TXFIFOADD, CR_MUSB_EP0_FIFO_BYTES / 8);
	W8(m, MUSB_RXFIFOSZ, 6);
	W16(m, MUSB_RXFIFOADD,
	    (CR_MUSB_EP0_FIFO_BYTES + CR_MUSB_BULK_FIFO_BYTES) / 8);
	W8(m, MUSB_INDEX, 0);

	W8(m, MUSB_POWER, (R8(m, MUSB_POWER) | MUSB_POWER_HSENAB) &
			  ~(MUSB_POWER_RESET | MUSB_POWER_RESUME));
	W8(m, MUSB_DEVCTL, R8(m, MUSB_DEVCTL) | MUSB_DEVCTL_SESSION);
}

/*
 * Root port reset (USB 2.0 7.1.7.5: at least 10 ms, 50 ms for a root
 * port) followed by reset recovery; then read the negotiated speed.
 */
int cr_musb_port_reset(struct cr_musb *m)
{
	uint8_t power, devctl;

	if (!cr_musb_attached(m))
		return -CR_ENODEV;
	power = R8(m, MUSB_POWER) & ~(MUSB_POWER_RESUME |
				      MUSB_POWER_ENSUSPEND);
	W8(m, MUSB_POWER, power | MUSB_POWER_RESET | MUSB_POWER_HSENAB);
	cr_msleep(50);
	W8(m, MUSB_POWER, (R8(m, MUSB_POWER) | MUSB_POWER_HSENAB) &
			  ~MUSB_POWER_RESET);
	cr_msleep(20);

	devctl = R8(m, MUSB_DEVCTL);
	if (!(devctl & (MUSB_DEVCTL_FSDEV | MUSB_DEVCTL_LSDEV)))
		return -CR_ENODEV;
	if (R8(m, MUSB_POWER) & MUSB_POWER_HSMODE)
		m->speed = CR_USB_SPEED_HIGH;
	else if (devctl & MUSB_DEVCTL_LSDEV)
		m->speed = CR_USB_SPEED_LOW;
	else
		m->speed = CR_USB_SPEED_FULL;
	return 0;
}

/* FIFO access: 32-bit words for whole groups of four, bytes for the
 * tail, as in HiChip's GPL glue (hc16xx_read_fifo/hc16xx_write_fifo).
 * Bytes are packed little-endian (the core runs -EL). */
static void fifo_write(struct cr_musb *m, int ep, const uint8_t *src,
		       uint32_t n)
{
	uintptr_t f = m->base + MUSB_FIFO(ep);

	while (n >= 4) {
		cr_wr32(f, (uint32_t)src[0] | (uint32_t)src[1] << 8 |
			   (uint32_t)src[2] << 16 | (uint32_t)src[3] << 24);
		src += 4;
		n -= 4;
	}
	while (n--)
		cr_wr8(f, *src++);
}

static void fifo_read(struct cr_musb *m, int ep, uint8_t *dst, uint32_t n)
{
	uintptr_t f = m->base + MUSB_FIFO(ep);
	uint32_t v;

	while (n >= 4) {
		v = cr_rd32(f);
		dst[0] = (uint8_t)v;
		dst[1] = (uint8_t)(v >> 8);
		dst[2] = (uint8_t)(v >> 16);
		dst[3] = (uint8_t)(v >> 24);
		dst += 4;
		n -= 4;
	}
	while (n--)
		*dst++ = cr_rd8(f);
}

static void fifo_drain(struct cr_musb *m, int ep, uint32_t n)
{
	while (n--)
		(void)cr_rd8(m->base + MUSB_FIFO(ep));
}

/* A transaction error right after an unplug is reported as "device
 * gone", so callers stop retrying instead of entering error recovery. */
static int xact_error(struct cr_musb *m, int err)
{
	latch_events(m);
	if ((m->usb_ev & MUSB_INTR_DISCONNECT) || !cr_musb_attached(m))
		return -CR_ENODEV;
	return err;
}

/* Busy-poll a little, then give the CPU away 1 ms at a time.  The deadline
 * covers the whole transfer; the busy-poll budget is renewed for every
 * packet (poll_progress), so a long transfer does not end up sleeping one
 * tick per packet. */
struct poller {
	uint32_t deadline;
	unsigned int spins;
};

static void poll_start(struct cr_musb *m, struct poller *p,
		       unsigned int timeout_ms)
{
	p->deadline = cr_now_ms() + timeout_ms;
	p->spins = m->poll_spins;
}

static void poll_progress(struct cr_musb *m, struct poller *p)
{
	p->spins = m->poll_spins;
}

/* returns 0 to keep polling, or a negative error */
static int poll_step(struct cr_musb *m, struct poller *p)
{
	latch_events(m);
	if (m->usb_ev & (MUSB_INTR_DISCONNECT | MUSB_INTR_BABBLE))
		return -CR_ENODEV;
	if ((int32_t)(cr_now_ms() - p->deadline) >= 0)
		return -CR_ETIMEDOUT;
	if (p->spins) {
		p->spins--;
		cr_udelay(2);
	} else {
		cr_msleep(1);
	}
	return 0;
}

/* ---- endpoint 0 ------------------------------------------------------ */

/*
 * Wait until all bits of 'clear' are 0 and all bits of 'set' are 1 in
 * CSR0.  Stall, error and NAK timeout end the wait with an error after
 * acknowledging the condition.
 */
static int ep0_wait(struct cr_musb *m, struct poller *p, uint16_t clear,
		    uint16_t set)
{
	uint16_t csr;
	int ret;

	for (;;) {
		csr = R16(m, MUSB_CSR0);
		if (csr & MUSB_CSR0_H_RXSTALL) {
			W16(m, MUSB_CSR0, 0);
			return -CR_EPIPE;
		}
		if (csr & MUSB_CSR0_H_ERROR) {
			W16(m, MUSB_CSR0, 0);
			return xact_error(m, -CR_EIO);
		}
		if (csr & MUSB_CSR0_H_NAKTIMEOUT) {
			W16(m, MUSB_CSR0, 0);
			return -CR_ETIMEDOUT;
		}
		if (!(csr & clear) && (csr & set) == set)
			return 0;
		ret = poll_step(m, p);
		if (ret) {
			/* abandon the transaction: drop request bits and
			 * whatever is in the FIFO */
			W16(m, MUSB_CSR0, MUSB_CSR0_FLUSHFIFO);
			W16(m, MUSB_CSR0, 0);
			return ret;
		}
	}
}

/* target registers of hardware endpoint 'hw' (both directions) */
static void set_target(struct cr_musb *m, int hw, const struct cr_usb_target *t)
{
	W8(m, MUSB_TXFUNCADDR(hw), t->addr);
	W8(m, MUSB_TXHUBADDR(hw), t->tt_hub);
	W8(m, MUSB_TXHUBPORT(hw), t->tt_port);
	W8(m, MUSB_RXFUNCADDR(hw), t->addr);
	W8(m, MUSB_RXHUBADDR(hw), t->tt_hub);
	W8(m, MUSB_RXHUBPORT(hw), t->tt_port);
}

int cr_musb_control(struct cr_musb *m, const struct cr_usb_target *tg,
		    uint16_t mps0, const uint8_t setup[8], void *data,
		    unsigned int timeout_ms)
{
	uint16_t len = (uint16_t)(setup[6] | setup[7] << 8);
	int in = setup[0] & USB_DIR_IN;
	uint8_t *buf = data;
	uint32_t done = 0;
	uint16_t cnt, n;
	struct poller p;
	int ret;

	if (!mps0)
		mps0 = 8;
	poll_start(m, &p, timeout_ms);

	W8(m, MUSB_INDEX, 0);
	set_target(m, 0, tg);
	W8(m, MUSB_TYPE0, speed_bits(tg->speed));
	W8(m, MUSB_NAKLIMIT0, 0);	/* no hardware NAK limit */
	if (R16(m, MUSB_CSR0) & (MUSB_CSR0_RXPKTRDY | MUSB_CSR0_TXPKTRDY))
		W16(m, MUSB_CSR0, MUSB_CSR0_FLUSHFIFO);
	W16(m, MUSB_CSR0, 0);

	/* SETUP stage */
	fifo_write(m, 0, setup, 8);
	W16(m, MUSB_CSR0, MUSB_CSR0_H_SETUPPKT | MUSB_CSR0_TXPKTRDY);
	ret = ep0_wait(m, &p, MUSB_CSR0_TXPKTRDY, 0);
	if (ret)
		return ret;
	poll_progress(m, &p);

	/* DATA stage */
	if (in) {
		while (done < len) {
			W16(m, MUSB_CSR0, MUSB_CSR0_H_REQPKT);
			ret = ep0_wait(m, &p, 0, MUSB_CSR0_RXPKTRDY);
			if (ret)
				return ret;
			cnt = R16(m, MUSB_COUNT0) & 0x7f;
			if (cnt > len - done) {
				fifo_drain(m, 0, cnt);
				W16(m, MUSB_CSR0, 0);
				return -CR_EOVERFLOW;
			}
			fifo_read(m, 0, buf + done, cnt);
			W16(m, MUSB_CSR0, 0);	/* clears RXPKTRDY */
			done += cnt;
			poll_progress(m, &p);
			if (cnt < mps0)
				break;
		}
	} else {
		while (done < len) {
			n = len - done > mps0 ? mps0 : (uint16_t)(len - done);
			fifo_write(m, 0, buf + done, n);
			W16(m, MUSB_CSR0, MUSB_CSR0_TXPKTRDY);
			ret = ep0_wait(m, &p, MUSB_CSR0_TXPKTRDY, 0);
			if (ret)
				return ret;
			done += n;
			poll_progress(m, &p);
		}
	}

	/* STATUS stage: opposite direction of the data, IN when no data;
	 * no PING tokens in it (as Linux v4.4 musb_host.c and the original,
	 * libusbdrv spec 8.6: 0x0842) */
	poll_progress(m, &p);
	if (in && len) {
		W16(m, MUSB_CSR0, MUSB_CSR0_H_STATUSPKT | MUSB_CSR0_TXPKTRDY |
				  MUSB_CSR0_H_DIS_PING);
		ret = ep0_wait(m, &p, MUSB_CSR0_TXPKTRDY, 0);
	} else {
		W16(m, MUSB_CSR0, MUSB_CSR0_H_STATUSPKT | MUSB_CSR0_H_REQPKT |
				  MUSB_CSR0_H_DIS_PING);
		ret = ep0_wait(m, &p, 0, MUSB_CSR0_RXPKTRDY);
	}
	W16(m, MUSB_CSR0, 0);
	return ret ? ret : (int)done;
}

/* ---- bulk on hardware endpoint 1 ------------------------------------- */

static int bulk_out(struct cr_musb *m, struct cr_usb_ep *ep, const uint8_t *buf,
		    uint32_t len, uint32_t *actual, struct poller *p)
{
	uint32_t done = 0, n;
	uint16_t csr;
	int ret, first = 1;

	csr = R16(m, MUSB_TXCSR) | TXCSR_H_WZC | MUSB_TXCSR_MODE;
	csr &= ~(MUSB_TXCSR_TXPKTRDY | MUSB_TXCSR_H_DATATOGGLE |
		 MUSB_TXCSR_CLRDATATOG);
	if (ep->toggle)
		csr |= MUSB_TXCSR_H_WR_DATATOGGLE | MUSB_TXCSR_H_DATATOGGLE;
	else
		csr |= MUSB_TXCSR_CLRDATATOG;
	W16(m, MUSB_TXCSR, csr);

	while (first || done < len) {
		first = 0;
		n = len - done > ep->mps ? ep->mps : len - done;
		fifo_write(m, CR_MUSB_BULK_HWEP, buf + done, n);
		csr = R16(m, MUSB_TXCSR) | TXCSR_H_WZC | MUSB_TXCSR_MODE;
		csr &= ~(MUSB_TXCSR_H_WR_DATATOGGLE | MUSB_TXCSR_CLRDATATOG);
		W16(m, MUSB_TXCSR, csr | MUSB_TXCSR_TXPKTRDY);
		for (;;) {
			csr = R16(m, MUSB_TXCSR);
			if (csr & MUSB_TXCSR_H_RXSTALL) {
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE |
						   MUSB_TXCSR_FLUSHFIFO);
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE);
				ret = -CR_EPIPE;
				goto out;
			}
			if (csr & (MUSB_TXCSR_H_ERROR |
				   MUSB_TXCSR_H_NAKTIMEOUT)) {
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE |
						   MUSB_TXCSR_FLUSHFIFO);
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE);
				ret = xact_error(m, (csr & MUSB_TXCSR_H_ERROR) ?
						 -CR_EIO : -CR_ETIMEDOUT);
				goto out;
			}
			if (!(csr & (MUSB_TXCSR_TXPKTRDY |
				     MUSB_TXCSR_FIFONOTEMPTY)))
				break;
			ret = poll_step(m, p);
			if (ret) {
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE |
						   MUSB_TXCSR_FLUSHFIFO);
				W16(m, MUSB_TXCSR, MUSB_TXCSR_MODE);
				goto out;
			}
		}
		done += n;
		poll_progress(m, p);
	}
	ret = 0;
out:
	ep->toggle = (R16(m, MUSB_TXCSR) & MUSB_TXCSR_H_DATATOGGLE) ? 1 : 0;
	*actual = done;
	return ret;
}

static int bulk_in(struct cr_musb *m, struct cr_usb_ep *ep, uint8_t *buf,
		   uint32_t len, uint32_t *actual, struct poller *p)
{
	uint32_t done = 0, cnt;
	uint16_t csr;
	int ret = 0;

	csr = R16(m, MUSB_RXCSR);
	if (csr & MUSB_RXCSR_RXPKTRDY)
		W16(m, MUSB_RXCSR, MUSB_RXCSR_FLUSHFIFO);
	if (ep->toggle)
		W16(m, MUSB_RXCSR, MUSB_RXCSR_H_WR_DATATOGGLE |
				   MUSB_RXCSR_H_DATATOGGLE);
	else
		W16(m, MUSB_RXCSR, MUSB_RXCSR_CLRDATATOG);

	while (done < len) {
		csr = (R16(m, MUSB_RXCSR) | RXCSR_H_WZC) &
		      ~(MUSB_RXCSR_H_WR_DATATOGGLE | MUSB_RXCSR_CLRDATATOG |
			MUSB_RXCSR_FLUSHFIFO);
		W16(m, MUSB_RXCSR, csr | MUSB_RXCSR_H_REQPKT);
		for (;;) {
			csr = R16(m, MUSB_RXCSR);
			if (csr & MUSB_RXCSR_H_RXSTALL) {
				W16(m, MUSB_RXCSR, 0);
				ret = -CR_EPIPE;
				goto out;
			}
			if (csr & (MUSB_RXCSR_H_ERROR |
				   MUSB_RXCSR_DATAERROR)) {
				W16(m, MUSB_RXCSR, MUSB_RXCSR_FLUSHFIFO);
				W16(m, MUSB_RXCSR, 0);
				ret = xact_error(m, (csr & MUSB_RXCSR_H_ERROR) ?
						 -CR_EIO : -CR_ETIMEDOUT);
				goto out;
			}
			if (csr & MUSB_RXCSR_RXPKTRDY)
				break;
			ret = poll_step(m, p);
			if (ret) {
				/* withdraw the IN token request */
				W16(m, MUSB_RXCSR, 0);
				W16(m, MUSB_RXCSR, MUSB_RXCSR_FLUSHFIFO);
				goto out;
			}
		}
		cnt = R16(m, MUSB_RXCOUNT) & 0x1fff;
		if (cnt > len - done) {
			fifo_drain(m, CR_MUSB_BULK_HWEP, cnt);
			W16(m, MUSB_RXCSR, 0);
			ret = -CR_EOVERFLOW;
			goto out;
		}
		fifo_read(m, CR_MUSB_BULK_HWEP, buf + done, cnt);
		W16(m, MUSB_RXCSR, 0);	/* clears RXPKTRDY */
		done += cnt;
		poll_progress(m, p);
		if (cnt < ep->mps)
			break;		/* short packet ends the transfer */
	}
out:
	ep->toggle = (R16(m, MUSB_RXCSR) & MUSB_RXCSR_H_DATATOGGLE) ? 1 : 0;
	*actual = done;
	return ret;
}

int cr_musb_bulk(struct cr_musb *m, const struct cr_usb_target *tg,
		 struct cr_usb_ep *ep, void *buf, uint32_t len,
		 uint32_t *actual, unsigned int timeout_ms)
{
	uint8_t type = speed_bits(tg->speed) | MUSB_TYPE_PROTO_BULK |
		       (ep->addr & 0x0f);
	struct poller p;
	uint32_t dummy;

	if (!actual)
		actual = &dummy;
	*actual = 0;
	if (!ep->mps || ep->mps > CR_MUSB_BULK_FIFO_BYTES)
		return -CR_EINVAL;
	poll_start(m, &p, timeout_ms);
	W8(m, MUSB_INDEX, CR_MUSB_BULK_HWEP);
	set_target(m, CR_MUSB_BULK_HWEP, tg);

	if (ep->addr & USB_DIR_IN) {
		W8(m, MUSB_RXTYPE, type);
		W8(m, MUSB_RXINTERVAL, 0);	/* no hardware NAK limit */
		W16(m, MUSB_RXMAXP, ep->mps);
		return bulk_in(m, ep, buf, len, actual, &p);
	}
	W8(m, MUSB_TXTYPE, type);
	W8(m, MUSB_TXINTERVAL, 0);
	W16(m, MUSB_TXMAXP, ep->mps);
	return bulk_out(m, ep, buf, len, actual, &p);
}
