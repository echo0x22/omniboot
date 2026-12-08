#ifndef VF320_ULTRA_H
#define VF320_ULTRA_H

#include <stdint.h>

void vf320_ultra_log_boot_stage(const char *stage);
void vf320_ultra_log_linux_handoff(uint32_t kernel_addr, uint32_t dtb_addr);

#endif
