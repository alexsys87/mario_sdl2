#ifndef MODPACK_H
#define MODPACK_H

/*
 * External PNG/BMP/TGA tile-atlas mod pack loader (Variant A: 16x16 tile sheets).
 *
 * Layout under mods/<pack_name>/ (searched next to the exe, then in CWD):
 *   bg.png / spr.png                 - fallback sheets for all themes/palettes
 *   bg_p0.png .. bg_p3.png           - per-palette overrides (all themes)
 *   spr_p0.png .. spr_p3.png
 *   <theme>/bg.png, <theme>/spr.png  - per-theme overrides (ground, underground, castle, water)
 *   <theme>/bg_p0.png .. bg_p3.png   - most specific override
 *   <theme>/spr_p0.png .. spr_p3.png
 *
 * Sheet sizes (16x16 tiles, 256 tiles total):
 *   128x128 -> 1x (8x8 px/tile, RGBA)
 *   256x256 -> 2x HD (16x16 px/tile, RGBA)
 *   512x512 -> 4x HD (32x32 px/tile, RGBA)
 *
 * Toggle live during gameplay with F3 / Shift+F3, or start with --mod <name>.
 */

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

enum {
    MOD_THEME_GROUND = 0,
    MOD_THEME_UNDERGROUND,
    MOD_THEME_CASTLE,
    MOD_THEME_WATER,
    MOD_THEME_COUNT
};

/* Scan mods/ directory for available mod packs. Safe to call once at startup. */
void modpack_init(void);
void modpack_shutdown(void);

/* Selection control: index 0 = ORIGINAL, 1..count-1 = discovered mod packs. */
int modpack_count(void);
int modpack_get_index(void);
const char *modpack_current_name(void);
bool modpack_select_index(int idx);
bool modpack_select_by_name(const char *name);
void modpack_cycle(int dir);

/* Output scale factor required by the active pack: 1 (ORIGINAL or 1x), 2 (2x HD), or 4 (4x HD). */
int modpack_scale(void);

/* Handle F3 / Shift+F3 key presses. Returns true if consumed. */
bool modpack_handle_event(const SDL_Event *ev);

/* Draw one tile from the active mod pack into an RGB24 framebuffer (dw x dh, scale = 1/2/4).
 * Returns true if the active pack supplied a sheet for (theme, table, pal_idx),
 * or false if the caller should fall back to the built-in CHR_ROM tile. */
bool modpack_draw_tile(uint8_t *dst, int dw, int dh, int dst_scale,
                       int theme, int table, int pal_idx, int tile,
                       int x, int y, int flip_h, int flip_v, int clip_y);

/* Draw brief on-screen toast badge after pressing F3. */
void modpack_draw_toast(SDL_Renderer *ren);

#endif /* MODPACK_H */
