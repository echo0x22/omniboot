#ifndef _BOOT_UPGRADE_H
#define _BOOT_UPGRADE_H

#include <generated/br2_autoconf.h>

#ifdef CONFIG_BOOT_UPGRADE
#include <hcfota.h>
int upgrade_detect(int *execute_from_ram);
int upgrade_force(void);
int upgrade_progress_report(hcfota_report_event_e event, unsigned long param, unsigned long usrdata);
void upgrade_progress_init(void);
void upgrade_progress_exit(int is_success);
/* VF320 (2026-11-17): update screen up before the first progress event / result now */
void upgrade_progress_begin(void);
void upgrade_progress_show_result(int ret);
/* VF320 2611171204: VFBOOT:/vf320.preview-update shows the update screen for ~ms, flashes nothing */
void upgrade_progress_preview(int ms);
#else
static void upgrade_progress_preview(int ms)
{
	(void)ms;
}
static int upgrade_detect(int *execute_from_ram)
{
	*execute_from_ram = 0;
	return -1;
}
static int upgrade_force(void)
{
	return -1;
}
#endif

int upgrade_from_usb_device(void);

/* VF320 (cmd/upgrade.c) */
/* vf320_upgrade_busy: who may write flash; changed only inside a critical section */
#define VF320_FLASH_FREE	0	/* nobody has it */
#define VF320_FLASH_WRITER	1	/* an update (or a persistentmem record) is being written */
#define VF320_FLASH_HANDOVER	2	/* the main task has chosen an OS: nothing may start writing */
extern volatile int vf320_upgrade_busy;
int vf320_stick_fota(const char *media);
/* the main task holds the flash from its choice of an OS to the hand-over */
void vf320_upgrade_hold_for_os(void);
void vf320_upgrade_release_os_hold(void);

#endif
