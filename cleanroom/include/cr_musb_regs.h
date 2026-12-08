/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation (libusbdrv)
 *
 * Mentor Graphics / Inventra MUSBMHDRC register map, host-mode bits only.
 * Offsets and bit positions are hardware facts of the public MUSB
 * programming model; they were cross-checked against mainline Linux
 * drivers/usb/musb/musb_regs.h (GPL-2.0, Copyright 2005 Mentor Graphics
 * Corporation, 2005-2006 Nokia Corporation).  HiChip glue registers
 * (UTMI at 0x380) come from HiChip's GPL Linux glue
 * drivers/usb/musb/hc16xx.c (GPL-2.0, Copyright 2021 Hichip Technology).
 */
#ifndef CR_MUSB_REGS_H
#define CR_MUSB_REGS_H

/* common registers */
#define MUSB_FADDR		0x00	/* 8 */
#define MUSB_POWER		0x01	/* 8 */
#define MUSB_INTRTX		0x02	/* 16 */
#define MUSB_INTRRX		0x04	/* 16 */
#define MUSB_INTRTXE		0x06	/* 16 */
#define MUSB_INTRRXE		0x08	/* 16 */
#define MUSB_INTRUSB		0x0a	/* 8, clear on read */
#define MUSB_INTRUSBE		0x0b	/* 8 */
#define MUSB_FRAME		0x0c	/* 16 */
#define MUSB_INDEX		0x0e	/* 8 */
#define MUSB_TESTMODE		0x0f	/* 8 */

/* indexed endpoint registers (select with MUSB_INDEX) */
#define MUSB_TXMAXP		0x10	/* 16 */
#define MUSB_CSR0		0x12	/* 16, endpoint 0 */
#define MUSB_TXCSR		0x12	/* 16 */
#define MUSB_RXMAXP		0x14	/* 16 */
#define MUSB_RXCSR		0x16	/* 16 */
#define MUSB_COUNT0		0x18	/* 16, endpoint 0 */
#define MUSB_RXCOUNT		0x18	/* 16 */
#define MUSB_TYPE0		0x1a	/* 8, endpoint 0 (speed) */
#define MUSB_TXTYPE		0x1a	/* 8 */
#define MUSB_NAKLIMIT0		0x1b	/* 8, endpoint 0 */
#define MUSB_TXINTERVAL		0x1b	/* 8 */
#define MUSB_RXTYPE		0x1c	/* 8 */
#define MUSB_RXINTERVAL		0x1d	/* 8 */
#define MUSB_CONFIGDATA		0x1f	/* 8, endpoint 0 */

#define MUSB_FIFO(ep)		(0x20 + 4 * (ep))

#define MUSB_DEVCTL		0x60	/* 8 */
#define MUSB_TXFIFOSZ		0x62	/* 8, indexed */
#define MUSB_RXFIFOSZ		0x63	/* 8, indexed */
#define MUSB_TXFIFOADD		0x64	/* 16, indexed, in 8-byte units */
#define MUSB_RXFIFOADD		0x66	/* 16, indexed, in 8-byte units */
#define MUSB_HWVERS		0x6c	/* 16 */

/* multipoint target address registers */
#define MUSB_TXFUNCADDR(ep)	(0x80 + 8 * (ep))
#define MUSB_TXHUBADDR(ep)	(0x82 + 8 * (ep))
#define MUSB_TXHUBPORT(ep)	(0x83 + 8 * (ep))
#define MUSB_RXFUNCADDR(ep)	(0x84 + 8 * (ep))
#define MUSB_RXHUBADDR(ep)	(0x86 + 8 * (ep))
#define MUSB_RXHUBPORT(ep)	(0x87 + 8 * (ep))

/* HiChip PHY/UTMI control (hc16xx.c USB_O_UTMI) */
#define HC_USB_UTMI		0x380

/* POWER */
#define MUSB_POWER_ENSUSPEND	0x01
#define MUSB_POWER_SUSPENDM	0x02
#define MUSB_POWER_RESUME	0x04
#define MUSB_POWER_RESET	0x08
#define MUSB_POWER_HSMODE	0x10
#define MUSB_POWER_HSENAB	0x20
#define MUSB_POWER_SOFTCONN	0x40

/* INTRUSB */
#define MUSB_INTR_SUSPEND	0x01
#define MUSB_INTR_RESUME	0x02
#define MUSB_INTR_BABBLE	0x04
#define MUSB_INTR_SOF		0x08
#define MUSB_INTR_CONNECT	0x10
#define MUSB_INTR_DISCONNECT	0x20
#define MUSB_INTR_SESSREQ	0x40
#define MUSB_INTR_VBUSERROR	0x80

/* DEVCTL */
#define MUSB_DEVCTL_SESSION	0x01
#define MUSB_DEVCTL_HR		0x02
#define MUSB_DEVCTL_HM		0x04
#define MUSB_DEVCTL_VBUS	0x18
#define MUSB_DEVCTL_LSDEV	0x20
#define MUSB_DEVCTL_FSDEV	0x40
#define MUSB_DEVCTL_BDEVICE	0x80

/* CSR0, host mode */
#define MUSB_CSR0_RXPKTRDY	0x0001
#define MUSB_CSR0_TXPKTRDY	0x0002
#define MUSB_CSR0_H_RXSTALL	0x0004
#define MUSB_CSR0_H_SETUPPKT	0x0008
#define MUSB_CSR0_H_ERROR	0x0010
#define MUSB_CSR0_H_REQPKT	0x0020
#define MUSB_CSR0_H_STATUSPKT	0x0040
#define MUSB_CSR0_H_NAKTIMEOUT	0x0080
#define MUSB_CSR0_FLUSHFIFO	0x0100
#define MUSB_CSR0_H_DIS_PING	0x0800

/* TXCSR, host mode */
#define MUSB_TXCSR_TXPKTRDY	0x0001
#define MUSB_TXCSR_FIFONOTEMPTY	0x0002
#define MUSB_TXCSR_H_ERROR	0x0004
#define MUSB_TXCSR_FLUSHFIFO	0x0008
#define MUSB_TXCSR_H_RXSTALL	0x0020
#define MUSB_TXCSR_CLRDATATOG	0x0040
#define MUSB_TXCSR_H_NAKTIMEOUT	0x0080
#define MUSB_TXCSR_H_DATATOGGLE	0x0100
#define MUSB_TXCSR_H_WR_DATATOGGLE 0x0200
#define MUSB_TXCSR_MODE		0x2000

/* RXCSR, host mode */
#define MUSB_RXCSR_RXPKTRDY	0x0001
#define MUSB_RXCSR_FIFOFULL	0x0002
#define MUSB_RXCSR_H_ERROR	0x0004
#define MUSB_RXCSR_DATAERROR	0x0008	/* host: NAK timeout */
#define MUSB_RXCSR_FLUSHFIFO	0x0010
#define MUSB_RXCSR_H_REQPKT	0x0020
#define MUSB_RXCSR_H_RXSTALL	0x0040
#define MUSB_RXCSR_CLRDATATOG	0x0080
#define MUSB_RXCSR_H_DATATOGGLE	0x0200
#define MUSB_RXCSR_H_WR_DATATOGGLE 0x0400

/* TYPE registers: speed in bits 7:6, protocol 5:4, endpoint number 3:0 */
#define MUSB_TYPE_SPEED_HIGH	0x40
#define MUSB_TYPE_SPEED_FULL	0x80
#define MUSB_TYPE_SPEED_LOW	0xc0
#define MUSB_TYPE_PROTO_CTRL	0x00
#define MUSB_TYPE_PROTO_ISO	0x10
#define MUSB_TYPE_PROTO_BULK	0x20
#define MUSB_TYPE_PROTO_INTR	0x30

#endif /* CR_MUSB_REGS_H */
