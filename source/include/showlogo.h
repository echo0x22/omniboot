
#ifndef _BOOTSHOWLOGO_H
#define _BOOTSHOWLOGO_H

int showlogo(int argc, char *argv[]);
int showlogo_raw_h264(const char *path);
int showlogo_raw_h264_silent(const char *path);
void showlogo_status_loop_start(const char *path);
void showlogo_status_loop_stop(void);
void showlogo_shutdown_for_os(void);
void showlogo_shutdown_for_linux(void);
void showlogo_chime_blocking(const char *path);
void showlogo_chime_async(const char *path);
/* VF320 fast boot (2026-11-17) */
int showlogo_chime_prepare(void);
void showlogo_chime_async_prepared(const char *path, void (*pre)(void));
void showlogo_chime_wait(int max_ms);
void showlogo_chime_fade_out(int min_ms, int max_wait_ms);
int showlogo_status_loop_running(void);
int osdlogo(int argc, char *argv[]);
void wait_show_logo(void);
void wait_show_logo_finish_feed(void);
void stop_show_logo(void);

#endif
