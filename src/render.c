/* Software NES-style renderer: CHR tiles, original metatiles and sprite tiles -> RGB -> SDL texture. */
#include "render.h"
#include "assets.h"
#include "filter.h"
#include "modpack.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Texture *g_tex;
static SDL_Texture *g_tex_2x;
static SDL_Texture *g_tex_4x;
static uint8_t g_fb[SCREEN_W * SCREEN_H * 3];
static uint8_t g_fb_2x[SCREEN_W * 2 * SCREEN_H * 2 * 3];
static uint8_t *g_fb_4x;
static uint8_t *g_render_fb = g_fb;
static int g_render_w = SCREEN_W;
static int g_render_h = SCREEN_H;
static int g_render_scale = 1;
static int g_theme = MOD_THEME_GROUND;
static const uint8_t *g_pal;
static int g_backdrop_override = -1;

static void put_px(int x, int y, uint8_t nes_color) {
    if (x < 0 || x >= SCREEN_W || y < 0 || y >= SCREEN_H) return;
    const uint8_t *rgb = NES_PALETTE[nes_color & 0x3F];
    int s = g_render_scale;
    if (s == 1) {
        uint8_t *p = g_render_fb + ((size_t)y * (size_t)g_render_w + (size_t)x) * 3u;
        p[0] = rgb[0]; p[1] = rgb[1]; p[2] = rgb[2];
        return;
    }
    int base_x = x * s, base_y = y * s;
    for (int dy = 0; dy < s; dy++) {
        uint8_t *row = g_render_fb + ((size_t)(base_y + dy) * (size_t)g_render_w + (size_t)base_x) * 3u;
        for (int dx = 0; dx < s; dx++) {
            row[dx * 3 + 0] = rgb[0];
            row[dx * 3 + 1] = rgb[1];
            row[dx * 3 + 2] = rgb[2];
        }
    }
}

/* Fill a rectangle with the universal backdrop colour (what shows through the blank BG tile
 * $24 when it overwrites nametable tiles, e.g. the erased rope rows of the balance platforms). */
static void fill_rect_backdrop(int x0, int y0, int w, int h) {
    uint8_t ci = g_backdrop_override >= 0 ? (uint8_t)g_backdrop_override : (g_pal ? g_pal[0] : 0);
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) put_px(x, y, ci);
}

static void clear_screen(void) {
    uint8_t ci = g_backdrop_override >= 0 ? (uint8_t)g_backdrop_override : (g_pal ? g_pal[0] : 0);
    const uint8_t *rgb = NES_PALETTE[ci & 0x3F];
    int total = g_render_w * g_render_h;
    for (int i = 0; i < total; i++) {
        g_render_fb[i * 3 + 0] = rgb[0];
        g_render_fb[i * 3 + 1] = rgb[1];
        g_render_fb[i * 3 + 2] = rgb[2];
    }
}

/* Draw one 8x8 CHR tile (or scaled RGBA tile from the active mod pack).
 * table 0 = BG tiles, table 1 = sprite tiles. */
static void draw_tile(int table, int tile, int x, int y, int pal_idx, int flip_h, int flip_v, int clip_y) {
    if (tile < 0 || tile >= 256 || tile == 0xFC || tile == 0xFF) return;
    if (modpack_draw_tile(g_render_fb, g_render_w, g_render_h, g_render_scale,
                          g_theme, table, pal_idx, tile, x, y, flip_h, flip_v, clip_y)) {
        return;
    }
    const uint8_t *src = CHR_ROM + (table ? 0 : 0x1000) + tile * 16;
    const uint8_t *pal = g_pal;
    if (table == 0) pal = g_pal + pal_idx * 4;
    else pal = g_pal + 16 + pal_idx * 4;
    for (int row = 0; row < 8; row++) {
        int py = y + row;
        if (py < 0 || py >= SCREEN_H) continue;
        int sy = flip_v ? (7 - row) : row;
        uint8_t lo = src[sy], hi = src[sy + 8];
        for (int col = 0; col < 8; col++) {
            int px = x + col;
            if (px < 0 || px >= SCREEN_W) continue;
            if (clip_y >= 0 && py >= clip_y) continue;
            int sx = flip_h ? (7 - col) : col;
            int bit = 7 - sx;
            int c = ((lo >> bit) & 1) | (((hi >> bit) & 1) << 1);
            if (c == 0) continue;
            put_px(px, py, pal[c]);
        }
    }
}

static void draw_bg_tile(int tile, int x, int y, int pal_idx) {
    draw_tile(0, tile, x, y, pal_idx, 0, 0, -1);
}

static void draw_spr_tile(int tile, int x, int y, int pal_idx, int flip_h, int flip_v, int clip_y) {
    draw_tile(1, tile, x, y, pal_idx, flip_h, flip_v, clip_y);
}

/* Draw a 16x16 metatile (4 CHR tiles). pal_idx is the metatile's attribute palette (0..3). */
static void draw_metatile(int m, int x, int y, int yoff) {
    int pal = (m >> 6) & 3;
    int idx = m & 0x3F;
    if (idx >= MTILES_LEN[pal]) return;
    const uint8_t *t = MTILES[pal] + idx * 4; /* order: TL, BL, TR, BR (column-major) */
    int yy = y + yoff;
    draw_bg_tile(t[0], x, yy, pal);
    draw_bg_tile(t[1], x, yy + 8, pal);
    draw_bg_tile(t[2], x + 8, yy, pal);
    draw_bg_tile(t[3], x + 8, yy + 8, pal);
}

static int char_tile(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') return 0x0A + (c - 'A');
    if (c == ' ') return 0x24;
    if (c == '-') return 0x28;
    if (c == 'x') return 0x29;
    if (c == '!') return 0x2B;
    if (c == '.') return 0xAF;
    if (c == '?') return 0x2C;
    return 0x24;
}

static void draw_text_tiles(const char *s, int col, int row, int bg_pal) {
    for (int i = 0; s[i]; i++) {
        draw_bg_tile(char_tile(s[i]), (col + i) * 8, row * 8, bg_pal);
    }
}

static void draw_uint(int value, int digits, int col, int row, int bg_pal) {
    for (int i = digits - 1; i >= 0; i--) {
        int d = value % 10; value /= 10;
        draw_bg_tile(d, (col + i) * 8, row * 8, bg_pal);
    }
}

/* ------------------------------------------------------------------ sprites */

/* Player frames copied from PlayerGraphicsTable / PlayerGfxTblOffsets (tiles in row-major order:
 * two 8x8 tiles per row, four rows).  The masks follow ChkForPlayerAttrib: those rows are always
 * drawn as "left column unflipped, right column HFlip" regardless of the facing direction.
 * Note the branch layout of ChkForPlayerAttrib: offsets $50 (crouch), $b8 (small standing) and
 * $c0 (intermediate grow) jump straight to C_S_IGAtt (fourth row only, mask $08), while $c8
 * (big standing, shared by Super and Fire Mario) falls through KilledAtt and therefore mirrors
 * BOTH the third and the fourth row (mask $0c) — the right half of the belly/arm row ($4a,$4a)
 * must be H-flipped or the front hand looks inside out. */
static const uint8_t P_BIG_WALK[3][8] = {
    {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07}, /* $00 walking frame 1 */
    {0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F}, /* $08 frame 2 */
    {0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17}, /* $10 frame 3 */
};
static const uint8_t P_BIG_STAND[8]  = {0x00,0x01,0x4C,0x4D,0x4A,0x4A,0x4B,0x4B}; /* $c8 */
static const uint8_t P_BIG_SKID[8]   = {0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F}; /* $18 */
static const uint8_t P_BIG_JUMP[8]   = {0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27}; /* $20 */
static const uint8_t P_BIG_CROUCH[8] = {0xFC,0xFC,0x08,0x09,0x58,0x59,0x5A,0x5A}; /* $50 */
static const uint8_t P_BIG_CLIMB[8]  = {0x08,0x09,0x28,0x29,0x2A,0x2B,0x5C,0x5D}; /* $40 */
static const uint8_t P_BIG_CLIMB2[8] = {0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x5E,0x5F}; /* $48 */
static const uint8_t P_BIG_SWIM[8]   = {0x08,0x09,0x28,0x29,0x2A,0x2B,0x2C,0x2D}; /* $28 (shrink frame) */
/* Swimming frames (ActionSwimming -> PlayerGfxTblOffsets[1] = $28 big / $88 small, three-frame
 * cycle $28/$30/$38 and $88/$90/$98 from PlayerGraphicsTable). */
static const uint8_t P_BIG_SWIM_F[3][8] = {
    {0x08,0x09,0x28,0x29,0x2A,0x2B,0x2C,0x2D}, /* $28 swimming frame 1 */
    {0x08,0x09,0x0A,0x0B,0x0C,0x30,0x2C,0x2D}, /* $30            frame 2 */
    {0x08,0x09,0x0A,0x0B,0x2E,0x2F,0x2C,0x2D}, /* $38            frame 3 */
};
static const uint8_t P_SML_SWIM_F[3][8] = {
    {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x44,0x45}, /* $88 swimming frame 1 */
    {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x44,0x47}, /* $90            frame 2 */
    {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x48,0x49}, /* $98            frame 3 */
};
static const uint8_t P_SML_WALK[3][8] = {
    {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x34,0x35}, /* $60 walking frame 1 */
    {0xFC,0xFC,0xFC,0xFC,0x36,0x37,0x38,0x39}, /* $68 frame 2 */
    {0xFC,0xFC,0xFC,0xFC,0x3A,0x37,0x3B,0x3C}, /* $70 frame 3 */
};
static const uint8_t P_SML_STAND[8]  = {0xFC,0xFC,0xFC,0xFC,0x3A,0x37,0x4F,0x4F}; /* $b8 */
static const uint8_t P_SML_SKID[8]   = {0xFC,0xFC,0xFC,0xFC,0x3D,0x3E,0x3F,0x40}; /* $78 */
static const uint8_t P_SML_JUMP[8]   = {0xFC,0xFC,0xFC,0xFC,0x32,0x41,0x42,0x43}; /* $80 */
static const uint8_t P_SML_DEAD[8]   = {0xFC,0xFC,0xFC,0xFC,0x9E,0x9E,0x9F,0x9F}; /* $b0 */
static const uint8_t P_SML_CLIMB[8]  = {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x90,0x91}; /* $a0 */
static const uint8_t P_SML_CLIMB2[8] = {0xFC,0xFC,0xFC,0xFC,0x3A,0x37,0x92,0x93}; /* $a8 */
static const uint8_t P_SML_SWIM[8]   = {0xFC,0xFC,0xFC,0xFC,0x32,0x33,0x44,0x45}; /* $88 (shrink frame) */
static const uint8_t P_MID_GROW[8]   = {0xFC,0xFC,0x00,0x01,0x4C,0x4D,0x4E,0x4E}; /* $c0 */

static const uint8_t *player_sprite_frame(const Game *g, const Player *p, int *is_big, uint8_t *sym_mask) {
    int big = p->power > 0 && !p->crouch;
    *is_big = big;
    *sym_mask = 0;
    if (p->state == 4 || p->dead) { *is_big = 0; *sym_mask = 0x0C; return P_SML_DEAD; }
    if (p->state == 1 && p->state_timer > 0) {
        if (p->power > 0) {
            /* HandleChangeSize (growing): every fourth frame the frame control advances.
             * Growing uses offsets $b8/$c0/$c8 (small / intermediate / big standing). */
            static const uint8_t grow_adder[10] = {0,1,0,1,0,1,2,0,1,2};
            int elapsed = 36 - p->state_timer;
            int step = elapsed / 4;
            if (step < 0) step = 0;
            if (step > 9) step = 9;
            int a = grow_adder[step];
            /* $b8 and $c0: fourth row mirrored; $c8 (big standing): rows 3 and 4 mirrored */
            *sym_mask = (a == 2) ? 0x0C : 0x08;
            return a == 0 ? P_SML_STAND : a == 1 ? P_MID_GROW : P_BIG_STAND;
        }
        /* Shrinking after damage (PlayerInjuryBlink + HandleChangeSize -> ShrinkPlayer):
         * state_timer runs 55 -> 1 while p->power is already 0 (small hit box, so *is_big = 0
         * and draw_player puts the 32 px sprite box at feet - 32 like the original's
         * Player_Y_Position).  Frames 1..14 (state_timer 54..41): the player is frozen and
         * drawn with the big "jump" frame $20 (ForceInjury sets Player_State = 1).  From
         * frame 15 (state_timer 40) the size-change animation alternates the small ($88) and
         * big ($28) swimming frames every fourth frame - ChangeSizeOffsetAdder +10 is
         * 2,0,2,0,... so step 0 is the small frame, 10 steps = 40 frames, the last one at
         * state_timer 1 - while PlayerGfxHandler's InjuryTimer blink hides him on odd frames. */
        if (p->state_timer > 40) return P_BIG_JUMP;
        static const uint8_t shrink_adder[10] = {2,0,2,0,2,0,2,0,2,0};
        int elapsed = 40 - p->state_timer;
        int step = elapsed / 4;
        if (step < 0) step = 0;
        if (step > 9) step = 9;
        return shrink_adder[step] ? P_SML_SWIM : P_BIG_SWIM;
    }
    if (p->climb) {
        /* ActionClimbing: climbing frame 1 ($40 / $a0) and frame 2 ($48 / $a8), two-frame
         * animation (ThreeFrameExtent with upper extent 2); idle shows frame 1 */
        int fr2 = (p->anim & 1) != 0;
        return big ? (fr2 ? P_BIG_CLIMB2 : P_BIG_CLIMB) : (fr2 ? P_SML_CLIMB2 : P_SML_CLIMB);
    }
    if (p->state == 2) return big ? P_BIG_CLIMB : P_SML_CLIMB; /* sliding down the flagpole (climbing frames) */
    if (p->state == 3) return big ? P_BIG_WALK[p->anim % 3] : P_SML_WALK[p->anim % 3]; /* walking to the castle */
    if (g && g->lvl && g->lvl->area_type == 0 && p->pstate == 1) {
        /* Underwater, swimming (Player_State 1, PlayerGfxHandler 14432-14472): the three-frame
         * ActionSwimming cycle (PlayerAnimCtrl in p->anim, advanced by the water physics while
         * JumpSwimTimer / PlayerAnimCtrl / A are active).  On the frames with FrameCounter & 4
         * == 0 the bottom-row sprite that ends up on screen-left is replaced by the swim kick
         * tile (SwimKickTileNum: $31 big, $46 small): sprite index 6 when facing right, index
         * 7 when facing left; small Mario keeps tile $48 (SwimTileRepOffset, frame 3 facing
         * right) unchanged. */
        const uint8_t *src = big ? P_BIG_SWIM_F[p->anim % 3] : P_SML_SWIM_F[p->anim % 3];
        static uint8_t swimbuf[8];
        memcpy(swimbuf, src, 8);
        if ((g->tick & 4) == 0) {
            int idx = (p->facing > 0) ? 6 : 7;
            if (big) swimbuf[idx] = 0x31;
            else if (swimbuf[idx] != 0x48) swimbuf[idx] = 0x46;
        }
        return swimbuf;
    }
    if (p->crouch) { *sym_mask = 0x08; return P_BIG_CROUCH; }
    if (!p->on_ground) {
        if (p->vy < 0.0f) return big ? P_BIG_JUMP : P_SML_JUMP; /* jumping upwards */
        return big ? P_BIG_WALK[p->anim % 3] : P_SML_WALK[p->anim % 3]; /* falling keeps the current walk frame */
    }
    /* skidding: on the ground, fast enough and moving against the facing direction */
    if (fabsf(p->vx) >= 0.5625f && ((p->vx > 0.0f) != (p->facing > 0)))
        return big ? P_BIG_SKID : P_SML_SKID;
    if (fabsf(p->vx) > 0.001f || p->anim_timer > 0)
        return big ? P_BIG_WALK[p->anim % 3] : P_SML_WALK[p->anim % 3];
    /* ChkForPlayerAttrib: $c8 (big standing) falls through KilledAtt -> rows 3 and 4 are
     * mirrored; $b8 (small standing) is one of the C_S_IGAtt offsets -> fourth row only. */
    *sym_mask = big ? 0x0C : 0x08;
    return big ? P_BIG_STAND : P_SML_STAND;
}

/* Screen X of a world-space sprite.  The background grid is painted at
 * `c * TS - (int)floorf(cam_x)` (see render_frame), so sprites use the same
 * integer camera and integer world X (game_world_sx), exactly like the original
 * where Player_X_Position / Enemy_X_Position / ScreenLeft_X_Pos are whole pixels.
 * `floorf(x - cam_x)` rounds differently whenever cam_x has a fractional part:
 * a sprite then sits one pixel left of the tiles it is supposed to hide behind
 * (visible as big Mario's left column poking out of the bonus-room sideways
 * pipe when the stop at X = 210 lands on a fractional cam_x). */
static int world_sx(const Game *g, float x) {
    return game_world_sx(g, x);
}

static void draw_player(const Game *g) {
    const Player *p = &g->p;
    /* PlayerGfxHandler: while InjuryTimer (invuln) is set the player's sprites are left
     * hidden (not redrawn) on every frame where FrameCounter is odd, i.e. he blinks one frame
     * off / one frame on - during the whole shrink animation and the invulnerability after. */
    if (p->invuln > 0 && (g->tick & 1) && p->state != 4) return;
    int big = 0;
    uint8_t sym_mask = 0;
    const uint8_t *fr = player_sprite_frame(g, p, &big, &sym_mask);
    int flip = p->facing < 0;
    int sx = world_sx(g, p->x) - 2;
    int sy;
    if (p->state == 4 || p->dead) sy = (int)floorf(p->y) - 16;
    else if (p->crouch) sy = (int)floorf(p->y) - 16;
    else if (big) sy = (int)floorf(p->y) - 1;
    else sy = (int)floorf(p->y) - 16;
    int pal_idx = 0;
    if (p->star_timer > 0) {
        /* Star power palette flash (GameCoreRoutine -> CyclePlayerPalette): palette bits
         * 0..3 are taken from FrameCounter >> 1 while the timer is >= 8, and from
         * FrameCounter >> 3 during its last 8 units (slower flash before the star ends).
         * Palette 0 holds the player's own colours, 1-3 the level's sprite palettes. */
        pal_idx = (((p->star_timer >= 8) ? (g->tick >> 1) : (g->tick >> 3)) & 3);
    }
    for (int i = 0; i < 8; i++) {
        int row = i / 2, col = i % 2;
        int tx, hf;
        if ((sym_mask >> row) & 1) {
            /* ChkForPlayerAttrib rows: left column as-is, right column horizontally flipped */
            tx = sx + col * 8;
            hf = (col != 0);
        } else {
            /* DrawSpriteObject: facing left swaps the two tiles and sets HFlip on both */
            tx = sx + (flip ? (1 - col) : col) * 8;
            hf = flip;
        }
        draw_spr_tile(fr[i], tx, sy + row * 8, pal_idx, hf, 0, -1);
    }
}

typedef struct { uint8_t t[6]; } Spr6;
static const Spr6 S_GOOMBA[2] = { {{0xFC,0xFC,0x70,0x71,0x72,0x73}}, {{0xFC,0xFC,0x70,0x71,0x72,0x73}} };
static const Spr6 S_GOOMBA_FLAT = {{0xFC,0xFC,0xFC,0xFC,0xEF,0xEF}};
static const Spr6 S_KOOPA[2] = { {{0xFC,0xA5,0xA6,0xA7,0xA8,0xA9}}, {{0xFC,0xA0,0xA1,0xA2,0xA3,0xA4}} };
static const Spr6 S_PARA[2] = { {{0x69,0xA5,0x6A,0xA7,0xA8,0xA9}}, {{0x6B,0xA0,0x6C,0xA2,0xA3,0xA4}} };
static const Spr6 S_BUZZY[2] = { {{0xFC,0xFC,0xAA,0xAB,0xAC,0xAD}}, {{0xFC,0xFC,0xAE,0xAF,0xB0,0xB1}} };
/* Shells from EnemyGraphicsTable: right-side-up koopa ($66/$6c), upside-down koopa ($5a/$60),
 * right-side-up buzzy beetle ($72/$78) and upside-down buzzy beetle ($7e/$84). */
static const Spr6 S_SHELL[2] = { {{0xFC,0xFC,0x6F,0x6F,0x6E,0x6E}}, {{0xFC,0xFC,0x6F,0x6F,0x6D,0x6D}} };
static const Spr6 S_SHELL_UP[2] = { {{0xFC,0xFC,0x6E,0x6E,0x6F,0x6F}}, {{0xFC,0xFC,0x6D,0x6D,0x6F,0x6F}} };
static const Spr6 S_BSHELL[2] = { {{0xFC,0xFC,0xF4,0xF4,0xF5,0xF5}}, {{0xFC,0xFC,0xF4,0xF4,0xF5,0xF5}} };
static const Spr6 S_BSHELL_UP[2] = { {{0xFC,0xFC,0xF5,0xF5,0xF4,0xF4}}, {{0xFC,0xFC,0xF5,0xF5,0xF4,0xF4}} };
static const Spr6 S_PIRANHA[2] = { {{0xE5,0xE5,0xE6,0xE6,0xEB,0xEB}}, {{0xEC,0xEC,0xED,0xED,0xEE,0xEE}} };
static const Spr6 S_PODOBOO = {{0xFC,0xFC,0xD0,0xD0,0xD7,0xD7}};
/* Spiny, its egg and Lakitu (EnemyGraphicsTable 13551; also the BowserIdentities enemies of
 * worlds 4-7, drawn upside-down: CheckDefeatedState sets VerticalFlipFlag; Spiny/Bloober swap
 * rows 1/2, Lakitu/Hammer Bro swap rows 0/2).  Spiny: rows $24/$2a ($96..$99 / $9a..$9d);
 * Spiny egg: rows $30/$36 ($8f,$8e,$8e,$8f / $95,$94,$94,$95); Lakitu: rows $90/$96
 * ($b9,$b8,$bb,$ba,$bc,$bc / $fc,$fc,$bd,$bd,$bc,$bc). */
static const Spr6 S_SPINY[2] = { {{0xFC,0xFC,0x96,0x97,0x98,0x99}}, {{0xFC,0xFC,0x9A,0x9B,0x9C,0x9D}} };
static const Spr6 S_SPINY_EGG[2] = { {{0xFC,0xFC,0x8F,0x8E,0x8E,0x8F}}, {{0xFC,0xFC,0x95,0x94,0x94,0x95}} };
static const Spr6 S_LAKITU[2] = { {{0xB9,0xB8,0xBB,0xBA,0xBC,0xBC}}, {{0xFC,0xFC,0xBD,0xBD,0xBC,0xBC}} };
static const Spr6 S_BLOOBER = {{0xFC,0xFC,0xDC,0xDC,0xDF,0xDF}};
/* Bloober frame 2 (EnemyGraphicsTable row $42) and the swimming Cheep Cheep frames ($48/$4e). */
static const Spr6 S_BLOOBER2 = {{0xDC,0xDC,0xDD,0xDD,0xDE,0xDE}};
static const Spr6 S_CHEEP[2] = { {{0xFC,0xFC,0xB2,0xB3,0xB4,0xB5}}, {{0xFC,0xFC,0xB6,0xB3,0xB7,0xB5}} };
/* Bullet Bill (EnemyGraphicsTable row $cc, EnemyAttributeData[$08] = $03 -> palette 3): tiles
 * $fc,$fc (blank top row) / $e8,$e7 / $ea,$e9.  CheckForBulletBillCV draws it one pixel higher
 * and with the behind-background bit while EnemyFrameTimer is running (it emerges from behind
 * the cannon art); DrawSpriteObject flips by MovingDir. */
static const Spr6 S_BULLET = {{0xFC,0xFC,0xE8,0xE7,0xEA,0xE9}};
/* Hammer Bro (EnemyGraphicsTable rows $a8/$ae/$b4/$ba, offset $a8, palette 1): frame 1 / 2 are
 * the walking pose (state 0, alternating every 8 frames), frames 3 / 4 the hammer-throw pose
 * (state d3 set, same timing); in the jumping state (d0 set, d3 clear) only frame 1 is shown. */
static const Spr6 S_HAMMER[4] = {
    {{0x7D,0x7C,0xD1,0x8C,0xD3,0xD2}}, /* frame 1: $a8 */
    {{0x7D,0x7C,0x89,0x88,0x8B,0x8A}}, /* frame 2: $ae */
    {{0xD5,0xD4,0xE3,0xE2,0xD3,0xD2}}, /* frame 3: $b4 (throw pose) */
    {{0xD5,0xD4,0xE3,0xE2,0x8B,0x8A}}, /* frame 4: $ba (throw pose, 2nd frame) */
};
static const Spr6 S_BOWSER_F[2] = { {{0xBF,0xBE,0xC1,0xC0,0xC2,0xFC}}, {{0xBF,0xBE,0xCA,0xC9,0xC2,0xFC}} };
static const Spr6 S_BOWSER_R[2] = { {{0xC4,0xC3,0xC6,0xC5,0xC8,0xC7}}, {{0xC4,0xC3,0xC6,0xC5,0xCC,0xCB}} };
/* Mushroom retainer / Toad (EnemyGraphicsTable row 27, offset $a2): $cd,$cd,$ce,$ce,$cf,$cf. */
static const Spr6 S_TOAD = {{0xCD,0xCD,0xCE,0xCE,0xCF,0xCF}};
/* Princess Peach (EnemyGraphicsTable row offset $9c, used for the same object $35 in world 8):
 * $7a,$7b / $da,$db / $d8,$d8, palette 2. */
static const Spr6 S_PRINCESS = {{0x7A,0x7B,0xDA,0xDB,0xD8,0xD8}};
/* Jumpspring frames $18/$19/$1a (EnemyGraphicsTable end): idle 24 px ($f2/$f3/$f2),
 * compressed 16 px ($f1) and 8 px ($f0); JumpspringFrameOffsets {18,19,1a,19,18}. */
static const Spr6 S_SPRING[3] = {
    {{0xF2,0xF2,0xF3,0xF3,0xF2,0xF2}},
    {{0xF1,0xF1,0xF1,0xF1,0xFC,0xFC}},
    {{0xF0,0xF0,0xFC,0xFC,0xFC,0xFC}},
};

/* Draw a 16x24 enemy sprite (6 tiles: 2 per row, top to bottom) the way EnemyGfxHandler and
 * its helpers do in the original:
 *   flip       - DrawSpriteObject with d1 set: tiles go to the opposite column and both get HFlip;
 *   mirror     - MirrorEnemyGfx: left column keeps no HFlip, right column gets HFlip;
 *   vmode == 1 - CheckForVerticalFlip for $ef >= $15 (Bowser) / Hammer Bro / Lakitu: full 3-row mirror + VFlip;
 *   vmode == 2 - CheckForVerticalFlip for Podoboo / defeated goomba ($ef < $15): row 0 stays, rows 1 and 2 swap, all tiles VFlip;
 *   vflip_low  - the $ec == 4 addition at the end of MirrorEnemyGfx: rows 1 and 2 get VFlip added
 *                (right-side-up shells and the flat defeated goomba). */
static void draw_spr6_ex(const uint8_t t[6], int x, int y, int pal, int flip, int mirror, int vmode, int vflip_low, int clip_y) {
    for (int i = 0; i < 6; i++) {
        int row = i / 2, col = i % 2;
        int dst_col = flip ? (1 - col) : col;
        int dst_row = row, vf = 0;
        if (vmode == 2) { dst_row = (row == 0) ? 0 : 3 - row; vf = 1; }
        else if (vmode == 1) { dst_row = 2 - row; vf = 1; }
        else if (vflip_low && row >= 1) vf = 1;
        int hf = mirror ? (dst_col != 0) : flip;
        draw_spr_tile(t[i], x + dst_col * 8, y + dst_row * 8, pal, hf, vf, clip_y);
    }
}

/* Lakitu (EnemyGraphicsTable rows $90/$96, palette 1).  DrawSpriteObject mirrors every row
 * through Enemy_MovingDir ($03 bit 1: facing left swaps the two tiles and sets HFlip on both).
 * CheckToMirrorLakitu (13982) then forces the cloud bottom row ($bc,$bc) to [left no HFlip,
 * right HFlip]; in frame 2 (FrenzyEnemyTimer < $10) the same applies to the body row $bd,$bd
 * (and the top row is blank).  A defeated Lakitu (state bit 5 -> VerticalFlipFlag, frame 1
 * only) gets VFlip on all tiles and rows 0/2 swapped; its NVFLak path keeps only the new first
 * row (the old cloud row) as [left no HFlip, right HFlip], rows 1/2 keep the direction flip. */
static void draw_lakitu(const uint8_t t[6], int x, int y, int flip, int fr, int dying) {
    if (dying) {
        draw_spr_tile(t[4], x,     y,     1, 0, 1, -1);
        draw_spr_tile(t[5], x + 8, y,     1, 1, 1, -1);
        draw_spr_tile(t[flip ? 3 : 2], x,     y + 8,  1, flip, 1, -1);
        draw_spr_tile(t[flip ? 2 : 3], x + 8, y + 8,  1, flip, 1, -1);
        draw_spr_tile(t[flip ? 1 : 0], x,     y + 16, 1, flip, 1, -1);
        draw_spr_tile(t[flip ? 0 : 1], x + 8, y + 16, 1, flip, 1, -1);
        return;
    }
    draw_spr_tile(t[flip ? 1 : 0], x,     y, 1, flip, 0, -1);
    draw_spr_tile(t[flip ? 0 : 1], x + 8, y, 1, flip, 0, -1);
    if (fr) {
        draw_spr_tile(t[2], x,     y + 8, 1, 0, 0, -1);
        draw_spr_tile(t[3], x + 8, y + 8, 1, 1, 0, -1);
    } else {
        draw_spr_tile(t[flip ? 3 : 2], x,     y + 8, 1, flip, 0, -1);
        draw_spr_tile(t[flip ? 2 : 3], x + 8, y + 8, 1, flip, 0, -1);
    }
    draw_spr_tile(t[4], x,     y + 16, 1, 0, 0, -1);
    draw_spr_tile(t[5], x + 8, y + 16, 1, 1, 0, -1);
}

/* Spiny egg (state 5; EnemyGraphicsTable rows $30/$36, palette 2).  CheckForSpiny sets the egg
 * offset and $ec = 5 and forces $03 = 2 (DrawSpriteObject HFlip: tiles swapped and both HFlip);
 * MirrorEnemyGfx (13957) then clears HFlip on the left column and gives the right column HFlip
 * plus VFlip (the $ec == 5 EggExc).  For rows $fc,$fc / $8f,$8e / $8e,$8f that yields visible
 * rows [8e, 8f H+V] / [8f, 8e H+V] (frame 2: [94, 95 H+V] / [95, 94 H+V]). */
static void draw_spiny_egg(const uint8_t t[6], int x, int y) {
    draw_spr_tile(t[0], x,     y,      2, 0, 0, -1);
    draw_spr_tile(t[1], x + 8, y,      2, 0, 0, -1);
    draw_spr_tile(t[3], x,     y + 8,  2, 0, 0, -1);
    draw_spr_tile(t[2], x + 8, y + 8,  2, 1, 1, -1);
    draw_spr_tile(t[5], x,     y + 16, 2, 0, 0, -1);
    draw_spr_tile(t[4], x + 8, y + 16, 2, 1, 1, -1);
}

/* Shell of a koopa (pal 1 green / pal 2 red) or buzzy beetle (pal 3) in any shell state:
 * upside-down shells ($5a/$60, $7e) are drawn at the plain object Y and get no VFlip;
 * right-side-up shells ($66/$6c buzzy $72) are shifted down ($02 += 2, buzzy +1) and, because
 * $ec == 4 for them, the last rows get the extra VFlip from MirrorEnemyGfx.  tile_frame is 0
 * for the first frame / 1 for the second frame ($66 -> $6c, $5a -> $60). */
static void draw_shell(const Enemy *e, int sx, int sy, int frame, int pal) {
    int buzzy = (e->type == EN_BUZZY);
    int up = e->upside != 0;
    const Spr6 *sh = up ? (buzzy ? S_BSHELL_UP : S_SHELL_UP) : (buzzy ? S_BSHELL : S_SHELL);
    int yoff = up ? (buzzy ? 1 : 0) : (buzzy ? 1 : 2);
    /* CheckForBloober -> "EnemyIntervalTimer >= 5 -> CheckDefeatedState" and CheckForSecondFrame:
     * a resting shell keeps its first frame ($66 / $5a) and only switches to the second frame
     * ($6c / $6d legs, $60) every 8 frames during the last four interval-timer units before it
     * revives (timer <= 4*21 = 84 ticks): the koopa's legs start to wiggle shortly before it
     * crawls out.  A tumbling shell (state 2) keeps frame 0. */
    if (e->state == 2 || e->timer <= 0 || e->timer > 4 * 21) frame = 0;
    draw_spr6_ex(sh[frame].t, sx - 1, (sy + e->h) - 24 + yoff, pal, 0, 1, 0, up ? 0 : 1, -1);
}

static void draw_enemies(const Game *g) {
    /* CheckToAnimateEnemy: enemies with offset < $c0 switch to their second frame when
     * (FrameCounter & 8) == 0; every eighth frame the goomba's moving direction is inverted too. */
    int on8 = (g->tick & 8) == 0;
    int frame = on8 ? 1 : 0;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        const Enemy *e = &g->enemies[i];
        if (!e->active) continue;
        int sx = world_sx(g, e->x);
        int sy = (int)floorf(e->y);
        switch (e->type) {
        case EN_GOOMBA:
            /* EnemyAttributeData[$06] = $03 */
            if (e->state == 2 && e->upside) {
                /* defeated by a star, a fireball or a sliding shell: the regular goomba tiles
                 * get VerticalFlipFlag (VFlip on all tiles and rows 1/2 swapped, since goomba
                 * ID $06 < $15) at the plain object Y, without mirroring ($ec = 0 then) */
                draw_spr6_ex(S_GOOMBA[0].t, sx - 1, (sy + e->h) - 24, 3, 0, 0, 2, 0, -1);
            } else if (e->state == 2) {
                /* stomped goomba: offset $8a drawn at Enemy_Y_Position + 1, mirrored with
                 * VFlip on rows 1-2 ($ec = 4); the 24 px sprite box starts 8 px above e->y. */
                draw_spr6_ex(S_GOOMBA_FLAT.t, sx - 1, (sy - 8) + 1, 3, 0, 1, 0, 1, -1);
            } else {
                int flip = (e->vx < 0.0f) ^ on8;
                draw_spr6_ex(S_GOOMBA[frame].t, sx - 1, (sy + e->h) - 24, 3, flip, 0, 0, 0, -1);
            }
            break;
        case EN_KOOPA_GREEN:
        case EN_KOOPA_RED: {
            /* EnemyAttributeData: green koopa $01, red koopa $02 */
            int pal = (e->type == EN_KOOPA_RED) ? 2 : 1;
            if (e->state == 3 || e->state == 4 || (e->state == 2 && e->upside)) {
                draw_shell(e, sx, sy, frame, pal);
            } else {
                draw_spr6_ex(S_KOOPA[frame].t, sx - 1, (sy + e->h) - 24, pal, e->vx < 0.0f, 0, 0, 0, -1);
            }
            break;
        }
        case EN_PARATROOPA:
        case EN_PARATROOPA_JUMP:
            draw_spr6_ex(S_PARA[frame].t, sx - 1, (sy + e->h) - 24, 1, e->vx < 0.0f, 0, 0, 0, -1);
            break;
        case EN_BUZZY:
            /* EnemyAttributeData[$02] = $03; like a koopa it turns into a shell when stomped or defeated */
            if (e->state == 3 || e->state == 4 || (e->state == 2 && e->upside)) {
                draw_shell(e, sx, sy, frame, 3);
            } else if (e->state == 2) {
                draw_spr6_ex(S_BUZZY[0].t, sx - 1, (sy + e->h) - 24, 3, e->vx < 0.0f, 0, 0, 0, -1);
            } else {
                draw_spr6_ex(S_BUZZY[frame].t, sx - 1, (sy + e->h) - 24, 3, e->vx < 0.0f, 0, 0, 0, -1);
            }
            break;
        case EN_PIRANHA:
            /* animated between $c0/$c6, MirrorEnemyGfx columns, clipped at the pipe top */
            draw_spr6_ex(S_PIRANHA[frame].t, sx, sy, 1, 0, 1, 0, 0, (int)e->base_y);
            break;
        case EN_PODOBOO:
            /* CheckForPodoboo (13669): VerticalFlipFlag when Enemy_Y_Speed >= 0 (falling) ->
             * rows 1/2 swapped + VFlip (vmode 2).  e->y is the original Enemy_Y_Position, the
             * top of the 24-px sprite (still 258+ below the screen while waiting to launch). */
            draw_spr6_ex(S_PODOBOO.t, sx - 1, sy, 2, 0, 1, (e->y_speed >= 0) ? 2 : 0, 0, -1);
            break;
        case EN_BLOOBER: {
            /* Bloober (EnemyGraphicsTable rows $3c / $42, palette 3, MirrorEnemyGfx: right
             * column HFlip).  CheckForBloober (13816): while EnemyIntervalTimer (e->timer) is
             * below 5 and not 1 the sprite is drawn 3 px lower and alternates between frame 1
             * and frame 2 every 8 frames ((FrameCounter & 8) == 0 selects frame 2); otherwise
             * frame 1 at the plain Y.  Defeated (state bit 5 = state 2 + upside): the frames
             * are not animated and VerticalFlipFlag swaps rows 1/2 with VFlip (vmode 2). */
            int fr = 0, yoff = 0;
            if (e->state == 0 && e->timer < 5 && e->timer != 1) {
                yoff = 3;
                fr = ((g->tick & 8) == 0) ? 1 : 0;
            }
            int vm = (e->state == 2 && e->upside) ? 2 : 0;
            draw_spr6_ex(fr ? S_BLOOBER2.t : S_BLOOBER.t, sx - 1, (sy + e->h) - 24 + yoff, 3, 0, 1, vm, 0, -1);
            break;
        }
        case EN_CHEEP: {
            /* Swimming Cheep Cheep (EnemyGraphicsTable rows $48/$4e): palette 1 for identifier
             * $0a, palette 2 for $0b (EnemyAttributeData); InitCheepCheep sets MovingDir = 2 (left)
             * and MoveSwimmingCheepCheep never changes it.  The live fish (state low bits 0) has
             * $ec < 2, so CheckForESymmetry skips MirrorEnemyGfx; only the generic DrawSpriteObject
             * flip for MovingDir = 2 applies: every row swaps its two tiles and both get HFlip
             * (the whole 16-px fish is mirrored).  CheckToAnimateEnemy / CheckForSecondFrame:
             * frame 2 when (FrameCounter & 8) == 0 (not while defeated).  A defeated fish gets
             * VerticalFlipFlag (vmode 2: rows 1/2 swapped + VFlip, $ec set to 0 so no mirror,
             * still direction-flipped). */
            int fr = (e->state == 0 && (g->tick & 8) == 0) ? 1 : 0;
            int vm = (e->state == 2 && e->upside) ? 2 : 0;
            int pal = (e->cheep_id == 0x0b) ? 2 : 1;
            draw_spr6_ex(S_CHEEP[fr].t, sx - 1, (sy + e->h) - 24, pal, e->dir < 0, 0, vm, 0, -1);
            break;
        }
        case EN_FLY_CHEEP: {
            /* Flying Cheep Cheep (2-3/7-3/8-4): EnemyGraphicsTable rows $48/$4e (the same
             * cheep-cheep tiles as the swimming fish) with EnemyAttributeData[$14] = 2 (red
             * palette).  A normal fish does not go through MirrorEnemyGfx (state low nybble 0):
             * it uses the generic HFlip path ($03 = Enemy_MovingDir), so it faces right by
             * default and is flipped horizontally when moving left.  CheckToAnimateEnemy shows
             * frame 2 while (FrameCounter & 8) == 0, stopped for state bit 5 (defeated); a
             * defeated fish gets VerticalFlipFlag (vmode 2: rows 1/2 swapped, VFlip). */
            int fr = (e->state == 0 && (g->tick & 8) == 0) ? 1 : 0;
            int vm = (e->state == 2 && e->upside) ? 2 : 0;
            draw_spr6_ex(S_CHEEP[fr].t, sx - 1, (sy + e->h) - 24, 2, e->dir < 0, 0, vm, 0, -1);
            break;
        }
        case EN_LAKITU: {
            /* Lakitu (4-1/6-1/8-2; EnemyGraphicsTable rows $90/$96, EnemyAttributeData[$11] = 1):
             * CheckForLakitu shows frame 2 while FrenzyEnemyTimer < $10 unless the Lakitu is
             * defeated (state bit 5).  CheckToMirrorLakitu handles the direction flip, the cloud
             * row and the frame-2 body row; a defeated Lakitu (state 2 + upside) is vertically
             * flipped with rows 0/2 swapped (see draw_lakitu). */
            int dying = (e->state == 2 && e->upside);
            int fr = (!dying && g->frenzy_timer < 0x10) ? 1 : 0;
            draw_lakitu(S_LAKITU[fr].t, sx - 1, (sy + e->h) - 24, e->dir < 0, fr, dying);
            break;
        }
        case EN_SPINY: {
            /* Spiny (Lakitu eggs) and its egg (state 5) share identifier $12 ->
             * EnemyAttributeData[$12] = 2 (red palette).  CheckForSpiny: in state 5 the gfx
             * offset becomes $30 (egg rows $30/$36) and $ec = 5 with $03 = 2, so the egg is drawn
             * through MirrorEnemyGfx with the $ec == 5 EggExc (right column HFlip + VFlip; see
             * draw_spiny_egg).  Walking Spiny ($ec = 0): rows $24/$2a, generic 2-frame animation
             * while (FrameCounter & 8) == 0, HFlip through Enemy_MovingDir (flipped when moving
             * left), no symmetry mirroring.  Defeated (state 2 + upside): VerticalFlipFlag swaps
             * rows 1/2 with VFlip (CheckForVerticalFlip for $ef < $15) and CheckDefeatedState sets
             * $ec = 0, so MirrorEnemyGfx does not run: frame 1, all tiles follow the moving-direction
             * flip (plus VFlip), rows 1/2 swapped. */
            int fr = ((e->state == 0 || e->state == 5) && (g->tick & 8) == 0) ? 1 : 0;
            if (e->state == 5)
                draw_spiny_egg(S_SPINY_EGG[fr].t, sx - 1, (sy + e->h) - 24);
            else if (e->state == 2 && e->upside)
                draw_spr6_ex(S_SPINY[0].t, sx - 1, (sy + e->h) - 24, 2, e->dir < 0, 0, 2, 0, -1);
            else
                draw_spr6_ex(S_SPINY[fr].t, sx - 1, (sy + e->h) - 24, 2, e->dir < 0, 0, 0, 0, -1);
            break;
        }
        case EN_HAMMER: {
            /* Hammer Bro (CheckForHammerBro 13804 / CheckDefeatedState 13868): offset $a8 is
             * replaced by $b4 (throw pose) when state d3 is set; state 0 and the throw pose
             * animate between their two frames while (FrameCounter & 8) == 0, the jumping state
             * (d0 set, d3 clear) keeps frame 1.  DrawSpriteObject mirrors the 16-px sprite by
             * Enemy_MovingDir (flipped when facing left).  A defeated Hammer Bro (state d5 ->
             * state 2 + upside, frame 1) gets VerticalFlipFlag: rows 0/2 swapped + VFlip on all
             * tiles (vmode 1, CheckForVerticalFlip for $ef >= $15).  EnemyAttributeData[$05] = 1
             * (palette 1). */
            int fr;
            if (e->hb_flags & 8) fr = on8 ? 3 : 2;
            else if ((e->hb_flags & 1) == 0) fr = on8 ? 1 : 0;
            else fr = 0;
            if (e->state == 2 && e->upside) fr = 0;
            int vm = (e->state == 2 && e->upside) ? 1 : 0;
            draw_spr6_ex(S_HAMMER[fr].t, sx - 1, (sy + e->h) - 24, 1, e->dir < 0, 0, vm, 0, -1);
            break;
        }
        case EN_BOWSER: {
            /* BowserGfxHandler (10264) + EnemyGfxHandler: the front half is drawn at the front
             * object's position (Enemy_Y_Position, 3 rows = 24 px; second frame when the mouth
             * bit $80 is set), the rear half 16 px behind (-16 facing right, +16 facing left)
             * and 8 px lower.  A defeated Bowser (state bit 5) is flipped vertically (rows
             * reversed + VFlip) and his rear part is raised by 16 px.  Both halves use the
             * feet bit (body controls bit 0) for their second frame. */
            int flip = e->dir < 0;
            /* state bit 5 ($20, port e->state == 2 + upside): flipped vertically; Bowser falling
             * from the collapsed bridge (state $40) keeps his normal orientation. */
            int dying = (e->state == 2 && e->upside);
            int vm = dying ? 1 : 0;
            int front_frame = (e->bow_body & 0x80) ? 1 : 0;
            int rear_frame = (e->bow_body & 0x01) ? 1 : 0;
            (void)frame;
            draw_spr6_ex(S_BOWSER_F[front_frame].t, sx, sy, 1, flip, 0, vm, 0, -1);
            draw_spr6_ex(S_BOWSER_R[rear_frame].t, sx + (flip ? 16 : -16), sy + (dying ? -8 : 8), 1, flip, 0, vm, 0, -1);
            break;
        }
        case EN_BULLET:
            /* Bullet Bills are drawn by draw_bullet_bills: after the background grid, or in
             * the behind-background pass while their EnemyFrameTimer (e->timer) is running. */
            break;
        case EN_BOWSER_FIRE:
            /* ProcBowserFlame (10363): three 8-px tiles $51,$52,$53 side by side at the
             * object's position, palette 2, vertically flipped every other frame
             * (FrameCounter bit 1). */
            draw_spr_tile(0x51, sx,      sy, 2, 0, (g->tick & 2) ? 1 : 0, -1);
            draw_spr_tile(0x52, sx + 8,  sy, 2, 0, (g->tick & 2) ? 1 : 0, -1);
            draw_spr_tile(0x53, sx + 16, sy, 2, 0, (g->tick & 2) ? 1 : 0, -1);
            break;
        default: {
            if (!game_is_firebar(e->type)) {
                draw_spr6_ex(S_BUZZY[frame].t, sx - 1, (sy + e->h) - 24, 1, e->vx < 0.0f, 0, 0, 0, -1);
                break;
            }
            /* DrawFirebar (14236) via ProcFirebar: the centre sprite plus balls 0..4 (short) /
             * 0..10 (long) at GetFirebarPosition offsets (dx/dy from the bar centre), tile
             * $64/$65 alternating every four frames, palette 2, both flips set every eight
             * frames; nothing is drawn while the bar is off the right edge (SkipFBar). */
            if (e->x - g->cam_x > 255.0f) break;
            int tile = ((g->tick >> 2) & 1) ? 0x65 : 0x64;
            int fl = (g->tick >> 3) & 1;
            draw_spr_tile(tile, sx, sy, 2, fl, fl, -1);
            int nballs = game_firebar_balls(e);
            for (int k = 0; k < nballs; k++) {
                int dx = 0, dy = 0;
                game_firebar_ball(e, k, &dx, &dy);
                draw_spr_tile(tile, sx + dx, sy + dy, 2, fl, fl, -1);
            }
            break;
        }
        }
    }
}

/* Bullet Bills fired by cannons (DrawEnemyObject with the CheckForBulletBillCV setup: row $cc,
 * palette 3, $02 = Enemy_Y_Position - 1, HFlip by MovingDir => flipped when facing left; a
 * defeated bill (state 2 + upside) gets VerticalFlipFlag: rows 0<->2 swapped + VFlip, vmode 1).
 * behind != 0 draws the bills still inside their EnemyFrameTimer window (timer > 0, attribute
 * bit $20 = behind the background) before the background grid, so they slide out of the cannon
 * art; behind == 0 draws the rest in front. */
static void draw_bullet_bills(const Game *g, int behind) {
    for (int i = 0; i < MAX_ENEMIES; i++) {
        const Enemy *e = &g->enemies[i];
        if (!e->active || e->type != EN_BULLET) continue;
        if ((e->timer > 0) != (behind != 0)) continue;
        int sx = world_sx(g, e->x);
        int sy = (int)floorf(e->y);
        int vm = (e->state == 2 && e->upside) ? 1 : 0;
        draw_spr6_ex(S_BULLET.t, sx - 1, (sy + e->h) - 24 - 1, 3, e->dir < 0, 0, vm, 0, -1);
    }
}

/* Hammers thrown by Hammer Bros (DrawHammer 13199): two 8x8 sprites, palette 3, tiles
 * FirstSprTilenum {$80,$82,$81,$83} / SecondSprTilenum {$81,$83,$80,$82} at the offset tables
 * FirstSprXPos/FYPos and SecondSprXPos/YPos.  The phase is (FrameCounter >> 2) & 3 while the
 * hammer is in flight (Misc_State & $7f == 1) and 0 during the wind-up; phases 2 and 3 use
 * HammerSprAttrib $c3 (horizontal + vertical flip). */
static void draw_hammers(const Game *g) {
    static const uint8_t FX[4] = {0x04, 0x00, 0x04, 0x00}; /* FirstSprXPos */
    static const uint8_t FY[4] = {0x00, 0x04, 0x00, 0x04}; /* FirstSprYPos */
    static const uint8_t SX[4] = {0x00, 0x08, 0x00, 0x08}; /* SecondSprXPos */
    static const uint8_t SY[4] = {0x08, 0x00, 0x08, 0x00}; /* SecondSprYPos */
    static const uint8_t T1[4] = {0x80, 0x82, 0x81, 0x83}; /* FirstSprTilenum */
    static const uint8_t T2[4] = {0x81, 0x83, 0x80, 0x82}; /* SecondSprTilenum */
    for (int i = 0; i < 9; i++) {
        const Hammer *h = &g->hammers[i];
        if (!h->active) continue;
        int ph = (h->state == 1) ? ((g->tick >> 2) & 3) : 0;
        int sx = world_sx(g, h->x), sy = (int)floorf(h->y);
        int fl = (ph >= 2) ? 1 : 0; /* HammerSprAttrib: $03, $03, $c3, $c3 */
        draw_spr_tile(T1[ph], sx + FX[ph], sy + FY[ph], 3, fl, fl, -1);
        draw_spr_tile(T2[ph], sx + SX[ph], sy + SY[ph], 3, fl, fl, -1);
    }
}

/* Jumpsprings (Enemy ID $18..$1a, JumpspringHandler + EnemyGfxHandler): 16x24 sprites at
 * Enemy_X_Position - ScreenLeft_X_Pos (world_sx WITHOUT the usual -1: DrawEnemyObjRow uses
 * Enemy_Rel_XPos directly) and Enemy_Y_Position = Jumpspring_FixedYPos + Jumpspring_Y_PosData
 * {$08,$10,$08,$00}.  Palette 2; MirrorEnemyGfx mirrors the right column (HFlip) and
 * CheckToMirrorJSpring sets VFlip on rows 1 and 2 of every jumpspring frame ($82/$c2).
 * The handler advances JumpspringAnimCtrl after drawing, so the frame currently on screen
 * for the animating spring is js_draw_anim / js_draw_y. */
static void draw_springs(const Game *g) {
    static const uint8_t FRAME[5] = { 0, 1, 2, 1, 0 }; /* $18, $19, $1a, $19, $18 */
    for (int i = 0; i < g->nsprings; i++) {
        const Spring *sp = &g->springs[i];
        if (!sp->active) continue;
        int sx = world_sx(g, sp->x);
        int anim = 0, sy = sp->fixed_y;
        if (g->js_spring == i + 1) {
            anim = g->js_draw_anim;
            if (anim < 0 || anim > 4) anim = 0;
            sy = g->js_draw_y;
        }
        draw_spr6_ex(S_SPRING[FRAME[anim]].t, sx, sy, 2, 0, 1, 0, 1, -1);
    }
}

/* Vines (DrawVine, 13104): each vine piece is six 8x8 sprites stacked vertically 8 px apart,
 * tile $e1 (the top sprite of the first piece is $e0), palette 1, BG priority bit $20 (drawn
 * behind all background tiles, including the HUD text), staggered: sprites 1, 3, 5 are shifted
 * 6 px to the right and horizontally flipped.  Piece 0 starts at the vine top (slot 5's
 * Enemy_Y_Position), piece 1 48 px lower (VineYPosAdder[1] = $30), and the second piece on
 * the main-area vine is what fills the lower half of the screen-high stalk.
 * Y coordinates wrap in 8 bits exactly like the OAM byte (SixSpriteStacker's +8 overflows
 * modulo 256) and ChkFTop culls each sprite by the unsigned byte difference
 * `VineStart_Y_Position - Sprite_Y_Position >= 100`.  For the main vine the top byte runs
 * from 80 down to 240 (-16): piece 0 wraps through 240..255 / 0..31 (sprites below the
 * screen bottom are simply not visible) and piece 1 covers 32..79, while ChkFTop hides
 * everything below the block top (VineStart_Y_Position = 80).  The growing 96-px stalk
 * therefore spans the entire playfield from y = 0 to the bumped block. */
static void draw_vines(const Game *g) {
    if (g->vine_flag <= 0 || g->vine_height < 8) return; /* VineObjectHandler: < 8 px not drawn */
    int vx = g->cloud_override ? 4 * TS : g->vine_block_col * TS;
    int sx = world_sx(g, (float)vx);
    int start = (int)((unsigned)(int)floorf(g->vine_start_y) & 0xFFu);
    int top = (int)((unsigned)(int)floorf(g->vine_top) & 0xFFu);
    for (int piece = 0; piece < g->vine_flag && piece < 2; piece++) {
        int base = (top + (piece ? 48 : 0)) & 0xFF;
        for (int k = 0; k < 6; k++) {
            int sy = (base + k * 8) & 0xFF;
            /* ChkFTop: keep only sprites within 99 px before the original start
             * (unsigned byte subtraction; sy = 240..255 stays off the bottom edge). */
            if (((start - sy) & 0xFF) >= 100) continue;
            int tile = (piece == 0 && k == 0) ? 0xE0 : 0xE1;
            draw_spr_tile(tile, sx + ((k & 1) ? 6 : 0), sy, 1, (k & 1) ? 1 : 0, 0, -1);
        }
    }
}

/* behind != 0: pass drawn BEFORE the background grid.  A power-up that is still rising out
 * of its block keeps the original background priority bit (Enemy_SprAttrib+5 = $20 from
 * SetupPowerUp) and is drawn here so the block tiles cover its lower part; while fewer than
 * ITEM_EMERGE_HIDDEN steps are done (Enemy_State < 6, ChkPUSte) it is not drawn at all.
 * behind == 0: normal foreground pass (power-ups that finished emerging, fireballs,
 * fireworks, lifts, popups). */
static void draw_items(const Game *g, int behind) {
    for (int i = 0; i < MAX_ITEMS; i++) {
        const Item *it = &g->items[i];
        if (!it->active) continue;
        int emerging = (it->emerge > 0);
        if (emerging != behind) continue;
        if (emerging && (ITEM_EMERGE_STEPS - it->emerge) < ITEM_EMERGE_HIDDEN) continue;
        int sx = world_sx(g, it->x), sy = (int)floorf(it->y);
        /* Power-up graphics from DrawPowerUp / PowerUpGfxTable / PowerUpAttributes:
         * DrawPowerUp passes flip control $03 = 1, and DrawSpriteObject only flips when bit 1
         * of $03 is set (lsr; lsr; bcc) — so both rows are drawn normally, left tile then
         * right tile, with NO horizontal flip.  Afterwards flowers and stars get the palette
         * of the top row cycled and an explicit HFlip bit on the RIGHT sprites only
         * (FlipPUpRightSide), which is what makes those sprites symmetric. */
        if (it->kind == ITEM_MUSHROOM || it->kind == ITEM_1UP) {
            /* PowerUpGfxTable: 76 77 / 78 79; regular mushroom palette 2, 1-up palette 1 */
            int pal = (it->kind == ITEM_1UP) ? 1 : 2;
            draw_spr_tile(0x76, sx,     sy,     pal, 0, 0, -1);
            draw_spr_tile(0x77, sx + 8, sy,     pal, 0, 0, -1);
            draw_spr_tile(0x78, sx,     sy + 8, pal, 0, 0, -1);
            draw_spr_tile(0x79, sx + 8, sy + 8, pal, 0, 0, -1);
        } else if (it->kind == ITEM_FLOWER) {
            /* fire flower: top row D6 D6 cycles palettes 0..3 every two frames, bottom row
             * D9 D9 keeps palette 1; only the right-hand tiles are horizontally flipped */
            int pal = (g->tick >> 1) & 3;
            draw_spr_tile(0xD6, sx,     sy,     pal, 0, 0, -1);
            draw_spr_tile(0xD6, sx + 8, sy,     pal, 1, 0, -1);
            draw_spr_tile(0xD9, sx,     sy + 8, 1,   0, 0, -1);
            draw_spr_tile(0xD9, sx + 8, sy + 8, 1,   1, 0, -1);
        } else {
            /* star: both rows cycle palettes 0..3; left column as-is, right column HFlip */
            int pal = (g->tick >> 1) & 3;
            draw_spr_tile(0x8D, sx,     sy,     pal, 0, 0, -1);
            draw_spr_tile(0x8D, sx + 8, sy,     pal, 1, 0, -1);
            draw_spr_tile(0xE4, sx,     sy + 8, pal, 0, 0, -1);
            draw_spr_tile(0xE4, sx + 8, sy + 8, pal, 1, 0, -1);
        }
    }
    if (behind) return; /* the background-priority pass only contains emerging power-ups */
    /* Player fireballs (DrawFireball): a single 8x8 sprite, tile $64/$65 alternating every
     * 4 frames, palette 2, both flips set when bit 3 of the frame counter is set.
     * Explosion (DrawExplosion_Fireball / DrawExplosion_Fireworks): 4 sprites in a 16x16
     * square, tile $68 -> $67 -> $66 for two frames each, flipped into the four quadrants. */
    for (int i = 0; i < MAX_FIREBALLS; i++) {
        const Fireball *f = &g->fireballs[i];
        if (!f->active) continue;
        int sx = world_sx(g, f->x), sy = (int)floorf(f->y);
        if (f->explode > 0) {
            static const uint8_t expl_tile[3] = { 0x68, 0x67, 0x66 };
            int e = 6 - f->explode;
            if (e < 0) e = 0;
            if (e > 5) e = 5;
            uint8_t t = expl_tile[e / 2];
            draw_spr_tile(t, sx - 4, sy - 4, 2, 0, 0, -1);
            draw_spr_tile(t, sx + 4, sy - 4, 2, 0, 1, -1);
            draw_spr_tile(t, sx - 4, sy + 4, 2, 1, 0, -1);
            draw_spr_tile(t, sx + 4, sy + 4, 2, 1, 1, -1);
        } else {
            int tile = ((g->tick >> 2) & 1) ? 0x65 : 0x64;
            int fl = (g->tick >> 3) & 1;
            draw_spr_tile(tile, sx, sy, 2, fl, fl, -1);
        }
    }
    /* Fireworks at the end of a level (RunFireworks): 16x16, 3 phases of 8 frames using
     * ExplosionTiles $68 / $67 / $66, palette 2, the four sprites flipped into quadrants. */
    for (int i = 0; i < MAX_FIREWORKS; i++) {
        const Firework *fw = &g->fireworks[i];
        if (!fw->active) continue;
        static const uint8_t fw_tile[3] = { 0x68, 0x67, 0x66 };
        int phase = fw->timer / 8;
        if (phase < 0) phase = 0;
        if (phase > 2) phase = 2;
        uint8_t t = fw_tile[phase];
        int sx = world_sx(g, fw->x), sy = (int)floorf(fw->y);
        draw_spr_tile(t, sx - 4, sy - 4, 2, 0, 0, -1);
        draw_spr_tile(t, sx + 4, sy - 4, 2, 0, 1, -1);
        draw_spr_tile(t, sx - 4, sy + 4, 2, 1, 0, -1);
        draw_spr_tile(t, sx + 4, sy + 4, 2, 1, 1, -1);
    }
    for (int i = 0; i < 8; i++) {
        const Platform *pl = &g->platforms[i];
        if (!pl->active) continue;
        int sx = world_sx(g, pl->x), sy = (int)floorf(pl->y);
        if (pl->small) {
            /* DrawSmallPlatform (14309): six 8-px sprites of the girder tile $5b, sprite
             * palette 2, three per row (24 px): the first row at Enemy_Y_Position, the second
             * at (Y + $80) & $ff.  A row is moved off screen ($f8) when its Y is above the
             * status bar ($20 = 32). */
            for (int b = 0; b < 2; b++) {
                int yy = ((int)pl->y + (b ? 128 : 0)) & 0xFF;
                if (yy < 32) continue;
                for (int k = 0; k < 3; k++) draw_spr_tile(0x5B, sx + k * 8, yy, 2, 0, 0, -1);
            }
            continue;
        }
        /* DrawLargePlatform (13332): six 8-px sprites of the girder tile $5b, sprite palette 2,
         * laid out horizontally (cloud areas use the puff tile $75); in castle areas
         * (AreaType 3) ShrinkPlatform moves the last two sprites off screen, so a 1-4 platform
         * shows only 4 tiles (32 px, matching its bounding box control 5). */
        uint8_t tile = g->cloud_override ? 0x75 : 0x5B;
        int n = pl->w / 8;
        for (int k = 0; k < n; k++) draw_spr_tile(tile, sx + k * 8, sy, 2, 0, 0, -1);
    }
    /* debris popups as small squares */
    for (int i = 0; i < MAX_POPUPS; i++) {
        const Popup *q = &g->popups[i];
        if (!q->active) continue;
        if (q->kind == 1) {
            int sx = world_sx(g, q->x), sy = (int)floorf(q->y);
            for (int yy = 0; yy < 6; yy++) for (int xx = 0; xx < 6; xx++) put_px(sx + xx, sy + yy, 0x27);
        } else if (q->kind == 0) {
            char buf[8]; snprintf(buf, sizeof(buf), "%d", q->value);
            int sx = world_sx(g, q->x), sy = (int)floorf(q->y);
            for (int k = 0; buf[k]; k++) draw_bg_tile(char_tile(buf[k]), sx + k * 8, sy, 2);
        } else if (q->kind == 3) {
            /* 1-UP text over the collected green mushroom */
            int sx = world_sx(g, q->x), sy = (int)floorf(q->y);
            draw_bg_tile(0x01, sx, sy, 2);
            draw_bg_tile(char_tile('U'), sx + 8, sy, 2);
            draw_bg_tile(char_tile('P'), sx + 16, sy, 2);
        } else if (q->kind == 5) {
            /* chain floatey number (FloateyNumTileData): control 1..10 shows its point value,
             * control 11 ($0b) is the 1-UP number */
            int sx = world_sx(g, q->x), sy = (int)floorf(q->y);
            if (q->value >= FLOATEY_CONTROL_1UP) {
                draw_bg_tile(0x01, sx, sy, 2);
                draw_bg_tile(char_tile('U'), sx + 8, sy, 2);
                draw_bg_tile(char_tile('P'), sx + 16, sy, 2);
            } else {
                char buf[8]; snprintf(buf, sizeof(buf), "%d", game_floatey_points(q->value));
                for (int k = 0; buf[k]; k++) draw_bg_tile(char_tile(buf[k]), sx + k * 8, sy, 2);
            }
        } else if (q->kind == 4) {
            /* jumping coin from a bumped block (JCoinGfxHandler): two 8x8 sprites with the
             * same tile from JumpingCoinTiles ($60..$63, changing every 2 frames), palette 2,
             * the lower sprite vertically flipped. */
            static const uint8_t coin_tiles[4] = { 0x60, 0x61, 0x62, 0x63 };
            uint8_t t = coin_tiles[(g->tick >> 1) & 3];
            int sx = world_sx(g, q->x), sy = (int)floorf(q->y);
            draw_spr_tile(t, sx, sy,     2, 0, 0, -1);
            draw_spr_tile(t, sx, sy + 8, 2, 0, 1, -1);
        }
    }
    /* Brick shatter chunks (DrawBrickChunks 14162): four 8x8 sprites of tile $84, sprite
     * palette 3.  The two left-hand sprites are at the moving block-object X (orig_x - t),
     * the two right-hand sprites are mirrored via Block_Orig_XPos (orig_x + t + 7: +6 and the
     * carry of the original `sec / sbc Block_Rel_XPos` is always 1 since the left object moved
     * left, verified against FCEUX OAM: left x=118/right x=127 on the first tick); the
     * top pair sits at object 0's Y and the bottom pair 8 px lower at object 1's Y.
     * Every frame the OAM attribute flips come from FrameCounter bits 3 and 2:
     * ((FrameCounter << 4) & $c0) | 3 -> VFlip = bit 3, HFlip = bit 2. */
    if (g->brick_chunks.active) {
        const BrickChunks *bc = &g->brick_chunks;
        int fh = (g->tick & 4) ? 1 : 0;
        int fv = (g->tick & 8) ? 1 : 0;
        int lx = world_sx(g, (float)bc->x);
        int rx = world_sx(g, (float)(2 * bc->orig_x - bc->x + 7));
        for (int j = 0; j < 2; j++) {
            int yy = bc->y[j];
            if (yy < 0 || yy >= SCREEN_H) continue;
            draw_spr_tile(0x84, lx, yy, 3, fh, fv, -1);
            draw_spr_tile(0x84, rx, yy, 3, fh, fv, -1);
        }
    }
}

/* ------------------------------------------------------------------ screens */

static void draw_hud(const Game *g) {
    int pl = g->cur_player & 1;
    const char *name = pl == 0 ? "MARIO" : "LUIGI";
    draw_text_tiles(name, 3, 2, 2);
    draw_uint(g->score[pl], 6, 3, 3, 2);
    draw_bg_tile(0x2E, 11 * 8, 3 * 8, 3); /* coin icon uses BG palette 3 (orange) */
    draw_bg_tile(0x29, 12 * 8, 3 * 8, 2); /* x */
    draw_uint(g->coins[pl], 2, 13, 3, 2);
    draw_text_tiles("WORLD", 18, 2, 2);
    char wl[4];
    wl[0] = (char)('0' + g->world);
    wl[1] = '-';
    wl[2] = (char)('0' + g->level);
    wl[3] = 0;
    draw_text_tiles(wl, 18, 3, 2);
    draw_text_tiles("TIME", 25, 2, 2);
    draw_uint(g->time_left, 3, 26, 3, 2);
}

static void draw_title(const Game *g) {
    g_pal = TITLE_PAL;
    g_backdrop_override = -1;
    clear_screen();
    for (int ty = 0; ty < 30; ty++) {
        for (int tx = 0; tx < 32; tx++) {
            int tile = TITLE_NT[ty * 32 + tx];
            int attr = TITLE_ATTR[(ty / 4) * 8 + (tx / 4)];
            int shift = ((ty & 2) ? 4 : 0) + ((tx & 2) ? 2 : 0);
            int pal = (attr >> shift) & 3;
            /* menu cursor: tile 0xCE on row 18 is 1P; move it to row 20 for 2P */
            if (tx == 9 && ty == 18) tile = g->title_sel ? 0x24 : 0xCE;
            if (tx == 9 && ty == 20) tile = g->title_sel ? 0xCE : 0x24;
            /* top score digits on row 23, columns 17..22 */
            if (ty == 23 && tx >= 17 && tx <= 22) {
                int digit = (g->top_score / (int)pow(10.0, 22 - tx)) % 10;
                tile = digit;
            }
            draw_bg_tile(tile, tx * 8, ty * 8, pal);
        }
    }
}

static void draw_centered(const char *s, int row, int bg_pal) {
    int len = (int)strlen(s);
    draw_text_tiles(s, (32 - len) / 2, row, bg_pal);
}

static void draw_play(const Game *g) {
    /* Area palette: base palette by AreaType, the level's BackgroundColorCtrl / AreaStyle
     * overrides (per-level day / night / snow / mushroom palette) and the ColorRotation
     * shimmer on palette 3 (see game_area_palette in game.c).  pal[0] is the backdrop. */
    uint8_t area_pal_buf[32];
    game_area_palette(g, area_pal_buf);
    /* AxeObj (4035): when the renderer decodes the axe object (column 141, 22 columns ahead
     * of the camera -> cam_x >= (141-22)*16 = 1904) it loads BowserPaletteData into sprite
     * palette 1 (PPU $3f14: 0f,1a,30,27) so Bowser is drawn green/white/orange. */
    if (g->lvl && g->lvl->area_type == 3 && g->has_axe) {
        float pal_at = (float)((g->axe_col - 22) * TS);
        if (g->cam_x >= pal_at) {
            area_pal_buf[20] = 0x0F; area_pal_buf[21] = 0x1A;
            area_pal_buf[22] = 0x30; area_pal_buf[23] = 0x27;
        }
    }
    const uint8_t *area_pal = area_pal_buf;
    g_pal = area_pal;
    g_backdrop_override = -1;
    clear_screen();
    /* Vines (DrawVine) carry the BG priority bit $20 and are drawn BEFORE the background
     * grid and status bar: the original hides them behind every non-transparent background
     * pixel (block tiles, HUD letters, coin icon).  This matters once the 96-px main-area
     * vine reaches the top of the screen and passes behind the HUD area. */
    draw_vines(g);
    /* Status bar next: in the original it is background tiles (nametable rows 2-3, NES y 16..31)
     * and sprites are always drawn in front of the background, so a player walking on top of
     * the row-0 bricks (1-2 ceiling route, box top Y = 0 -> sprite y = 16..31) is drawn over
     * the HUD text; the playfield rows start at y = 32 and never overlap the HUD. */
    g_pal = area_pal;
    draw_hud(g);
    /* Player sprite palette: Mario, Luigi or Fiery from the original PlayerColors table
     * (GetPlayerColors writes these colours into sprite palette 0).  Star power only cycles
     * the palette bits (CyclePlayerPalette), so palette 0 keeps the player's own colours and
     * palettes 1-3 are the level's regular sprite palettes. */
    uint8_t pp[32];
    memcpy(pp, area_pal, 32);
    if (g->p.power == 2) {
        pp[17] = 0x37; pp[18] = 0x27; pp[19] = 0x16;
    } else if ((g->cur_player & 1) == 1) {
        pp[17] = 0x30; pp[18] = 0x27; pp[19] = 0x19;
    }
    /* Star flag on the castle (star flag object, tiles $54..$57, palette 2).  The original
     * attribute byte $22 sets the background priority bit, so it is drawn BEFORE the
     * background: hidden behind the castle bricks while low, it appears above the tower as
     * it rises (RaiseFlagSetoffFWorks). */
    if (g->has_star_flag) {
        int fx = world_sx(g, g->star_flag_x);
        int fy = g->star_flag_y_cur;
        draw_spr_tile(0x54, fx,     fy,     2, 0, 0, -1);
        draw_spr_tile(0x55, fx + 8, fy,     2, 0, 0, -1);
        draw_spr_tile(0x56, fx,     fy + 8, 2, 0, 0, -1);
        draw_spr_tile(0x57, fx + 8, fy + 8, 2, 0, 0, -1);
    }
    /* A player standing behind the background (pipe-intro scene: BG priority bit set, like
     * the original Player_SprAttrib $20) is drawn first so the pipe tiles painted below
     * cover him. */
    int behind = (g->mode == GM_PLAY && g->p.behind_bg != 0);
    g_pal = pp;
    if (behind) { g_pal = pp; draw_player(g); }
    /* Power-ups rising out of a block (BG priority bit $20) are drawn before the grid, so
     * they grow out from behind the block instead of passing over its front face. */
    g_pal = pp;
    draw_items(g, 1);
    g_pal = area_pal;
    draw_bullet_bills(g, 1); /* Bullet Bills still in their 10-frame behind-BG pose */
    int cam = (int)floorf(g->cam_x);
    int c0 = cam / TS;
    int c1 = (cam + SCREEN_W - 1) / TS;
    if (c1 >= g->width) c1 = g->width - 1;
    for (int c = c0; c <= c1; c++) {
        int sx = c * TS - cam;
        for (int r = 0; r < MAX_ROWS; r++) {
            int idx = c * MAX_ROWS + r;
            int m = g->grid[idx];
            if (!m) continue;
            int yoff = 0;
            for (int b = 0; b < MAX_BUMPS; b++) {
                if (g->bumps[b].timer > 0 && g->bumps[b].col == c && g->bumps[b].row == r) {
                    int t = g->bumps[b].timer;
                    if (t > 6) yoff = -(10 - t) * 2; else yoff = -t * 2;
                }
            }
            draw_metatile(m, sx, HUD_H + r * TS, yoff);
        }
    }
    /* Balance platform ropes (DrawEraseRope 10746 / SetupPlatformRope 10806): the original
     * writes BG tiles into the nametable at the rope's 16-px column: $a2/$a3 (rope, palette 1)
     * or $24/$24 (blank).  The static rope of 3-3 is part of the grid; row[] only holds the
     * rows the game has overwritten since the area loaded. */
    g_pal = area_pal;
    for (int r = 0; r < g->nropes; r++) {
        const RopeCol *rc = &g->ropes[r];
        int sx = rc->col * 8 - cam;
        if (sx <= -16 || sx >= SCREEN_W) continue;
        for (int row = 0; row < 30; row++) {
            uint8_t st = rc->row[row];
            if (!st) continue;
            int yy = row * 8;
            if (yy < HUD_H) continue;
            if (st == 1) {
                draw_bg_tile(0xA2, sx, yy, 1);
                draw_bg_tile(0xA3, sx + 8, yy, 1);
            } else {
                /* $24/$24: blank tiles overwrite whatever the grid put in that nametable row */
                fill_rect_backdrop(sx, yy, 16, 8);
            }
        }
    }
    /* Warp zone room banner (ScrollLockObject_Warp -> WriteGameText / PrintWarpZoneNumbers):
     * "WELCOME TO WARP ZONE!" written over the nametable at tile row 12 from column 4 and the
     * warp numbers ("4 3 2" for World 1-2) at row 17, columns 5, 13 and 21 (PPU $2584 / $2625,
     * $262D, $2635), background palette 2 = white on the black underground backdrop. */
    if (g->warp_zone) {
        g_pal = area_pal;
        draw_text_tiles("WELCOME TO WARP ZONE!", 4, 12, 2);
        static const int WARP_NUM_COL[3] = { 5, 13, 21 };
        for (int i = 0; i < 3; i++) {
            int n = game_warp_number(g, i);
            if (n >= 1 && n <= 8) draw_bg_tile(char_tile((char)('0' + n)), WARP_NUM_COL[i] * 8, 17 * 8, 2);
        }
    }
    /* Flagpole flag object (FlagpoleObject / FlagpoleGfxHandler): tile $7e (triangle),
     * $7f (skull) and $7e again, at (flag column - 8, flag Y), palette 1, no flips.
     * Once the pole is grabbed (FlagpoleCollisionYPos != 0) FlagpoleGfxHandler also draws
     * the floatey number of the points earned: two 8x8 sprite tiles at X = flag X + 20
     * (Enemy_Rel_XPos + 8 + 12) and +8, Y = FlagpoleFNum_Y_Pos, palette 1.  The tiles
     * (FlagpoleScoreNumTiles, sprite table $f6..$fa hold digit pairs, $fb = "0",
     * $50 = "00") show 5000 / 2000 / 800 / 400 / 100 by FlagpoleScore index 0..4.
     * The number floats up 2 px/frame from Y = 176 while the flag descends and stops at
     * GiveFPScr (game.c: flag_fnum_y). */
    if (g->has_flag) {
        int fx = world_sx(g, g->flag_x) - 8;
        int fy = (int)floorf(g->flag_y);
        draw_spr_tile(0x7E, fx, fy, 1, 0, 0, -1);
        draw_spr_tile(0x7F, fx + 8, fy, 1, 0, 0, -1);
        draw_spr_tile(0x7E, fx + 8, fy + 8, 1, 0, 0, -1);
        if (g->flag_phase > 0) {
            static const uint8_t FP_TILES[5][2] = {
                { 0xF9, 0x50 }, /* "5000" */
                { 0xF7, 0x50 }, /* "2000" */
                { 0xFA, 0xFB }, /* "800"  */
                { 0xF8, 0xFB }, /* "400"  */
                { 0xF6, 0xFB }, /* "100"  */
            };
            int idx = g->flag_score_idx;
            if (idx < 0 || idx > 4) idx = 4;
            int nx = fx + 20;
            int ny = (int)floorf(g->flag_fnum_y);
            draw_spr_tile(FP_TILES[idx][0], nx, ny, 1, 0, 0, -1);
            draw_spr_tile(FP_TILES[idx][1], nx + 8, ny, 1, 0, 0, -1);
        }
    }
    g_pal = pp;
    draw_items(g, 0);
    if (g->has_toad) {
        /* Retainer object $35 of the castle ending (InitRetainerObj: fixed Y $b8).  CheckToAnimateEnemy
         * (13841-13851) / EnemyGfxHandler pick the graphics row by WorldNumber:
         *  - worlds 1-7: mushroom retainer / Toad, row $a2 ($cd/$ce/$cf), alternate state $ec = 3
         *    falls through MirrorEnemyGfx, so the left column is drawn as-is and the whole right
         *    column is horizontally flipped;
         *  - world 8 (>= World8): Princess Peach, row $9c ($7a/$7b, $da/$db, $d8/$d8), no mirror
         *    (alternate state 1 < 2 skips MirrorEnemyGfx) and ESRtnr sets the bottom-right sprite
         *    ($d8) to attributes $42 = palette 2 + horizontal flip. */
        int sx = world_sx(g, g->toad_x), sy = (int)floorf(g->toad_y);
        if (g->world >= 8) {
            for (int i = 0; i < 6; i++) {
                int col = i & 1, row = i >> 1;
                draw_spr_tile(S_PRINCESS.t[i], sx + col * 8, sy + row * 8, 2, (i == 5) ? 1 : 0, 0, -1);
            }
        } else {
            draw_spr6_ex(S_TOAD.t, sx, sy, 2, 0, 1, 0, 0, -1);
        }
    }
    draw_springs(g);
    draw_enemies(g);
    draw_hammers(g);
    draw_bullet_bills(g, 0); /* Bullet Bills in flight (in front of the background) */
    if (!behind) draw_player(g);
    /* Air bubbles of the water areas (ProcAirBubbles / DrawBubble): tile $74, palette 2, at
     * the bubble's screen coordinates; only while the player is within the screen vertically
     * (Player_Y_HighPos == 1). */
    if (g->lvl && g->lvl->area_type == 0) {
        int box_top = (int)floorf(g->p.y) + ((g->p.power > 0 && !g->p.crouch) ? 30 : 16) - 32;
        if (box_top >= 0 && box_top < 256) {
            for (int i = 0; i < 3; i++) {
                if (!g->bubbles[i].on) continue;
                draw_spr_tile(0x74, world_sx(g, g->bubbles[i].x), g->bubbles[i].y, 2, 0, 0, -1);
            }
        }
    }
    /* Castle ending messages (PrintVictoryMessages, 1176; background palette 2 = white text
     * on the black castle backdrop).  The original writes the messages into the nametable
     * with VRAM addresses $2148 / $21A7 / $21C5 / $21E3 / $2205 / $224A / $2288 (column 8 row
     * 10 for THANK YOU MARIO!/LUIGI!; the later lines as decoded in the comments):
     *  - worlds 1-7 (MushroomRetainerSaved): at primary counter 2 (128 frames) "BUT OUR
     *    PRINCESS IS IN ANOTHER CASTLE!" is added at row 14 col 5 and row 16 col 5;
     *  - world 8: primary counters 3/4/5/6 (frames 192/256/320/384) add "YOUR QUEST IS OVER."
     *    (row 13 col 7), "WE PRESENT YOU A NEW QUEST." (row 15 col 3), "PUSH BUTTON B" (row 18
     *    col 10) and "TO SELECT A WORLD" (row 20 col 8).  Phase 3 is the message task and
     *    phase 4 keeps them on screen while PlayerEndWorld waits for B. */
    if (g->victory_phase >= 3) {
        g_pal = area_pal;
        const char *thanks = (g->cur_player & 1) ? "THANK YOU LUIGI!" : "THANK YOU MARIO!";
        draw_text_tiles(thanks, 8, 10, 2);
        if (g->world >= 8) {
            if (g->victory_timer >= 192) draw_text_tiles("YOUR QUEST IS OVER.", 7, 13, 2);
            if (g->victory_timer >= 256) draw_text_tiles("WE PRESENT YOU A NEW QUEST.", 3, 15, 2);
            if (g->victory_timer >= 320) draw_text_tiles("PUSH BUTTON B", 10, 18, 2);
            if (g->victory_timer >= 384) draw_text_tiles("TO SELECT A WORLD", 8, 20, 2);
        } else if (g->victory_timer >= 128) {
            draw_text_tiles("BUT OUR PRINCESS IS IN", 5, 14, 2);
            draw_text_tiles("ANOTHER CASTLE!", 5, 16, 2);
        }
    }
}

static void draw_intro(const Game *g) {
    g_pal = PAL_GROUND;
    g_backdrop_override = 0x0F; /* black */
    clear_screen();
    draw_centered("WORLD", 10, 2);
    char wl[8]; snprintf(wl, sizeof(wl), "%d-%d", g->world, g->level);
    draw_centered(wl, 12, 2);
    int pl = g->cur_player & 1;
    draw_centered(pl == 0 ? "MARIO" : "LUIGI", 16, 2);
    draw_text_tiles("x", 14, 18, 2);
    draw_uint(g->lives[pl], 1, 16, 18, 2);
}

void render_frame(SDL_Renderer *ren, const Game *g) {
    if (!ren || !g_tex) return;
    /* Select active mod pack theme (ground, underground, castle, water). */
    g_theme = MOD_THEME_GROUND;
    if ((g->mode == GM_PLAY || g->mode == GM_DEAD || g->mode == GM_CLEAR) && g->lvl) {
        if (g->lvl->area_type == 0) g_theme = MOD_THEME_WATER;
        else if (g->lvl->area_type == 2) g_theme = MOD_THEME_UNDERGROUND;
        else if (g->lvl->area_type == 3) g_theme = MOD_THEME_CASTLE;
    }

    int ms = modpack_scale();
    if (ms >= 4) {
        if (!g_fb_4x) g_fb_4x = (uint8_t *)malloc((size_t)(SCREEN_W * 4) * (size_t)(SCREEN_H * 4) * 3u);
        if (!g_tex_4x) g_tex_4x = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, SCREEN_W * 4, SCREEN_H * 4);
        if (g_fb_4x && g_tex_4x) {
            g_render_scale = 4; g_render_w = SCREEN_W * 4; g_render_h = SCREEN_H * 4; g_render_fb = g_fb_4x;
        } else {
            g_render_scale = 2; g_render_w = SCREEN_W * 2; g_render_h = SCREEN_H * 2; g_render_fb = g_fb_2x;
        }
    } else if (ms == 2 && g_tex_2x) {
        g_render_scale = 2; g_render_w = SCREEN_W * 2; g_render_h = SCREEN_H * 2; g_render_fb = g_fb_2x;
    } else {
        g_render_scale = 1; g_render_w = SCREEN_W; g_render_h = SCREEN_H; g_render_fb = g_fb;
    }

    switch (g->mode) {
    case GM_TITLE:
        draw_title(g);
        break;
    case GM_INTRO:
        draw_intro(g);
        break;
    case GM_GAMEOVER: {
        g_pal = PAL_GROUND; g_backdrop_override = 0x0F; clear_screen();
        draw_centered("GAME OVER", 12, 2);
        break;
    }
    case GM_VICTORY: {
        g_pal = PAL_GROUND; g_backdrop_override = 0x0F; clear_screen();
        draw_centered("COURSE CLEAR!", 9, 2);
        char buf[32];
        snprintf(buf, sizeof(buf), "WORLD %d-%d", g->world, g->level);
        draw_centered(buf, 12, 2);
        int pl = g->cur_player & 1;
        snprintf(buf, sizeof(buf), "SCORE %06d", g->score[pl]);
        draw_centered(buf, 14, 2);
        draw_centered("PRESS START", 18, 2);
        break;
    }
    default:
        draw_play(g);
        break;
    }
    FilterMode fm = filter_get();
    SDL_ScaleMode sm = filter_uses_linear(fm) ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
    SDL_Texture *use_tex = g_tex;
    if (g_render_scale == 4 && g_tex_4x != NULL) {
        SDL_UpdateTexture(g_tex_4x, NULL, g_fb_4x, SCREEN_W * 4 * 3);
        use_tex = g_tex_4x;
    } else if (g_render_scale == 2 && g_tex_2x != NULL) {
        SDL_UpdateTexture(g_tex_2x, NULL, g_fb_2x, SCREEN_W * 2 * 3);
        use_tex = g_tex_2x;
    } else if (filter_scale(fm) == 2 && g_tex_2x != NULL) {
        filter_apply_2x(fm, g_fb, SCREEN_W, SCREEN_H, g_fb_2x);
        SDL_UpdateTexture(g_tex_2x, NULL, g_fb_2x, SCREEN_W * 2 * 3);
        use_tex = g_tex_2x;
    } else {
        SDL_UpdateTexture(g_tex, NULL, g_fb, SCREEN_W * 3);
    }
    SDL_SetTextureScaleMode(use_tex, sm);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, use_tex, NULL, NULL);
}

bool render_init(SDL_Renderer *ren) {
    if (!ren) return false;
    g_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, SCREEN_W, SCREEN_H);
    g_tex_2x = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, SCREEN_W * 2, SCREEN_H * 2);
    return g_tex != NULL && g_tex_2x != NULL;
}

void render_shutdown(void) {
    if (g_tex_4x) { SDL_DestroyTexture(g_tex_4x); g_tex_4x = NULL; }
    if (g_fb_4x) { free(g_fb_4x); g_fb_4x = NULL; }
    if (g_tex_2x) { SDL_DestroyTexture(g_tex_2x); g_tex_2x = NULL; }
    if (g_tex) { SDL_DestroyTexture(g_tex); g_tex = NULL; }
}
