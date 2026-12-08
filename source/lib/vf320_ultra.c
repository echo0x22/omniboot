/*
 * VF320-ULTRA: read-only boot-stage register readback for the LuxMIPS work.
 * Prints the GMA (DE overlay) + PWM0 backlight state and the FreeRTOS tick
 * count so every UART boot log doubles as timing + display-handoff evidence.
 * Strictly REG32_READ of always-on blocks (DE is scanning, PWM is in the
 * always-on south bridge) — never reads clock-gated peripherals (bus stall).
 *
 * ADDRESSES ARE KSEG1 (0xb8xxxxxx), matching the rest of the BL tree
 * (REG32_READ is a raw pointer deref with NO kseg1 translation — a bare
 * 0x188xxxxx kuseg address would raise a fatal TLB-load exception in the RTOS
 * bootloader, which installs no TLB mapping). Callers only invoke these at
 * points where the DE/VOU clock is confirmed on (boot logo showing / DIS kept
 * alive for the Linux handoff), so the GMA reads never touch a gated block.
 */
#include <stdio.h>
#include <stdint.h>
#include <kernel/io.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <vf320_ultra.h>

#define VF320_GMA_BASE      0xb8808000u
#define VF320_GMA_CTL       (VF320_GMA_BASE + 0x300u)
#define VF320_GMA_DMBA      (VF320_GMA_BASE + 0x304u)
#define VF320_GMA_ALPHA     (VF320_GMA_BASE + 0x308u)
#define VF320_GMA_MASK      (VF320_GMA_BASE + 0x350u)
#define VF320_GMA_CTL_HW    (VF320_GMA_BASE + 0xb00u)

#define VF320_PWM0_CFG      0xb8818410u
#define VF320_PWM0_PERIOD   0xb881841cu
#define VF320_PWM0_DUTY     0xb8818414u

static uint32_t vf320_rd32(uint32_t addr)
{
	return REG32_READ(addr);
}

void vf320_ultra_log_boot_stage(const char *stage)
{
	printf("VF320-ULTRA: t=%lu stage=%s gma_ctl=%08x gma_dmba=%08x gma_alpha=%08x gma_mask=%08x gma_hw=%08x pwm0=%08x/%08x/%08x\r\n",
	       (unsigned long)xTaskGetTickCount(),
	       stage ? stage : "?",
	       vf320_rd32(VF320_GMA_CTL),
	       vf320_rd32(VF320_GMA_DMBA),
	       vf320_rd32(VF320_GMA_ALPHA),
	       vf320_rd32(VF320_GMA_MASK),
	       vf320_rd32(VF320_GMA_CTL_HW),
	       vf320_rd32(VF320_PWM0_CFG),
	       vf320_rd32(VF320_PWM0_PERIOD),
	       vf320_rd32(VF320_PWM0_DUTY));
}

void vf320_ultra_log_linux_handoff(uint32_t kernel_addr, uint32_t dtb_addr)
{
	printf("VF320-ULTRA: t=%lu linux_handoff kernel=%08x dtb=%08x scanout_ctl=%08x scanout_dmba=%08x\r\n",
	       (unsigned long)xTaskGetTickCount(),
	       kernel_addr, dtb_addr,
	       vf320_rd32(VF320_GMA_CTL),
	       vf320_rd32(VF320_GMA_DMBA));
}
