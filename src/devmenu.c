/*
 * Developer / Engineering menu for Super Mario Bros. (SDL2 port).
 * Compiled out completely when ENABLE_DEV_MENU is 0.
 *
 * Controls:
 *   F9                 - open / close developer menu
 *   Up / Down (W / S)  - select item
 *   Left / Right (A/D) - change level or toggle option
 *   PageUp / PageDown  - jump between main levels and sublevels (or +/-4 levels)
 *   Enter / Space      - warp to selected level / toggle selected option
 *   Esc                - close developer menu
 */
#include "devmenu.h"

#if ENABLE_DEV_MENU

#include "game.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ level & sublevel list */

typedef struct {
    const char *label;  /* short selector text */
    const char *desc;   /* description line shown under selector */
    uint8_t kind;       /* DEV_WARP_* */
    uint8_t world;
    uint8_t level;
} DevLevelEntry;

static const DevLevelEntry DEV_LEVELS[] = {
    /* Main levels 1-1 .. 8-4 */
    { "1-1 GND",   "MAIN: WORLD 1-1 (GROUND)",      DEV_WARP_MAIN, 1, 1 },
    { "1-2 UND",   "MAIN: WORLD 1-2 (UNDERGROUND)", DEV_WARP_MAIN, 1, 2 },
    { "1-3 GND",   "MAIN: WORLD 1-3 (GROUND)",      DEV_WARP_MAIN, 1, 3 },
    { "1-4 CST",   "MAIN: WORLD 1-4 (CASTLE)",      DEV_WARP_MAIN, 1, 4 },
    { "2-1 GND",   "MAIN: WORLD 2-1 (GROUND)",      DEV_WARP_MAIN, 2, 1 },
    { "2-2 WTR",   "MAIN: WORLD 2-2 (UNDERWATER)",  DEV_WARP_MAIN, 2, 2 },
    { "2-3 GND",   "MAIN: WORLD 2-3 (GROUND)",      DEV_WARP_MAIN, 2, 3 },
    { "2-4 CST",   "MAIN: WORLD 2-4 (CASTLE)",      DEV_WARP_MAIN, 2, 4 },
    { "3-1 GND",   "MAIN: WORLD 3-1 (GROUND)",      DEV_WARP_MAIN, 3, 1 },
    { "3-2 GND",   "MAIN: WORLD 3-2 (GROUND)",      DEV_WARP_MAIN, 3, 2 },
    { "3-3 GND",   "MAIN: WORLD 3-3 (GROUND)",      DEV_WARP_MAIN, 3, 3 },
    { "3-4 CST",   "MAIN: WORLD 3-4 (CASTLE)",      DEV_WARP_MAIN, 3, 4 },
    { "4-1 GND",   "MAIN: WORLD 4-1 (GROUND)",      DEV_WARP_MAIN, 4, 1 },
    { "4-2 UND",   "MAIN: WORLD 4-2 (UNDERGROUND)", DEV_WARP_MAIN, 4, 2 },
    { "4-3 GND",   "MAIN: WORLD 4-3 (GROUND)",      DEV_WARP_MAIN, 4, 3 },
    { "4-4 CST",   "MAIN: WORLD 4-4 (CASTLE)",      DEV_WARP_MAIN, 4, 4 },
    { "5-1 GND",   "MAIN: WORLD 5-1 (GROUND)",      DEV_WARP_MAIN, 5, 1 },
    { "5-2 GND",   "MAIN: WORLD 5-2 (GROUND)",      DEV_WARP_MAIN, 5, 2 },
    { "5-3 GND",   "MAIN: WORLD 5-3 (GROUND)",      DEV_WARP_MAIN, 5, 3 },
    { "5-4 CST",   "MAIN: WORLD 5-4 (CASTLE)",      DEV_WARP_MAIN, 5, 4 },
    { "6-1 GND",   "MAIN: WORLD 6-1 (GROUND)",      DEV_WARP_MAIN, 6, 1 },
    { "6-2 GND",   "MAIN: WORLD 6-2 (GROUND)",      DEV_WARP_MAIN, 6, 2 },
    { "6-3 GND",   "MAIN: WORLD 6-3 (GROUND)",      DEV_WARP_MAIN, 6, 3 },
    { "6-4 CST",   "MAIN: WORLD 6-4 (CASTLE)",      DEV_WARP_MAIN, 6, 4 },
    { "7-1 GND",   "MAIN: WORLD 7-1 (GROUND)",      DEV_WARP_MAIN, 7, 1 },
    { "7-2 WTR",   "MAIN: WORLD 7-2 (UNDERWATER)",  DEV_WARP_MAIN, 7, 2 },
    { "7-3 GND",   "MAIN: WORLD 7-3 (GROUND)",      DEV_WARP_MAIN, 7, 3 },
    { "7-4 CST",   "MAIN: WORLD 7-4 (CASTLE)",      DEV_WARP_MAIN, 7, 4 },
    { "8-1 GND",   "MAIN: WORLD 8-1 (GROUND)",      DEV_WARP_MAIN, 8, 1 },
    { "8-2 GND",   "MAIN: WORLD 8-2 (GROUND)",      DEV_WARP_MAIN, 8, 2 },
    { "8-3 GND",   "MAIN: WORLD 8-3 (GROUND)",      DEV_WARP_MAIN, 8, 3 },
    { "8-4 CST",   "MAIN: WORLD 8-4 (CASTLE)",      DEV_WARP_MAIN, 8, 4 },

    /* Sublevels / bonus / special areas */
    { "1-1 BONUS", "SUB: 1-1 COIN ROOM (UNDERGRD)", DEV_WARP_BONUS,       1, 1 },
    { "1-2 PIPE",  "SUB: PIPE INTRO -> WORLD 1-2",  DEV_WARP_PIPE_INTRO,  1, 2 },
    { "2-2 PIPE",  "SUB: PIPE INTRO -> WORLD 2-2",  DEV_WARP_PIPE_INTRO,  2, 2 },
    { "4-2 PIPE",  "SUB: PIPE INTRO -> WORLD 4-2",  DEV_WARP_PIPE_INTRO,  4, 2 },
    { "7-2 PIPE",  "SUB: PIPE INTRO -> WORLD 7-2",  DEV_WARP_PIPE_INTRO,  7, 2 },
    { "1-2 EXIT",  "SUB: 1-2 EXIT PIPE AREA",       DEV_WARP_EXIT_AREA,   1, 2 },
    { "2-1 CLOUD", "SUB: CLOUD DAY -> BACK TO 2-1", DEV_WARP_CLOUD_DAY,   2, 1 },
    { "5-2 CLOUD", "SUB: CLOUD DAY -> BACK TO 5-2", DEV_WARP_CLOUD_DAY,   5, 2 },
    { "3-1 CLOUD", "SUB: CLOUD NGT -> BACK TO 3-1", DEV_WARP_CLOUD_NIGHT, 3, 1 },
    { "6-2 CLOUD", "SUB: CLOUD NGT -> BACK TO 6-2", DEV_WARP_CLOUD_NIGHT, 6, 2 },
};

#define DEV_MAIN_COUNT  32
#define DEV_LEVEL_COUNT ((int)(sizeof(DEV_LEVELS) / sizeof(DEV_LEVELS[0])))

/* Menu items */
enum {
    ITEM_LEVEL = 0,
    ITEM_GOD,
    ITEM_INF_LIVES,
    ITEM_HIGH_JUMP,
    ITEM_SECRETS,   /* SHOW SECRETS overlay: sits right before HARD MODE */
    ITEM_HARD,
    ITEM_WARP,
    ITEM_COUNT
};

/* ------------------------------------------------------------------ state */

typedef struct {
    bool open;
    bool god_mode;
    bool inf_lives;
    bool high_jump;
    bool show_secrets;
    int cursor;
    int level_sel;
} DevMenuState;

static DevMenuState s_dev;

/* ------------------------------------------------------------------ compact 5x7 ASCII font */

/* Printable ASCII 32 (' ') .. 95 ('_'), 7 rows per glyph, bit 4 = leftmost pixel. */
static const uint8_t FONT_5X7[64][7] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /*   */
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 }, /* ! */
    { 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* " */
    { 0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A }, /* # */
    { 0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04 }, /* $ */
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 }, /* % */
    { 0x08, 0x14, 0x14, 0x08, 0x15, 0x12, 0x0D }, /* & */
    { 0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ' */
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 }, /* ( */
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 }, /* ) */
    { 0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00 }, /* * */
    { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 }, /* + */
    { 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08 }, /* , */
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 }, /* - */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 }, /* . */
    { 0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00 }, /* / */
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, /* 0 */
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 1 */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, /* 2 */
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, /* 3 */
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, /* 4 */
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, /* 5 */
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, /* 6 */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 7 */
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, /* 8 */
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, /* 9 */
    { 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00 }, /* : */
    { 0x00, 0x04, 0x00, 0x00, 0x04, 0x04, 0x08 }, /* ; */
    { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 }, /* < */
    { 0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00 }, /* = */
    { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08 }, /* > */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 }, /* ? */
    { 0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E }, /* @ */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* A */
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, /* B */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, /* C */
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C }, /* D */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, /* E */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, /* F */
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F }, /* G */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* H */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* I */
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C }, /* J */
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, /* K */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, /* L */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, /* M */
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 }, /* N */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* O */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, /* P */
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, /* Q */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, /* R */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, /* S */
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* T */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* U */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* V */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 }, /* W */
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, /* X */
    { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, /* Y */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, /* Z */
    { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E }, /* [ */
    { 0x00, 0x10, 0x08, 0x04, 0x02, 0x01, 0x00 }, /* \ */
    { 0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E }, /* ] */
    { 0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00 }, /* ^ */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F }  /* _ */
};

static void draw_char(SDL_Renderer *ren, char ch, int x, int y,
                      Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    unsigned char c = (unsigned char)ch;
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    if (c < 32 || c > 95) c = ' ';
    const uint8_t *glyph = FONT_5X7[c - 32];
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    for (int row = 0; row < 7; row++) {
        uint8_t bits = glyph[row];
        if (!bits) continue;
        for (int col = 0; col < 5; col++) {
            if (bits & (1u << (4 - col))) {
                SDL_Rect px = { x + col, y + row, 1, 1 };
                SDL_RenderFillRect(ren, &px);
            }
        }
    }
}

static void draw_text(SDL_Renderer *ren, const char *s, int x, int y,
                      Uint8 r, Uint8 g, Uint8 b) {
    for (int i = 0; s[i] != '\0'; i++) {
        draw_char(ren, s[i], x + i * 6, y, r, g, b, 255);
    }
}

static void draw_box(SDL_Renderer *ren, int x, int y, int w, int h,
                     Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(ren, &rc);
}

static void draw_rect(SDL_Renderer *ren, int x, int y, int w, int h,
                      Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderDrawRect(ren, &rc);
}

/* ------------------------------------------------------------------ helpers */

static void sync_level_cursor(const Game *g) {
    if (!g) return;
    if (g->mode == GM_PLAY || g->mode == GM_INTRO || g->mode == GM_DEAD) {
        if (g->cloud_override) {
            for (int i = DEV_MAIN_COUNT; i < DEV_LEVEL_COUNT; i++) {
                int want_kind = (g->cloud_area == 52) ? DEV_WARP_CLOUD_NIGHT : DEV_WARP_CLOUD_DAY;
                if (DEV_LEVELS[i].kind == want_kind && DEV_LEVELS[i].world == g->world) {
                    s_dev.level_sel = i;
                    return;
                }
            }
        } else if (g->lvl && g->lvl->grid_off == PIPE_INTRO_LEVEL.grid_off) {
            for (int i = DEV_MAIN_COUNT; i < DEV_LEVEL_COUNT; i++) {
                if (DEV_LEVELS[i].kind == DEV_WARP_PIPE_INTRO && DEV_LEVELS[i].world == g->world) {
                    s_dev.level_sel = i;
                    return;
                }
            }
        } else if (g->lvl && g->lvl->grid_off == BONUS_LEVEL.grid_off) {
            for (int i = DEV_MAIN_COUNT; i < DEV_LEVEL_COUNT; i++) {
                if (DEV_LEVELS[i].kind == DEV_WARP_BONUS) {
                    s_dev.level_sel = i;
                    return;
                }
            }
        } else {
            int idx = (g->world - 1) * 4 + (g->level - 1);
            if (idx >= 0 && idx < DEV_MAIN_COUNT) {
                s_dev.level_sel = idx;
            }
        }
    }
}

static void warp_selected(Game *g) {
    if (!g) return;
    const DevLevelEntry *e = &DEV_LEVELS[s_dev.level_sel];
    game_dev_warp(g, e->kind, e->world, e->level);
    s_dev.open = false;
}

static void adjust_item(Game *g, int dir) {
    switch (s_dev.cursor) {
    case ITEM_LEVEL:
        s_dev.level_sel += dir;
        if (s_dev.level_sel < 0) s_dev.level_sel = DEV_LEVEL_COUNT - 1;
        if (s_dev.level_sel >= DEV_LEVEL_COUNT) s_dev.level_sel = 0;
        break;
    case ITEM_GOD:
        s_dev.god_mode = !s_dev.god_mode;
        break;
    case ITEM_INF_LIVES:
        devmenu_set_inf_lives(!s_dev.inf_lives);
        if (s_dev.inf_lives && g) {
            int pl = g->cur_player & 1;
            if (g->lives[pl] < 3) g->lives[pl] = 3;
        }
        break;
    case ITEM_HIGH_JUMP:
        s_dev.high_jump = !s_dev.high_jump;
        break;
    case ITEM_SECRETS:
        s_dev.show_secrets = !s_dev.show_secrets;
        break;
    case ITEM_HARD:
        if (g) {
            g->hard_mode = !g->hard_mode;
            /* reload the current main level so the hard-mode enemy objects (SecondaryHardMode
             * / PrimaryHardMode: extra firebars, Podoboos, ...) appear or disappear at once */
            if (g->mode == GM_PLAY || g->mode == GM_INTRO)
                game_dev_warp(g, DEV_WARP_MAIN, g->world, g->level);
        }
        break;
    default:
        break;
    }
}

static void activate_item(Game *g) {
    switch (s_dev.cursor) {
    case ITEM_LEVEL:
    case ITEM_WARP:
        warp_selected(g);
        break;
    case ITEM_GOD:
        s_dev.god_mode = !s_dev.god_mode;
        break;
    case ITEM_INF_LIVES:
        devmenu_set_inf_lives(!s_dev.inf_lives);
        if (s_dev.inf_lives && g) {
            int pl = g->cur_player & 1;
            if (g->lives[pl] < 3) g->lives[pl] = 3;
        }
        break;
    case ITEM_HIGH_JUMP:
        s_dev.high_jump = !s_dev.high_jump;
        break;
    case ITEM_SECRETS:
        s_dev.show_secrets = !s_dev.show_secrets;
        break;
    case ITEM_HARD:
        if (g) {
            g->hard_mode = !g->hard_mode;
            if (g->mode == GM_PLAY || g->mode == GM_INTRO)
                game_dev_warp(g, DEV_WARP_MAIN, g->world, g->level);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ public API */

bool devmenu_handle_event(const SDL_Event *ev, Game *g) {
    if (!ev) return false;

    if (ev->type == SDL_KEYDOWN) {
        SDL_Keycode sym = ev->key.keysym.sym;
        bool rep = (ev->key.repeat != 0);

        if (sym == SDLK_F9 && !rep) {
            s_dev.open = !s_dev.open;
            if (s_dev.open) {
                sync_level_cursor(g);
            }
            return true;
        }

        if (!s_dev.open) return false;

        if (sym == SDLK_ESCAPE && !rep) {
            s_dev.open = false;
            return true;
        }

        if (sym == SDLK_UP || sym == SDLK_w) {
            s_dev.cursor--;
            if (s_dev.cursor < 0) s_dev.cursor = ITEM_COUNT - 1;
            return true;
        }
        if (sym == SDLK_DOWN || sym == SDLK_s) {
            s_dev.cursor++;
            if (s_dev.cursor >= ITEM_COUNT) s_dev.cursor = 0;
            return true;
        }
        if (sym == SDLK_LEFT || sym == SDLK_a) {
            adjust_item(g, -1);
            return true;
        }
        if (sym == SDLK_RIGHT || sym == SDLK_d) {
            adjust_item(g, 1);
            return true;
        }
        if (sym == SDLK_PAGEUP) {
            if (s_dev.level_sel >= DEV_MAIN_COUNT) {
                s_dev.level_sel = 0;
            } else {
                s_dev.level_sel -= 4;
                if (s_dev.level_sel < 0) s_dev.level_sel = DEV_MAIN_COUNT;
            }
            s_dev.cursor = ITEM_LEVEL;
            return true;
        }
        if (sym == SDLK_PAGEDOWN) {
            if (s_dev.level_sel < DEV_MAIN_COUNT) {
                s_dev.level_sel = DEV_MAIN_COUNT;
            } else {
                s_dev.level_sel = 0;
            }
            s_dev.cursor = ITEM_LEVEL;
            return true;
        }
        if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER || sym == SDLK_SPACE) && !rep) {
            activate_item(g);
            return true;
        }
        /* Consume all other key presses while menu is open. */
        return true;
    }

    if (s_dev.open && ev->type == SDL_KEYUP) {
        return true;
    }

    return false;
}

bool devmenu_is_open(void) {
    return s_dev.open;
}

/* ------------------------------------------------------------------ SHOW SECRETS overlay */

/* 12x12 item badges, one character per pixel; '.' = transparent.  Colours come from
 * icon_pixel_color(): k outline, r red, g green, w white, c cream, o orange, y yellow,
 * b pale yellow.  The 1-UP mushroom reuses ICON_MUSHROOM with a green cap and outline. */
static const char *const ICON_MUSHROOM[12] = {
    "............",
    "...kkkkkk...",
    "..krrrrrrk..",
    ".krrwwrrrrk.",
    ".krrwwrrrrk.",
    "krrrrrrwwrrk",
    "krrrrrrwwrrk",
    "kkkkkkkkkkkk",
    "..kcccccck..",
    "..kcwccwck..",
    "..kcccccck..",
    "...kkkkkk..."
};

static const char *const ICON_FLOWER[12] = {
    "............",
    "...kkkkkk...",
    "..kooooook..",
    ".koorrrrook.",
    ".koooyyoook.",
    ".koorrrrook.",
    "..kooooook..",
    "...kkggkk...",
    "....kggk....",
    "....kggk....",
    ".kggggggggk.",
    "..kkkggkkk.."
};

static const char *const ICON_STAR[12] = {
    "............",
    ".....kk.....",
    "....kyyk....",
    "....kyyk....",
    ".kkkyyyykkk.",
    ".kyyyyyyyyk.",
    "..kyyyyyyk..",
    "...kyyyyk...",
    "..kyyyyyyk..",
    ".kyyykkyyyk.",
    ".kyyk..kyyk.",
    "..kk....kk.."
};

static const char *const ICON_COIN[12] = {
    "............",
    ".....kk.....",
    "....kbyk....",
    "...kbyyyk...",
    "...kbyyok...",
    "...kbyyok...",
    "...kbyyok...",
    "...kbyyok...",
    "...kyyyyk...",
    "....kyyk....",
    ".....kk.....",
    "............"
};

static const char *const ICON_SPROUT[12] = {
    "............",
    "...kk..kk...",
    "..kggkkggk..",
    ".kggggggggk.",
    ".kggkggkggk.",
    "..kkkggkkk..",
    "....kggk....",
    "....kggk....",
    "....kggk....",
    "....kggk....",
    "...kggggk...",
    "...kkkkkk..."
};

/* 9x9 arrow bitmaps: '#' = filled. */
static const char *const ARROW_DOWN[9] = {
    "...###...",
    "...###...",
    "...###...",
    "...###...",
    "#########",
    ".#######.",
    "..#####..",
    "...###...",
    "....#...."
};

static const char *const ARROW_RIGHT[9] = {
    "....#....",
    "....##...",
    "....###..",
    "########.",
    "#########",
    "########.",
    "....###..",
    "....##...",
    "....#...."
};

static const char *const ARROW_UP[9] = {
    "....#....",
    "...###...",
    "..#####..",
    ".#######.",
    "#########",
    "...###...",
    "...###...",
    "...###...",
    "...###..."
};

static const char *const ARROW_LEFT[9] = {
    "....#....",
    "...##....",
    "..###....",
    ".########",
    "#########",
    ".########",
    "..###....",
    "...##....",
    "....#...."
};

static bool icon_pixel_color(char ch, bool oneup, Uint8 *r, Uint8 *g, Uint8 *b) {
    switch (ch) {
    case 'k':
        if (oneup) { *r = 12; *g = 52; *b = 20; }
        else       { *r = 24; *g = 16; *b = 24; }
        return true;
    case 'r':
        if (oneup) { *r = 64; *g = 208; *b = 72; }   /* 1-UP mushroom: green cap */
        else       { *r = 236; *g = 56; *b = 48; }
        return true;
    case 'g': *r = 72;  *g = 208; *b = 72;  return true;
    case 'w': *r = 255; *g = 248; *b = 232; return true;
    case 'c': *r = 248; *g = 208; *b = 152; return true;
    case 'o': *r = 248; *g = 144; *b = 32;  return true;
    case 'y': *r = 255; *g = 224; *b = 64;  return true;
    case 'b': *r = 255; *g = 248; *b = 176; return true;
    default: return false;
    }
}

/* Draw one 12x12 icon; runs of the same colour are filled as a single rectangle. */
static void draw_icon(SDL_Renderer *ren, const char *const *icon, int x, int y, bool oneup) {
    for (int r = 0; r < 12; r++) {
        const char *row = icon[r];
        int c = 0;
        while (row[c] != '\0') {
            char ch = row[c];
            int len = 1;
            while (row[c + len] == ch) len++;
            Uint8 cr, cg, cb;
            if (ch != '.' && icon_pixel_color(ch, oneup, &cr, &cg, &cb)) {
                SDL_SetRenderDrawColor(ren, cr, cg, cb, 255);
                SDL_Rect px = { x + c, y + r, len, 1 };
                SDL_RenderFillRect(ren, &px);
            }
            c += len;
        }
    }
}

/* Draw a 9x9 arrow centred on (cx, cy) with a 1-px dark outline, so it stays readable over
 * sky, bricks, black underground and water alike. */
static void draw_arrow(SDL_Renderer *ren, const char *const *pat, int cx, int cy) {
    static const int nbx[8] = { -1, 1, 0, 0, -1, 1, -1, 1 };
    static const int nby[8] = { 0, 0, -1, 1, -1, -1, 1, 1 };
    const int ox = cx - 4, oy = cy - 4;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) SDL_SetRenderDrawColor(ren, 16, 16, 24, 255);
        else SDL_SetRenderDrawColor(ren, 255, 228, 64, 255);
        int count = (pass == 0) ? 8 : 1;
        for (int r = 0; r < 9; r++) {
            for (int c = 0; c < 9; c++) {
                if (pat[r][c] != '#') continue;
                for (int k = 0; k < count; k++) {
                    SDL_Rect px = { ox + c + (pass == 0 ? nbx[k] : 0),
                                    oy + r + (pass == 0 ? nby[k] : 0), 1, 1 };
                    SDL_RenderFillRect(ren, &px);
                }
            }
        }
    }
}

int devmenu_secret_marks(const Game *g, DevSecretMark *out, int max) {
    if (!g || !out || max <= 0) return 0;
    if (!g->lvl || (g->mode != GM_PLAY && g->mode != GM_DEAD)) return 0;
    const int cam = (int)floorf(g->cam_x);
    int n = 0;
    for (int c = 0; c < g->width && n < max; c++) {
        int sx = c * TS - cam;
        if (sx <= -TS || sx >= SCREEN_W) continue;
        for (int r = 0; r < MAX_ROWS && n < max; r++) {
            int idx = c * MAX_ROWS + r;
            uint8_t ct = g->cell[idx], cont = g->content[idx];
            if (cont == ITEM_NONE) continue;
            /* Only blocks that still hide something: question blocks, brick item blocks,
             * multi-coin bricks and the invisible hidden blocks (CT_HIDDEN).  A used block
             * (CT_USED) or a broken brick keeps no secret even if content[] was left over. */
            if (ct != CT_QUESTION && ct != CT_BRICK_ITEM && ct != CT_COIN_BRICK && ct != CT_HIDDEN)
                continue;
            /* A question block that only holds one coin is not marked ("?" already tells what
             * it is).  Coins are still shown where they are a real secret: inside multi-coin
             * bricks (CT_COIN_BRICK) and in the invisible coin blocks floating in the air
             * (CT_HIDDEN).  Other question-block items (mushroom / flower, star, 1-UP) stay. */
            if (ct == CT_QUESTION && cont == ITEM_COIN)
                continue;
            DevSecretMark *m = &out[n++];
            m->sx = sx;
            m->sy = HUD_H + r * TS;
            m->cell = ct;
            /* What will actually pop out: a super mushroom block yields a Fire Flower while
             * Mario is big/fiery (hit_block_from_below: big ? ITEM_FLOWER : ITEM_MUSHROOM). */
            m->content = (cont == ITEM_MUSHROOM && g->p.power > 0) ? ITEM_FLOWER : cont;
        }
    }
    return n;
}

/* World 8-4's main area (grid 101): the four trap pipes (cols 51/132/212/266) reload 8-4 page 1.
 * They are marked as RESET triggers by devmenu_maze_hints() instead of getting a gold pipe arrow. */
static bool dev_is_84_main(const Game *g) {
    return g && g->lvl && g->lvl->grid_off == LEVELS[31].grid_off;
}

static bool dev_is_84_trap_pipe(int col) {
    return col == 51 || col == 132 || col == 212 || col == 266;
}

int devmenu_pipe_arrows(const Game *g, DevPipeArrow *out, int max) {
    if (!g || !out || max <= 0) return 0;
    if (!g->lvl || (g->mode != GM_PLAY && g->mode != GM_DEAD)) return 0;
    const int cam = (int)floorf(g->cam_x);
    int n = 0;
    /* Vertical enterable pipes (bonus coin rooms 1-1/1-2/5-2/6-2, the 8-4 pipe route):
     * stand on top and press Down.  Arrow: centre of the 2-tile pipe, pipe top. */
    for (int i = 0; i < g->n_enter_pipes && n < max; i++) {
        const EnterPipe *ep = &g->enter_pipes[i];
        if (dev_is_84_main(g) && dev_is_84_trap_pipe((int)ep->col)) continue;
        int sx = ((int)ep->col + 1) * TS - cam;
        if (sx < -8 || sx > SCREEN_W + 8) continue;
        out[n].sx = sx; out[n].sy = HUD_H + (int)ep->row * TS; out[n].dir = 0; n++;
    }
    /* Warp-room pipes (1-2 warp zone 4-3-2, 4-2 surface 8-7-6, 4-2 ceiling room 5): same Down
     * entry; columns mirror the warp-pipe selection in game_tick (PlayerBGCollision).
     * Note: LEVELS[] and the special level structs are static copies per translation unit, so
     * the current area is identified by its unique grid_off, never by a pointer comparison. */
    if (g->warp_zone && n < max) {
        static const int WARP_PIPE_COL[3] = { 178, 182, 186 };
        static const int WARP47_PIPE_COL[3] = { 50, 54, 58 };
        static const int WARP42_PIPE_COL[3] = { 214, 214, 214 };
        bool is_vine47 = (g->lvl->grid_off == VINE_LEVEL_47.grid_off);
        int is42 = (g->world == 4 && g->level == 2 && !is_vine47);
        const int *wpc = is_vine47 ? WARP47_PIPE_COL
                       : is42 ? WARP42_PIPE_COL : WARP_PIPE_COL;
        for (int i = 0; i < 3 && n < max; i++) {
            if (game_warp_number(g, i) < 1) continue;   /* unused $24 slot: not enterable */
            int sx = (wpc[i] + 1) * TS - cam;
            if (sx < -8 || sx > SCREEN_W + 8) continue;
            out[n].sx = sx; out[n].sy = HUD_H + 8 * TS; out[n].dir = 0; n++;
        }
    }
    /* Sideways pipes: walk (or swim) right into the mouth.  Arrow: left of the mouth, at the
     * mouth's vertical centre.  The mouth is two tiles tall in every case. */
    int side_sx, side_sy;
    if (g->has_exit_pipe && g->exit_pipe_col > 0) {
        /* 1-2 / 4-2 exit pipe on the tower: rows 6-7. */
        side_sx = g->exit_pipe_col * TS - cam;
        side_sy = HUD_H + g->exit_pipe_row * TS + TS;
        if (n < max && side_sx - 7 >= -8 && side_sx - 7 <= SCREEN_W + 8) {
            out[n].sx = side_sx; out[n].sy = side_sy; out[n].dir = 1; n++;
        }
    }
    if (g->lvl->grid_off == BONUS_LEVEL.grid_off) {
        /* Coin room exit pipe: local columns 13..15 (world columns room*32 + 13..15), rows 9-10. */
        int room = g->bonus_room;
        if (room < 0 || room > 4) room = 0;
        side_sx = (room * 32 + 13) * TS - cam;
        side_sy = HUD_H + 9 * TS + TS;
    } else if (g->lvl->grid_off == WATER_BONUS_LEVEL.grid_off) {
        side_sx = 62 * TS - cam;            /* underwater coin room: col 62, rows 5-6 */
        side_sy = HUD_H + 5 * TS + TS;
    } else if (g->lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off) {
        side_sx = 68 * TS - cam;            /* 8-4 underwater tunnel: col 68, rows 5-6 */
        side_sy = HUD_H + 5 * TS + TS;
    } else {
        return n;
    }
    if (n < max && side_sx - 7 >= -8 && side_sx - 7 <= SCREEN_W + 8) {
        out[n].sx = side_sx; out[n].sy = side_sy; out[n].dir = 1; n++;
    }
    return n;
}

/* ---------------------------------------------------------- maze hints (4-4 / 7-4 / 8-4) */

enum { MDIR_DOWN = 0, MDIR_RIGHT = 1, MDIR_UP = 2, MDIR_LEFT = 3 };
enum { MHINT_GO = 0, MHINT_RESET = 1 };

static void maze_hint_add(DevMazeHint *out, int max, int *n, int sx, int sy,
                          uint8_t dir, uint8_t kind) {
    if (*n >= max) return;
    out[*n].sx = sx; out[*n].sy = sy; out[*n].dir = dir; out[*n].kind = kind;
    (*n)++;
}

/* gold route arrow centred on screen pixel `wx` (culled when off screen) */
static void maze_go(DevMazeHint *out, int max, int *n, int cam, int wx, int wy, uint8_t dir) {
    int sx = wx - cam;
    if (sx < -4 || sx > SCREEN_W + 3) return;   /* at least one pixel of the 9x9 arrow on screen */
    maze_hint_add(out, max, n, sx, wy, dir, MHINT_GO);
}

/* red RESET tag for a visible physical trigger (8-4 trap pipe): no clamping, just cull */
static void maze_reset_at(DevMazeHint *out, int max, int *n, int cam, int wx, int wy) {
    int sx = wx - cam;
    if (sx < 18 || sx > SCREEN_W - 18) return;
    maze_hint_add(out, max, n, sx, wy, MDIR_DOWN, MHINT_RESET);
}

/* pending 4-4 / 7-4 loop check: the renderer fires it when its front column reaches
 * `col` (physical column = col + loop_shift), i.e. while the check column is still beyond
 * the right screen edge; pin a RESET tag to the right edge at the height of the platform the
 * check wants (feet y). */
static void maze_loop_reset(DevMazeHint *out, int max, int *n, int cam,
                            int col, int feet, int shift_px) {
    int sx = (col * TS + shift_px) - cam;
    if (sx > SCREEN_W - 18) sx = SCREEN_W - 18;
    if (sx < 18) sx = 18;
    maze_hint_add(out, max, n, sx, feet - 14, MDIR_DOWN, MHINT_RESET);
}

int devmenu_maze_hints(const Game *g, DevMazeHint *out, int max) {
    if (!g || !out || max <= 0) return 0;
    if (!g->lvl || (g->mode != GM_PLAY && g->mode != GM_DEAD)) return 0;
    const int cam = (int)floorf(g->cam_x);
    int n = 0;

    /* ---- 4-4: page-5 check wants the row-4 platform (feet 96), page-9 check the row-11
     * bottom floor (feet 208).  All maze columns shift by g->loop_shift after a loopback. ---- */
    if (g->world == 4 && g->level == 4 && g->lvl->grid_off == LEVELS[15].grid_off) {
        const int shpx = g->loop_shift * TS;
        if (g->loop44 == 0) {
            maze_loop_reset(out, max, &n, cam, 5 * 16, 96, shpx);
            /* stepping blocks 25/27/29/31/33 and upper mass 35-74: jump up at col 25, run right */
            maze_go(out, max, &n, cam, 25 * TS + 8 + shpx, 96 - 8, MDIR_UP);
            static const int c0[4] = { 31, 42, 54, 66 };
            for (int i = 0; i < 4; i++)
                maze_go(out, max, &n, cam, c0[i] * TS + 8 + shpx, 96 - 8, MDIR_RIGHT);
        } else if (g->loop44 == 1) {
            maze_loop_reset(out, max, &n, cam, 9 * 16, 208, shpx);
            /* drop off the end of the upper mass (col 74), run right on the bottom floor
             * under the row-8 slab 95-143 */
            maze_go(out, max, &n, cam, 75 * TS + 8 + shpx, 120, MDIR_DOWN);
            static const int c1[3] = { 100, 115, 130 };
            for (int i = 0; i < 3; i++)
                maze_go(out, max, &n, cam, c1[i] * TS + 8 + shpx, 208 - 8, MDIR_RIGHT);
        } else {
            /* maze passed: run to the slabs (152-159) and the bridge (160-172) -> axe */
            maze_go(out, max, &n, cam, 138 * TS + 8 + shpx, 208 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 148 * TS + 8 + shpx, 208 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 152 * TS + 8 + shpx, 160 - 8, MDIR_UP);
            maze_go(out, max, &n, cam, 154 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 163 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 170 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
        }
        return n;
    }

    /* ---- 7-4: two groups of three sequential checks (pages 4/5/6 then 8/9/10) with the
     * required feet heights 208/160/96 then 96/160/96. ---- */
    if (g->world == 7 && g->level == 4 && g->lvl->grid_off == LEVELS[27].grid_off) {
        const int shpx = g->loop_shift * TS;
        if (g->loop74_stage < 2) {
            int idx = g->loop74_stage * 3 + g->loop74_tries;
            if (idx < 0 || idx > 5) idx = 5;
            static const int P[6] = { 4, 5, 6, 8, 9, 10 };
            static const int FEET[6] = { 208, 160, 96, 96, 160, 96 };
            maze_loop_reset(out, max, &n, cam, P[idx] * 16, FEET[idx], shpx);
            if (idx == 0) {
                static const int c[3] = { 40, 48, 56 };
                for (int i = 0; i < 3; i++)
                    maze_go(out, max, &n, cam, c[i] * TS + 8 + shpx, 200, MDIR_RIGHT);
            } else if (idx == 1) {
                maze_go(out, max, &n, cam, 54 * TS + 8 + shpx, 160 - 8, MDIR_UP);
                maze_go(out, max, &n, cam, 58 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
                maze_go(out, max, &n, cam, 64 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
            } else if (idx == 2) {
                maze_go(out, max, &n, cam, 68 * TS + 8 + shpx, 136, MDIR_UP);
                maze_go(out, max, &n, cam, 78 * TS + 8 + shpx, 96 - 8, MDIR_RIGHT);
                maze_go(out, max, &n, cam, 88 * TS + 8 + shpx, 96 - 8, MDIR_RIGHT);
            } else if (idx == 3) {
                static const int c[3] = { 86, 100, 112 };
                for (int i = 0; i < 3; i++)
                    maze_go(out, max, &n, cam, c[i] * TS + 8 + shpx, 96 - 8, MDIR_RIGHT);
            } else if (idx == 4) {
                maze_go(out, max, &n, cam, 122 * TS + 8 + shpx, 132, MDIR_DOWN);
                maze_go(out, max, &n, cam, 126 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
                maze_go(out, max, &n, cam, 130 * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
            } else {
                maze_go(out, max, &n, cam, 130 * TS + 8 + shpx, 136, MDIR_UP);
                static const int c[3] = { 134, 143, 150 };
                for (int i = 0; i < 3; i++)
                    maze_go(out, max, &n, cam, c[i] * TS + 8 + shpx, 96 - 8, MDIR_RIGHT);
            }
        } else {
            /* all six checks passed: slabs 163-191 and the bridge 192-204 to the axe */
            static const int c[4] = { 156, 170, 184, 196 };
            for (int i = 0; i < 4; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8 + shpx, 160 - 8, MDIR_RIGHT);
        }
        return n;
    }

    /* ---- 8-4: pipe maze; each 4-page section leads to the next forward pipe, the trap
     * pipes 51/132/212/266 reload page 1 (RESET).  Pages: 0-6 start -> pipe 81; 7-11 pipe
     * 115 -> hanging pipe 152; 12-15 pipe 195 -> pipe 228; 16+ final bridge section. ---- */
    if (g->world == 8 && g->level == 4) {
        if (g->lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off) {
            /* underwater tunnel: swim right to the sideways water pipe col 68 rows 5-6 */
            static const int c[5] = { 12, 24, 36, 48, 60 };
            for (int i = 0; i < 5; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8, 120, MDIR_RIGHT);
            return n;
        }
        if (g->lvl->grid_off != LEVELS[31].grid_off) return 0;
        /* trap pipes: red RESET tag above the pipe mouth */
        static const struct { int col, row; } TRAP[4] = {
            { 51, 9 }, { 132, 9 }, { 212, 5 }, { 266, 9 }
        };
        for (int i = 0; i < 4; i++)
            maze_reset_at(out, max, &n, cam, (TRAP[i].col + 1) * TS,
                          HUD_H + TRAP[i].row * TS - 14);
        int page = cam / 256;
        if (page < 7) {
            /* start section -> pipe 81: floor 13/28/44/58, pillar 62-65 top 160, ledge 75-80 */
            static const int c[4] = { 13, 28, 44, 58 };
            for (int i = 0; i < 4; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8, 208 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 64 * TS + 8, 160 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 77 * TS + 8, 160 - 8, MDIR_RIGHT);
        } else if (page < 12) {
            /* pipe 115 section -> hanging pipe 152: run right on the floor to the hidden
             * coin block col 150 row 7, then jump up */
            static const int c[4] = { 117, 128, 138, 147 };
            for (int i = 0; i < 4; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8, 208 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 150 * TS + 8, 136, MDIR_UP);
        } else if (page < 16) {
            /* pipe 195 section -> pipe 228: pillar 198-203, pipe 204, blocks 214-219,
             * blocks 224-227 */
            static const int c[4] = { 200, 209, 217, 226 };
            for (int i = 0; i < 4; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8, 160 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 204 * TS + 8, 120, MDIR_UP);
        } else {
            /* final section: pipe 259 -> trap pipe 266 -> blocks 282-287 -> bridge 288-300
             * -> axe platform 301-303 */
            maze_go(out, max, &n, cam, 262 * TS + 8, 208 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 272 * TS + 8, 208 - 8, MDIR_RIGHT);
            static const int c[3] = { 284, 292, 298 };
            for (int i = 0; i < 3; i++)
                maze_go(out, max, &n, cam, c[i] * TS + 8, 160 - 8, MDIR_RIGHT);
            maze_go(out, max, &n, cam, 302 * TS + 8, 144 - 8, MDIR_RIGHT);
        }
        return n;
    }
    return 0;
}

static void draw_secret_mark(SDL_Renderer *ren, const DevSecretMark *m) {
    const int x = m->sx, y = m->sy;
    if (m->cell == CT_HIDDEN) {
        /* Hidden blocks are invisible in the level itself: frame the whole 16x16 cell with a
         * dashed gold outline (2 px on / 2 px off) so it is clear where the block floats. */
        SDL_SetRenderDrawColor(ren, 255, 212, 72, 255);
        for (int k = 0; k < 16; k += 4) {
            SDL_Rect top = { x + k, y, 2, 1 };
            SDL_Rect bot = { x + k, y + 15, 2, 1 };
            SDL_Rect lft = { x, y + k, 1, 2 };
            SDL_Rect rgt = { x + 15, y + k, 1, 2 };
            SDL_RenderFillRect(ren, &top);
            SDL_RenderFillRect(ren, &bot);
            SDL_RenderFillRect(ren, &lft);
            SDL_RenderFillRect(ren, &rgt);
        }
    }
    /* 14x14 badge in the middle of the block: dark backing + gold frame + item icon. */
    draw_box(ren, x + 1, y + 1, 14, 14, 8, 10, 24, 210);
    draw_rect(ren, x + 1, y + 1, 14, 14, 255, 208, 64, 255);
    const char *const *icon = NULL;
    bool oneup = false;
    switch (m->content) {
    case ITEM_MUSHROOM: icon = ICON_MUSHROOM; break;
    case ITEM_FLOWER:   icon = ICON_FLOWER; break;
    case ITEM_1UP:      icon = ICON_MUSHROOM; oneup = true; break;
    case ITEM_STAR:     icon = ICON_STAR; break;
    case ITEM_COIN:     icon = ICON_COIN; break;
    case ITEM_VINE:     icon = ICON_SPROUT; break;
    default: break;
    }
    if (icon) draw_icon(ren, icon, x + 2, y + 2, oneup);
}

static void draw_pipe_arrow(SDL_Renderer *ren, const DevPipeArrow *a, int bob) {
    if (a->dir == 0) {
        /* Down arrow hovering over the pipe top (bobs 1 px while the game runs). */
        int cy = a->sy - 7 - bob;
        if (cy - 5 < HUD_H) cy = HUD_H + 5;
        draw_arrow(ren, ARROW_DOWN, a->sx, cy);
    } else {
        /* Right arrow just left of the mouth opening. */
        draw_arrow(ren, ARROW_RIGHT, a->sx - 7, a->sy);
    }
}

static void draw_maze_hint(SDL_Renderer *ren, const DevMazeHint *h, int bob) {
    if (h->kind == MHINT_GO) {
        const char *const *pat = (h->dir == MDIR_DOWN) ? ARROW_DOWN
                                 : (h->dir == MDIR_RIGHT) ? ARROW_RIGHT
                                 : (h->dir == MDIR_UP) ? ARROW_UP : ARROW_LEFT;
        draw_arrow(ren, pat, h->sx, h->sy - bob);
    } else {
        /* red RESET tag (36x11 box + 7-px font text) centred on (sx, sy) */
        int x = h->sx - 18, y = h->sy - 5;
        draw_box(ren, x, y, 36, 11, 44, 8, 12, 230);
        draw_rect(ren, x, y, 36, 11, 255, 72, 64, 255);
        draw_text(ren, "RESET", x + 3, y + 2, 255, 224, 96);
    }
}

/* Draw the SHOW SECRETS overlay over the current frame (before the menu panel / dim). */
static void render_secrets(SDL_Renderer *ren, const Game *g) {
    /* At most 16 columns x 13 rows of cells are visible on a 256x240 screen. */
    DevSecretMark marks[224];
    int nm = devmenu_secret_marks(g, marks, 224);
    for (int i = 0; i < nm; i++) draw_secret_mark(ren, &marks[i]);
    DevPipeArrow arrows[16];
    int na = devmenu_pipe_arrows(g, arrows, 16);
    int bob = (g->tick / 8) & 1;
    for (int i = 0; i < na; i++) draw_pipe_arrow(ren, &arrows[i], bob);
    DevMazeHint hints[32];
    int nh = devmenu_maze_hints(g, hints, 32);
    for (int i = 0; i < nh; i++) draw_maze_hint(ren, &hints[i], bob);
}

void devmenu_render(SDL_Renderer *ren, const Game *g) {
    if (!ren) return;

    if (s_dev.show_secrets) render_secrets(ren, g);

    if (!s_dev.open) {
        /* Small non-intrusive badge showing which cheats are currently active. */
        char badge[24];
        badge[0] = '\0';
        if (s_dev.god_mode)  strcat(badge, "GOD ");
        if (s_dev.inf_lives) strcat(badge, "INF ");
        if (s_dev.high_jump) strcat(badge, "JMP ");
        if (s_dev.show_secrets) strcat(badge, "SEC ");
        if (g && g->hard_mode) strcat(badge, "HARD ");
        size_t len = strlen(badge);
        while (len > 0 && badge[len - 1] == ' ') badge[--len] = '\0';
        if (len > 0) {
            int bw = (int)len * 6 + 6;
            int bx = SCREEN_W - bw - 3;
            int by = SCREEN_H - 14;
            draw_box(ren, bx, by, bw, 11, 8, 12, 28, 238);
            draw_rect(ren, bx, by, bw, 11, 255, 208, 64, 255);
            draw_text(ren, badge, bx + 3, by + 2, 255, 228, 96);
        }
        return;
    }

    /* Dim background behind the menu box. */
    draw_box(ren, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 0, 140);

    const int bx = 14;
    const int by = 34;
    const int bw = 228;
    const int bh = 190;
    const int tx = bx + 10;

    /* Panel + retro double border. */
    draw_box(ren, bx, by, bw, bh, 12, 16, 38, 240);
    draw_rect(ren, bx, by, bw, bh, 255, 208, 64, 255);
    draw_rect(ren, bx + 2, by + 2, bw - 4, bh - 4, 96, 144, 255, 220);

    /* Title bar. */
    draw_box(ren, bx + 3, by + 3, bw - 6, 15, 28, 46, 110, 255);
    draw_text(ren, "DEV MENU", tx, by + 7, 255, 224, 96);
    draw_text(ren, "[F9] CLOSE", bx + bw - 69, by + 7, 190, 210, 255);

    /* Current game info line (top-right inside content or under title). */
    if (g) {
        char info[36];
        const char *tag = "MAIN";
        if (g->cloud_override) tag = "CLOUD";
        else if (g->lvl && g->lvl->grid_off == BONUS_LEVEL.grid_off) tag = "BONUS";
        else if (g->lvl && g->lvl->grid_off == PIPE_INTRO_LEVEL.grid_off) tag = "PIPE";
        int pl = g->cur_player & 1;
        snprintf(info, sizeof(info), "NOW:%d-%d(%s) LIVES:%d", g->world, g->level, tag, g->lives[pl]);
        draw_text(ren, info, tx, by + 23, 150, 175, 210);
    }

    draw_box(ren, bx + 6, by + 33, bw - 12, 1, 70, 96, 160, 200);

    const DevLevelEntry *cur_lvl = &DEV_LEVELS[s_dev.level_sel];

    /* Helper Y positions for the selectable rows: level + 4 cheat toggles, the SHOW SECRETS
     * toggle right before HARD MODE, then the warp button. */
    const int y_level  = by + 40;
    const int y_desc   = by + 53;
    const int y_god    = by + 69;
    const int y_inf    = by + 84;
    const int y_jump   = by + 99;
    const int y_secret = by + 114;
    const int y_hard   = by + 129;
    const int y_warp   = by + 146;

    /* Row 0: Level / sublevel selector. */
    if (s_dev.cursor == ITEM_LEVEL) {
        draw_box(ren, bx + 5, y_level - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_level, 255, 224, 96);
    }
    draw_text(ren, "LEVEL", tx + 6, y_level, 240, 244, 255);
    {
        char sel[24];
        int l = (int)strlen(cur_lvl->label);
        int pad = (9 - l);
        int lpad = pad > 0 ? pad / 2 : 0;
        int rpad = pad > 0 ? (pad - lpad) : 0;
        snprintf(sel, sizeof(sel), "< %*s%s%*s >", lpad, "", cur_lvl->label, rpad, "");
        Uint8 cr = (cur_lvl->kind == DEV_WARP_MAIN) ? 140 : 255;
        Uint8 cg = (cur_lvl->kind == DEV_WARP_MAIN) ? 245 : 196;
        Uint8 cb = (cur_lvl->kind == DEV_WARP_MAIN) ? 170 : 96;
        draw_text(ren, sel, bx + bw - 92, y_level, cr, cg, cb);
    }
    draw_text(ren, cur_lvl->desc, tx + 6, y_desc, 168, 212, 255);

    /* Divider before cheats. */
    draw_box(ren, bx + 6, by + 64, bw - 12, 1, 70, 96, 160, 160);

    /* Row 1: God Mode. */
    if (s_dev.cursor == ITEM_GOD) {
        draw_box(ren, bx + 5, y_god - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_god, 255, 224, 96);
    }
    draw_text(ren, "GOD MODE", tx + 6, y_god, 240, 244, 255);
    if (s_dev.god_mode) {
        draw_text(ren, "[ON ]", bx + bw - 44, y_god, 112, 255, 136);
    } else {
        draw_text(ren, "[OFF]", bx + bw - 44, y_god, 175, 175, 190);
    }

    /* Row 2: Infinite Lives. */
    if (s_dev.cursor == ITEM_INF_LIVES) {
        draw_box(ren, bx + 5, y_inf - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_inf, 255, 224, 96);
    }
    draw_text(ren, "INF LIVES", tx + 6, y_inf, 240, 244, 255);
    if (s_dev.inf_lives) {
        draw_text(ren, "[ON ]", bx + bw - 44, y_inf, 112, 255, 136);
    } else {
        draw_text(ren, "[OFF]", bx + bw - 44, y_inf, 175, 175, 190);
    }

    /* Row 3: High Jump. */
    if (s_dev.cursor == ITEM_HIGH_JUMP) {
        draw_box(ren, bx + 5, y_jump - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_jump, 255, 224, 96);
    }
    draw_text(ren, "HIGH JUMP", tx + 6, y_jump, 240, 244, 255);
    if (s_dev.high_jump) {
        draw_text(ren, "[ON ]", bx + bw - 44, y_jump, 112, 255, 136);
    } else {
        draw_text(ren, "[OFF]", bx + bw - 44, y_jump, 175, 175, 190);
    }

    /* Row 4: Show secrets (overlay: item badges on secret blocks, hidden blocks in the air,
     * arrows over enterable pipes). */
    if (s_dev.cursor == ITEM_SECRETS) {
        draw_box(ren, bx + 5, y_secret - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_secret, 255, 224, 96);
    }
    draw_text(ren, "SHOW SECRETS", tx + 6, y_secret, 240, 244, 255);
    if (s_dev.show_secrets) {
        draw_text(ren, "[ON ]", bx + bw - 44, y_secret, 112, 255, 136);
    } else {
        draw_text(ren, "[OFF]", bx + bw - 44, y_secret, 175, 175, 190);
    }

    /* Row 5: Hard mode (PrimaryHardMode: world-select hard mode, hard-mode enemy objects). */
    if (s_dev.cursor == ITEM_HARD) {
        draw_box(ren, bx + 5, y_hard - 2, bw - 10, 11, 46, 74, 156, 220);
        draw_text(ren, ">", tx - 2, y_hard, 255, 224, 96);
    }
    draw_text(ren, "HARD MODE", tx + 6, y_hard, 240, 244, 255);
    if (g && g->hard_mode) {
        draw_text(ren, "[ON ]", bx + bw - 44, y_hard, 112, 255, 136);
    } else {
        draw_text(ren, "[OFF]", bx + bw - 44, y_hard, 175, 175, 190);
    }

    /* Row 6: Warp button. */
    if (s_dev.cursor == ITEM_WARP) {
        draw_box(ren, bx + 28, y_warp - 2, bw - 56, 12, 180, 128, 28, 240);
        draw_rect(ren, bx + 28, y_warp - 2, bw - 56, 12, 255, 232, 112, 255);
        draw_text(ren, "[ WARP TO LEVEL ]", bx + 63, y_warp, 255, 255, 255);
    } else {
        draw_box(ren, bx + 28, y_warp - 2, bw - 56, 12, 34, 48, 86, 220);
        draw_rect(ren, bx + 28, y_warp - 2, bw - 56, 12, 110, 136, 196, 220);
        draw_text(ren, "[ WARP TO LEVEL ]", bx + 63, y_warp, 220, 230, 255);
    }

    /* Footer controls hint. */
    draw_box(ren, bx + 6, by + 163, bw - 12, 1, 70, 96, 160, 180);
    draw_text(ren, "UP/DN:SEL L/R:CHG ENT:GO", tx + 28, by + 168, 175, 190, 220);
    draw_text(ren, "PGUP/DN:SUB/MAIN ESC:EXIT", tx + 25, by + 178, 175, 190, 220);
}

bool devmenu_god_mode(void)    { return s_dev.god_mode; }
bool devmenu_inf_lives(void)   { return s_dev.inf_lives; }
bool devmenu_high_jump(void)   { return s_dev.high_jump; }
bool devmenu_show_secrets(void) { return s_dev.show_secrets; }

void devmenu_set_open(bool open)          { s_dev.open = open; }
void devmenu_set_god_mode(bool on)        { s_dev.god_mode = on; }
void devmenu_set_inf_lives(bool on)       { s_dev.inf_lives = on; }
void devmenu_set_high_jump(bool on)       { s_dev.high_jump = on; }
void devmenu_set_show_secrets(bool on)    { s_dev.show_secrets = on; }

#else /* !ENABLE_DEV_MENU */

/* Keep translation unit non-empty under -std=c11 -pedantic. */
typedef int devmenu_disabled_translation_unit_t;

#endif /* ENABLE_DEV_MENU */
