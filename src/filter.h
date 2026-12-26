#ifndef FILTER_H
#define FILTER_H

/*
 * Software pixel-art upscalers & retro display filters (zero external dependencies).
 * Works directly on the 256x240 RGB24 software framebuffer before SDL texture upload.
 *
 * Cycle live during gameplay with F2 (or select at launch with --filter <name>).
 */

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FILTER_OFF = 0,          /* Original 256x240, nearest */
    FILTER_LINEAR,           /* 256x240, bilinear smoothing */
    FILTER_SHARP_BILINEAR,   /* 512x480 (2x nearest) + bilinear */
    FILTER_SCANLINES,        /* 512x480 (2x) + CRT scanlines */
    FILTER_SCALE2X,          /* 512x480 AdvMAME Scale2x (EPX) */
    FILTER_XBR2X,            /* 512x480 2xBR (YUV edge-aware smoothing) */
    FILTER_CRT,              /* 512x480 Scale2x + phosphor mask + scanlines + linear */
    FILTER_COUNT
} FilterMode;

/* Current filter selection and control. */
FilterMode filter_get(void);
void filter_set(FilterMode mode);
void filter_cycle(int dir);
bool filter_set_by_name(const char *name);
const char *filter_name(FilterMode mode);

/* Output scale factor (1 or 2) and recommended SDL texture scale mode. */
int filter_scale(FilterMode mode);
bool filter_uses_linear(FilterMode mode);

/* Handle F2 key press (consumes event). Returns true if consumed. */
bool filter_handle_event(const SDL_Event *ev);

/* Apply 2x software filter from src (w x h RGB24) into dst (2w x 2h RGB24).
 * For 1x modes (OFF, LINEAR) this simply copies? No, caller uploads src directly for 1x. */
void filter_apply_2x(FilterMode mode, const uint8_t *src, int w, int h, uint8_t *dst);

/* Tick/draw brief on-screen toast badge when switching filters with F2. */
void filter_draw_toast(SDL_Renderer *ren);

#endif /* FILTER_H */
