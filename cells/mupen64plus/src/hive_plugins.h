/* Static "plugins" of the N64 cell: Mupen64Plus loads plugins with dlsym; here they are tables. */
#ifndef HIVE_PLUGINS_H
#define HIVE_PLUGINS_H

#include <stddef.h>
#include <stdint.h>

#include "api/m64p_types.h"

extern const m64p_dynlib_handle HIVE_CORE_HANDLE;  /* what plugins get as CoreLibHandle */
extern const m64p_dynlib_handle HIVE_RSP_HANDLE;   /* rsp-hle, third party, symbols renamed rsp_* */
extern const m64p_dynlib_handle HIVE_AUDIO_HANDLE; /* ours: collects samples for run_frame() */
extern const m64p_dynlib_handle HIVE_INPUT_HANDLE; /* ours: one controller from set_pad() */
extern const m64p_dynlib_handle HIVE_GFX_HANDLE;   /* ours: the core's dummy video plus a hook on every vertical interrupt */

/* hive_vidext.c: the window the video plugin draws on. The window is the host's (set_surface());
 * set_window(NULL) means "surface lost". window_size() is 0 while there is no window. */
void hive_vidext_set_window(void *android_native_window);
int hive_vidext_window_size(int *width, int *height);
/* hive_data.c: writes the .ini files the core and the video plugin read into the system folder. */
int hive_data_install(const char *system_dir);
/* Registers the EGL implementation with the core (CoreOverrideVidExt); after CoreStartup. */
m64p_error hive_vidext_install(void);

/* Starts / stops the video plugin (the core does not). Dummy video: no-ops. */
m64p_error hive_gfx_startup(void (*log)(void *, int, const char *));
void hive_gfx_shutdown(void);

/* Called on the core thread at every vertical interrupt (gfx UpdateScreen); this is the frame clock. */
void hive_set_vi_hook(void (*hook)(void));

/* Both are called from the emulation thread of the cell or under its frame handshake. */
void hive_input_set(uint32_t hive_buttons, const int16_t axes[6]);
/* Copies up to max_frames stereo frames (48 kHz) into out; returns how many. */
size_t hive_audio_take(int16_t *out, size_t max_frames);
void hive_audio_reset(void);

#endif