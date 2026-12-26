/*
 * Super Mario Bros. (World) -- own C11 game core (no emulator, no ROM at runtime).
 * Level metatiles, block/pipe/flagpole entities and enemy lists are decoded from
 * the original game data (see tools/gen_assets.py -> assets.h / levels.h).
 */
#include "game.h"
#include "assets.h"
#include "devmenu.h"
#include "sounds.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define PLAYER_W_SMALL 12
#define PLAYER_H_SMALL 16
#define PLAYER_W_BIG   12
#define PLAYER_H_BIG   30
/* Float vertical model used only by the remaining non-jump airborne paths (dev HIGH JUMP,
 * GOD MODE rescue, jumpspring launches, ordinary ledge falls and float-mode stomp bounces).
 * Normal land jumps use the original 8-bit fixed-point InitJS/JumpSwimSub/ImposeGravity
 * engine below and do not read these values. */
#define GRAVITY        0.52f
#define GRAVITY_HOLD   0.18f
#define MAX_FALL       4.8f
/* Land jump tables from InitJS (6084-6123): index = horizontal speed class from
 * Player_XSpeedAbsolute (0: <9, 1: 9..15, 2: 16..24, 3: 25..27, 4: >=28 in 1/16-px units).
 * JumpMForceData / FallMForceData are the weak (A held) / strong (A released or falling)
 * gravity forces, PlayerYSpdData the initial Y_Speed, InitMForceData the initial fraction
 * (0 for every land class; indices 5/6 are the swim strokes used by update_player_water). */
static const int JMF_DATA[7] = { 0x20, 0x20, 0x1e, 0x28, 0x28, 0x0d, 0x04 };
static const int FMF_DATA[7] = { 0x70, 0x70, 0x60, 0x90, 0x90, 0x0a, 0x09 };
static const int YSP_DATA[7] = { -4, -4, -4, -5, -5, -2, -1 };
static const int IMF_DATA[7] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00 };
#define WALK_MAX       1.55f
#define RUN_MAX        2.55f
#define ACCEL          0.085f
#define AIR_ACCEL      0.065f
#define FRICTION       0.09f
#define ENEMY_SPEED    0.50f
#define MAX_TIME_TICKS 24
#define LEVEL_CLEAR_DELAY 150
#define DEATH_DELAY    130
#define SHELL_REVIVE_TICKS 336 /* RevivalRateData $10 * 21 frames: shell wake-up delay */
/* Float-mode stomp bounce (a fall that was not an original land jump; seeded tests):
 * calibrated to give the original bounce heights with this float gravity, about 18-20 px
 * without A (16-19 frames) and about 62 px with A held.  During a land_jump, stomp_bounce
 * instead writes the exact SBnce speed -4 into the fixed-point state. */
#define STOMP_VEL      -4.8f
/* Jumpspring launch (JumpspringHandler: Player_Y_Speed = JumpspringForce, $f9 = -7 without A,
 * $f4 = -12 with a fresh A press during compression; VerticalForce = $70/256 = 0.4375).
 * Calibrated to this port's float gravity (0.52, constant): the same apex heights as the
 * original, ~60 px without A and ~171 px with A (clears the 160-px wall of World 2-1). */
#define SPRING_VEL_LO  -8.2f
#define SPRING_VEL_HI  -13.6f
/* Sprite Y offset of jumpspring frames 1..4 relative to Jumpspring_FixedYPos (Jumpspring_Y_PosData
 * {$08,$10,$08,$00} indexed by anim - 1), and the idle/anim frame heights. */
#define SPRING_FIXED_Y 176

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static uint32_t rnd(Game *g) {
    uint32_t x = g->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g->rng = x ? x : 1;
    return g->rng;
}

static int cell_index(const Game *g, int c, int r) {
    if (c < 0 || c >= g->width || r < 0 || r >= MAX_ROWS) return -1;
    return c * MAX_ROWS + r;
}

static uint8_t classify_metatile(uint8_t m) {
    int pal = m >> 6, idx = m & 0x3F;
    if (pal == 0) {
        if (idx == 1) return CT_SOLID;                 /* black solid metatile */
        if (idx == 0x26) return CT_CLIMB;              /* climbable vine metatile $26 */
        if (idx >= 16 && idx <= 21) return CT_PIPE;    /* pipes */
        if (idx >= 22 && idx <= 27) return CT_SOLID;   /* ledges */
        if (idx >= 28 && idx <= 33) return CT_PIPE;    /* sideways pipes */
        /* $22 = sea weed / coral column of the water areas 2-2 and 7-2: solid in the original
         * block buffer (CheckForSolidMTiles: pal 0 metatiles >= $10).  $24/$25 are the flagpole
         * pole (a background object, not in the block buffer), $26 the climbable vine. */
        if (idx == 0x22) return CT_SOLID;
        return CT_EMPTY;
    }
    if (pal == 1) {
        if (idx == 31 || idx == 32) return CT_HIDDEN;
        if (idx == 24 || idx == 29) return CT_COIN_BRICK; /* $58/$5d: BrickWithCoins */
        if (idx == 17 || idx == 18 || idx == 19 || idx == 20) return CT_BRICK;
        if (idx >= 21 && idx <= 30) return CT_BRICK_ITEM;
        /* $67/$68 are the jumpspring metatiles (pal 1 idx 39/40): they are handled explicitly as
         * a spring (side collision, landing, animation in move_player_x / move_player_y /
         * update_springs), never as ordinary solid ground.  idx 42 keeps the same half-brick
         * look but stays solid. */
        /* $64/$65/$66 are the Bullet Bill cannon art (barrel/top/bottom rows of
         * BulletBillCannon 4095): palette 1, and BlockBuffLowBounds[$05] stores metatiles
         * >= $51, so the original keeps cannons in the block buffer like solid terrain
         * (SolidMTileUpperExt[$61]): Mario bumps into them, can jump on top and stand there. */
        if (idx == 33 || idx == 34 || idx == 36 || idx == 37 || idx == 38 ||
            idx == 41 || idx == 42 || idx == 43 || idx == 44) return CT_SOLID;
        if (idx == 35) return CT_BRIDGE;
        return CT_EMPTY; /* castle/scenery/cannons are background */
    }
    if (pal == 2) {
        if (idx == 8) return CT_SOLID; /* cloud block terrain */
        if (idx == 9) return CT_BRIDGE; /* Bowser's bridge */
        return CT_EMPTY; /* clouds, water/lava surface */
    }
    /* pal 3 */
    if (idx == 0 || idx == 1) return CT_QUESTION;
    if (idx == 2 || idx == 3) return CT_COIN;
    if (idx == 4) return CT_USED;
    if (idx == 5) return CT_AXE;
    return CT_EMPTY;
}

static bool ct_solid(uint8_t ct) {
    return ct == CT_SOLID || ct == CT_BRICK || ct == CT_BRICK_ITEM || ct == CT_QUESTION ||
           ct == CT_USED || ct == CT_PIPE || ct == CT_BRIDGE || ct == CT_COIN_BRICK;
}

int game_tile_at(const Game *g, int c, int r) {
    int i = cell_index(g, c, r);
    return i < 0 ? 0 : g->grid[i];
}

bool game_cell_solid(const Game *g, int c, int r) {
    if (c < 0 || c >= g->width) return true;
    if (r < 0 || r >= MAX_ROWS) return false;
    return ct_solid(g->cell[cell_index(g, c, r)]);
}

int game_world_sx(const Game *g, float x) {
    return (int)floorf(x) - (int)floorf(g->cam_x);
}

/* ------------------------------------------------------------------ firebars (ProcFirebar)
 * The original firebar is an enemy object at the rotation centre (enemy data X+4, Y+4: the
 * loader does not add 8 to identifiers >= $15 and InitShortFirebar adds 4 to both
 * coordinates).  FirebarSpin moves the 16-bit spin state: FirebarSpinState_Low +=/-= speed,
 * FirebarSpinState_High +=/-= carry (or borrow), then the high byte is masked to 5 bits
 * (0..31).  Each frame ProcFirebar calls GetFirebarPosition for the centre and for balls
 * 0..4 (short, identifier $1b-$1e) or 0..10 (long, $1f): the ball offset is
 * FirebarPosLookupTbl[FirebarTblOffsets[ball] + osc] where osc is the low nibble of the
 * angle (or its two's complement when >= 9) for X and the angle+8 for Y; the sign of each
 * component comes from FirebarMirrorData[angle >> 3].  Balls are 8x8 sprites with tiles
 * $64/$65 and palette 2, flipped both ways every eight frames.  Collision uses the exact
 * same ball positions (see player_enemy_collisions). */
static const uint8_t FB_POS_TBL[11 * 9] = {
    0x00,0x01,0x03,0x04,0x05,0x06,0x07,0x07,0x08,
    0x00,0x03,0x06,0x09,0x0b,0x0d,0x0e,0x0f,0x10,
    0x00,0x04,0x09,0x0d,0x10,0x13,0x16,0x17,0x18,
    0x00,0x06,0x0c,0x12,0x16,0x1a,0x1d,0x1f,0x20,
    0x00,0x07,0x0f,0x16,0x1c,0x21,0x25,0x27,0x28,
    0x00,0x09,0x12,0x1b,0x21,0x27,0x2c,0x2f,0x30,
    0x00,0x0b,0x15,0x1f,0x27,0x2e,0x33,0x37,0x38,
    0x00,0x0c,0x18,0x24,0x2d,0x35,0x3b,0x3e,0x40,
    0x00,0x0e,0x1b,0x28,0x32,0x3b,0x42,0x46,0x48,
    0x00,0x0f,0x1f,0x2d,0x38,0x42,0x4a,0x4e,0x50,
    0x00,0x11,0x22,0x31,0x3e,0x49,0x51,0x56,0x58
};
static const uint8_t FB_MIRROR[4] = { 1, 3, 2, 0 };

bool game_is_firebar(int type) {
    return type == EN_FIREBAR || type == EN_FIREBAR_1B || type == EN_FIREBAR_1C ||
           type == EN_FIREBAR_1E || type == EN_FIREBAR_1F;
}

/* FirebarSpinSpdData / FirebarSpinDirData indexed by identifier - $1b. */
static void firebar_params(int type, int *speed, int *dir, int *is_long) {
    switch (type) {
    case EN_FIREBAR_1B: *speed = 0x28; *dir = 0x00; *is_long = 0; break;
    case EN_FIREBAR_1C: *speed = 0x38; *dir = 0x00; *is_long = 0; break;
    case EN_FIREBAR:    *speed = 0x28; *dir = 0x10; *is_long = 0; break;
    case EN_FIREBAR_1E: *speed = 0x38; *dir = 0x10; *is_long = 0; break;
    default:            *speed = 0x28; *dir = 0x00; *is_long = 1; break; /* EN_FIREBAR_1F */
    }
}

int game_firebar_balls(const Enemy *e) {
    return e->fb_long ? 11 : 5;
}

/* GetFirebarPosition for ball `idx` at the current spin state (fb_high already holds the
 * long-firebar $08/$18 adjustment made by ProcFirebar before it draws). */
void game_firebar_ball(const Enemy *e, int idx, int *dx, int *dy) {
    int a = (int)e->fb_high & 0x1f;
    int h = a & 0x0f;
    if (h >= 9) h = 16 - h;
    int v = (a + 8) & 0x0f;
    if (v >= 9) v = 16 - v;
    if (idx < 0 || idx > 10) idx = 0;
    int off = idx * 9;
    int hadd = FB_POS_TBL[off + h];
    int vadd = FB_POS_TBL[off + v];
    int mir = FB_MIRROR[(a >> 3) & 3];
    *dx = (mir & 1) ? hadd : -hadd;
    *dy = (mir & 2) ? vadd : -vadd;
}

static bool solid_px(const Game *g, float x, float y) {
    int c = (int)floorf(x / TS);
    int r = (int)floorf((y - HUD_H) / TS);
    return game_cell_solid(g, c, r);
}

/* Jumpspring metatiles $67 (top) and $68 (base) of the JumpspringObject. */
static bool is_spring_metatile(uint8_t m) { return m == 0x67 || m == 0x68; }

/* Probe for a jumpspring metatile at world pixel (x,y). */
static bool spring_px(const Game *g, float x, float y) {
    int c = (int)floorf(x / TS);
    int r = (int)floorf((y - HUD_H) / TS);
    int i = cell_index(g, c, r);
    return i >= 0 && is_spring_metatile(g->grid[i]);
}

/* A jumpspring metatile blocks the player sideways like solid ground while the spring is
 * idle (PlayerBGCollision -> CheckSideMTiles -> ChkJumpspringMetatiles -> StopPlayerMove);
 * while the compression animation runs (JumpspringAnimCtrl != 0) the side check ignores
 * the jumpspring metatiles. */
static bool spring_block_px(const Game *g, float x, float y) {
    return g->js_anim == 0 && spring_px(g, x, y);
}

/* Index of the jumpspring in the column of the metatile at (x,y), or -1. */
static int spring_at_px(const Game *g, float x, float y) {
    if (!spring_px(g, x, y)) return -1;
    int c = (int)floorf(x / TS);
    for (int i = 0; i < g->nsprings; i++) {
        if (g->springs[i].active && g->springs[i].col == c) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ sound helper */

static void sfx(Game *g, int id) {
    g->last_sfx = id; g->last_sfx_tick = g->tick; g->sfx_count++;
    sounds_play(id);
}
static void sfxp(Game *g, int id) {
    g->last_sfx = id; g->last_sfx_tick = g->tick; g->sfx_count++;
    sounds_play_priority(id);
}

/* SecondaryHardMode ($06cc, InitializeArea 2694-2703): set by PrimaryHardMode (--hard),
 * worlds 6-8 and world 5 level 3+.  Selects hard-mode enemy records, shorter Bowser flame
 * timers (-$10) and faster flame movement ($60 instead of $40 fractional force). */
static bool secondary_hard_mode(const Game *g) {
    return g->hard_mode || g->world >= 6 || (g->world == 5 && g->level >= 3);
}

/* 4-4 and 7-4 are the two castles with loop commands; they use the seamless loop tape
 * (see Game.loop_*). */
static bool is_loop_level_def(const LevelDef *a) {
    return a && ((a->world == 4 && a->level == 4) || (a->world == 7 && a->level == 4));
}

/* ------------------------------------------------------------------ setup */

void game_init(Game *g) {
    memset(g, 0, sizeof(*g));
    g->mode = GM_TITLE;
    g->num_players = 1;
    g->title_sel = 0;
    g->rng = 0x1234567u;
    g->top_score = 0;
    g->world = 1; g->level = 1;
    g->lives[0] = g->lives[1] = 3;
}

void game_return_to_title(Game *g) {
    int top = g->top_score;
    if (g->score[0] > top) top = g->score[0];
    if (g->score[1] > top) top = g->score[1];
    int sel = g->title_sel;
    uint32_t rng = g->rng;
    bool hard = g->hard_mode; /* PrimaryHardMode / WorldSelectEnableFlag persists across games */
    memset(g, 0, sizeof(*g));
    g->mode = GM_TITLE;
    g->title_sel = sel;
    g->rng = rng ? rng : 1;
    g->top_score = top;
    g->hard_mode = hard;
    g->num_players = 1;
    g->world = 1; g->level = 1;
    g->lives[0] = g->lives[1] = 3;
}

/* Change the player's size keeping the feet on the same line: growing pushes the player up
 * out of the floor instead of burying him waist-deep in it, shrinking puts him back down.
 * Must be called while p->power / p->crouch still describe the OLD size. */
static void change_player_size(Player *p, int big) {
    float bottom = p->y + (float)((p->power > 0 && !p->crouch) ? PLAYER_H_BIG : PLAYER_H_SMALL);
    p->y = bottom - (float)(big ? PLAYER_H_BIG : PLAYER_H_SMALL);
}

static int player_h(const Game *g) {
    return (g->p.power > 0 && !g->p.crouch) ? PLAYER_H_BIG : PLAYER_H_SMALL;
}

/* ------------------------------------------------------------------ underwater helpers
 * Water areas (AreaType 0: World 2-2 and 7-2) use the original fixed-point swimming physics:
 * Player_Y_Position is the top of the original 32-px player box (screen coordinates, status bar
 * included), which the port stores as p.y = Y + 32 - player_h.  The enemies, bubbles and
 * whirlpools below are described next to their fields in game.h. */

static bool in_water(const Game *g) {
    return g->lvl && g->lvl->area_type == 0;
}

/* Player_Y_Position: top of the 32-px box in original screen coordinates (0..255). */
static int player_y_pos(const Game *g) {
    return (int)floorf(g->p.y) + player_h(g) - 32;
}

/* Player_Y_HighPos derived from the true screen Y: 1 on screen, 0 above the status bar
 * (Y < 0) and 2+ below the bottom of the screen (Y >= 256). */
static int player_y_high(const Game *g) {
    int y = player_y_pos(g);
    return (int)floorf((float)y / 256.0f) + 1;
}

/* Entrance_GameTimerSetup + the first PlayerBGCollision of a water area (2-2 / 7-2 start with
 * the player dropping in from the top of the screen at X = $28, Y = 0): the swimming state,
 * VerticalForceDown = $28 (the initial fall uses that force until the first stroke sets the
 * swim tables), all fractional accumulators cleared, PlayerFacingDir = 1 right, Player_MovingDir
 * still 0 (the first movement frame therefore doubles the friction: facing != moving dir). */
static void water_player_setup(Game *g) {
    Player *p = &g->p;
    p->pstate = 1;
    p->v_force = 0x28; p->v_force_down = 0x28;
    p->ys_speed = 0; p->ys_force = 0; p->ys_dummy = 0;
    p->xs_speed = 0; p->xs_force = 0; p->xs_mforce = 0; p->xs_abs = 0;
    p->moving_dir = 0; p->facing = 1;
    p->collision_bits = 0xff;
    p->swim_timer = 0; p->swim_origin = player_y_pos(g);
    p->whirlpool_flag = 0;
    p->anim = 0; p->anim_timer = 0; p->anim_set = 7;
    p->on_ground = 0; p->crouch = 0;
    p->vx = 0.0f; p->vy = 0.0f;
    g->air_bubble_timer = 0;
    for (int i = 0; i < 3; i++) { g->bubbles[i].on = 0; g->bubbles[i].y = 0xf8; g->bubbles[i].dummy = 0; }
}

/* ImposeGravity (7704) for the player (no upward-force part: MovePlayerVertically passes
 * A = 0, so the code after ChkUpM never runs): 8-bit fraction dummy += Y_MoveForce, move
 * by Y_Speed + carry (returned), force += down_force, Y_Speed += carry, then clamp the
 * positive speed to max_speed when the fraction is >= $80.  Shared by the underwater swim
 * physics and the original land jump (both carry the exact fixed-point registers in Player).
 * down_force is VerticalForce (weak while A is held on a jump, or the dumped gravity). */
static int player_impose_gravity_step(Player *p, int down_force, int max_speed) {
    int s = p->ys_dummy + p->ys_force;
    p->ys_dummy = s & 0xff;
    int carry = (s >> 8) & 1;
    int dy = p->ys_speed + carry; /* position += Y_Speed + carry (speed before this step's force) */
    int fsum = p->ys_force + down_force;
    p->ys_force = fsum & 0xff;
    int ys2 = (p->ys_speed + ((fsum >> 8) & 1)) & 0xff;
    int diff = (ys2 - max_speed) & 0xff;
    if ((diff & 0x80) == 0 && p->ys_force >= 0x80) { ys2 = max_speed; p->ys_force = 0; }
    p->ys_speed = (ys2 >= 0x80) ? ys2 - 256 : ys2;
    p->vy = (float)p->ys_speed;
    return dy;
}

static void water_impose_gravity(Game *g, int down_force, int max_speed) {
    g->p.y += (float)player_impose_gravity_step(&g->p, down_force, max_speed);
}

/* InitJS (6084): land jump speed class from Player_XSpeedAbsolute.  The original stores the
 * horizontal speed as a signed 1/16-px/frame byte; port vx is the same real speed in
 * px/frame, so floor(|vx| * 16) recovers the integer X_Speed byte (port's 1.55 walking /
 * 2.55 running maxima map to $18 / $28 just like the original). */
static int jump_class_from_vx(float vx) {
    int xs = (int)floorf(fabsf(vx) * 16.0f + 0.0001f);
    if (xs < 0x09) return 0;
    if (xs < 0x10) return 1;
    if (xs < 0x19) return 2;
    if (xs < 0x1c) return 3;
    return 4;
}

/* InitJS (6084-6123) for a land jump: JumpSwimTimer=$20, YMF_Dummy/Y_MoveForce cleared,
 * JumpOrigin = current Y, Player_State=1, then the per-speed force/speed tables. */
static void land_jump_begin(Game *g, int yi) {
    Player *p = &g->p;
    p->swim_timer = 0x20; /* JumpSwimTimer ($0782) */
    p->ys_speed = YSP_DATA[yi];
    p->ys_force = IMF_DATA[yi];
    p->ys_dummy = 0;
    p->v_force = JMF_DATA[yi];
    p->v_force_down = FMF_DATA[yi];
    p->swim_origin = player_y_pos(g);
    p->land_jump = 1;
    p->jump_hold = 1; /* active marker for the original land jump; cleared on landing */
    p->vy = (float)p->ys_speed;
}

/* Land jump continuation (JumpSwimSub 5922 + MovePlayerVertically / ImposeGravity):
 * while rising with A held on this and the previous frame (SaveAB keeps
 * PreviousA_B_Buttons), or before the jump has risen 1 px (JumpOrigin - Y < 1), the weak
 * JumpMForceData gravity stays; otherwise (falling Y_Speed >= 0 or A released) the force is
 * dumped to FallMForceData for the rest of the jump.  Returns the integer pixel delta to
 * move this frame; ys_speed/ys_force/ys_dummy advance exactly like the 6502 code. */
static float land_jump_step(Game *g, bool a_now, bool a_prev) {
    Player *p = &g->p;
    bool dump = false;
    if (p->ys_speed >= 0) {
        dump = true;
    } else if (!(a_now && a_prev)) {
        int diff = (p->swim_origin - player_y_pos(g)) & 0xff; /* (JumpOrigin - Player_Y) byte */
        if (diff >= 1) dump = true; /* cmp DiffToHaltJump ($01): keep only when diff < 1 */
    }
    if (dump) p->v_force = p->v_force_down;
    return (float)player_impose_gravity_step(p, p->v_force, 4);
}

/* CheckForSolidMTiles (12358): SolidMTileUpperExt {$10, $61, $88, $c4} indexed by the metatile's
 * attribute palette (2 MSB).  Used for the water head check. */
static bool water_solid_mtile(uint8_t m) {
    switch (m >> 6) {
    case 0: return m >= 0x10;
    case 1: return m >= 0x61;
    case 2: return m >= 0x88;
    default: return m >= 0xc4;
    }
}

/* Block-buffer metatile for the water collision probes: the block buffer holds only solid /
 * object metatiles; the water background scenery (0x86 surface, 0x87 water) is empty there. */
static uint8_t water_mtile_at(const Game *g, int x, int screen_y) {
    int c = (int)floorf((float)x / TS);
    int r = (int)floorf((float)(screen_y - HUD_H) / TS);
    int i = cell_index(g, c, r);
    if (i < 0) return 0;
    uint8_t m = g->grid[i];
    if (m == 0x86 || m == 0x87) return 0;
    return m;
}

static void add_score(Game *g, int points) {
    int p = g->cur_player & 1;
    g->score[p] += points;
    if (g->score[p] > g->top_score) g->top_score = g->score[p];
    if (g->score[p] >= 100000) g->score[p] = 999999;
}

static void add_popup(Game *g, float x, float y, int value, int kind) {
    for (int i = 0; i < MAX_POPUPS; i++) {
        if (!g->popups[i].active) {
            Popup *q = &g->popups[i];
            q->active = true; q->x = x; q->y = y; q->value = value; q->kind = kind;
            /* kind 5 = SetupFloateyNumber: timer $30 (48 frames), rises 1 px/frame */
            q->timer = kind == 0 ? 45 : (kind == 4 ? 90 : (kind == 5 ? 48 : 80));
            q->vx = kind == 1 ? ((rnd(g) & 1) ? 1.2f : -1.2f) : 0.0f;
            q->vy = kind == 1 ? -3.2f : (kind == 4 ? -5.0f : (kind == 5 ? -1.0f : -0.7f)); /* kind 4: jumping coin, $fb */
            return;
        }
    }
}

/* Floatey number point values (ScoreUpdateData / FloateyNumTileData, smbdis.asm 1262-1281):
 * control indices 1..10 are 100, 200, 400, 500, 800, 1000, 2000, 4000, 5000, 8000; index
 * 11 ($0b) is the 1-UP floatey (no points). */
static const int FLOATEY_POINTS[FLOATEY_CONTROL_1UP + 1] = {
    0, 100, 200, 400, 500, 800, 1000, 2000, 4000, 5000, 8000, 0
};

int game_floatey_points(int control) {
    if (control < 1) return 0;
    if (control > FLOATEY_CONTROL_1UP) control = FLOATEY_CONTROL_1UP;
    return FLOATEY_POINTS[control];
}

/* FloateyNumbersRoutine (1283-1312): a control above $0b is clamped to $0b (1-UP), so the
 * 11th and every later stomp of a chain give a 1-UP; 1-UP increments the current player's
 * lives and queues Sfx_ExtraLife instead of adding points. */
static void award_floatey(Game *g, int control) {
    if (control > FLOATEY_CONTROL_1UP) control = FLOATEY_CONTROL_1UP;
    if (control == FLOATEY_CONTROL_1UP) {
        int pl = g->cur_player & 1;
        g->lives[pl]++;
        sfxp(g, SND_1UP);
    } else if (control > 0) {
        add_score(g, FLOATEY_POINTS[control]);
    }
}

/* SetupFloateyNumber (11533): queue a floatey number for `control` at world x/y.  The timer
 * starts at $30 (48 frames); the routine decrements it once per frame and pays out when the
 * value before the decrement is $2b (43 -> 42, i.e. five frames after the stomp). */
static void add_floatey(Game *g, float x, float y, int control) {
    if (control < 1) return;
    if (control > FLOATEY_CONTROL_1UP) control = FLOATEY_CONTROL_1UP;
    add_popup(g, x, y, control, 5);
}

/* HandleStompedShellE (11499-11513): a stomped Goomba, Koopa or Buzzy Beetle increments
 * StompChainCounter, sets up the floatey number for control = StompChainCounter + StompTimer
 * (clamped at $0b by the floatey routine: 1st..10th = 100..8000, 11th and later = 1-UP) and
 * increments StompTimer so that an enemy touched in the same frame counts as a stomp too. */
static void stomp_chain_register(Game *g, Enemy *e) {
    g->stomp_chain++;
    int control = g->stomp_chain + g->stomp_timer;
    add_floatey(g, e->x, e->y, control);
    g->stomp_timer++;
}

static void add_bump(Game *g, int col, int row) {
    for (int i = 0; i < MAX_BUMPS; i++) {
        if (g->bumps[i].timer <= 0) {
            g->bumps[i].col = (uint8_t)col; g->bumps[i].row = (uint8_t)row; g->bumps[i].timer = 10;
            break;
        }
    }
}

/* ------------------------------------------------------------------ level entities */

static void clear_dynamic(Game *g) {
    memset(g->enemies, 0, sizeof(g->enemies));
    memset(g->hammers, 0, sizeof(g->hammers));
    memset(g->cannons, 0, sizeof(g->cannons));
    memset(g->cannon_defs, 0, sizeof(g->cannon_defs));
    g->cannon_offset = 0; g->ncannons = 0; g->next_cannon = 0;
    memset(g->items, 0, sizeof(g->items));
    memset(g->fireballs, 0, sizeof(g->fireballs));
    memset(g->fireworks, 0, sizeof(g->fireworks));
    memset(g->popups, 0, sizeof(g->popups));
    memset(&g->brick_chunks, 0, sizeof(g->brick_chunks));
    memset(g->platforms, 0, sizeof(g->platforms));
    /* InitializeArea (2736): BalPlatformAlignment = $ff, and the nametable rope overlay of
     * balance platforms starts over from the level grid. */
    g->bal_align = -1;
    g->nropes = 0;
    memset(g->ropes, 0, sizeof(g->ropes));
    memset(g->springs, 0, sizeof(g->springs));
    g->nsprings = 0;
    g->js_anim = 0; g->js_timer = 0; g->js_force_hi = 0; g->js_spring = 0;
    g->js_draw_anim = 0; g->js_draw_y = 0;
    memset(g->bumps, 0, sizeof(g->bumps));
    memset(g->spawn_done, 0, sizeof(g->spawn_done));
    memset(g->bump, 0, sizeof(g->bump));
    /* InitializeArea clears the timers (StompTimer $0791, BrickCoinTimer $079d) and a new
     * area starts without a running stomp chain (LandPlyr also resets StompChainCounter on
     * every landing).  BrickCoinTimerFlag ($06bc) is not cleared here: the original clears
     * it when a BrickWithCoins object is decoded (see begin_play_area). */
    g->stomp_chain = 0; g->stomp_timer = 0;
    g->brick_coin_timer = 0;
    g->frenzy_timer = 0; g->bowser_flame_ctrl = 0;
    g->spawn_next = 0;
    g->n_enter_pipes = 0;
    g->bridge_collapsed = false;
    g->bridge_timer = 0;
    g->axe_taken = 0;
    g->has_exit_pipe = false;
    g->exit_pipe_col = 0; g->exit_pipe_row = 0; g->exit_pipe_area = 0; g->exit_pipe_page = 0;
    g->level_finished = false;
    g->clear_timer = 0;
    g->fireworks_left = 0; g->fireworks_timer = 0; g->star_flag_state = 0;
    g->star_flag_y_cur = 0;
    g->ending_phase = 0;
    g->ending_timer = 0;
    g->star_music_timer = 0;
    /* Water areas: whirlpools, area frenzy objects, cheep Y filter and air bubbles; Lakitu /
     * Spiny frenzy state (2-3/7-3/8-4 fly cheeps use the same buffer/timer fields). */
    g->nwhirl = 0; g->nfrenzy = 0; g->frenzy_buf = 0; g->bitm_filter = 0;
    g->lakitu_reappear = 0; g->scroll_amount = 0;
    g->loop44 = 0;
    g->loop74_stage = 0; g->loop74_tries = 0; g->loop74_ok = 0;
    g->loop_ready = 0; g->loop_shift = 0; g->loop_r_col = 0;
    g->air_bubble_timer = 0; g->water_pipe_stop_x = 0.0f; g->water_pipe_col = 0;
    for (int i = 0; i < 3; i++) { g->bubbles[i].on = 0; g->bubbles[i].y = 0xf8; g->bubbles[i].dummy = 0; g->bubbles[i].x = 0.0f; }
}

/* ------------------------------------------------------------------ vines & cloud areas
 *
 * Original routines: Setup_Vine (6677), VineObjectHandler (6705), Vine_AutoClimb (5666),
 * HandleClimbing / VineCollision / PutPlayerOnVine (12153-12234), ClimbingSub (5966),
 * PlayerEntrance / EntrMode2 / VineEntr / PlayerRdy (5494), CloudExit (5657),
 * Entrance_GameTimerSetup (2833), CloudMusic (GetAreaMusic 2793).
 *
 * The vine is a single growing enemy object in slot 5 whose Y is the top of the vine
 * (Enemy_Y_Position+5).  Setup_Vine puts it at the bumped block's top (or Y = $f0 = 240 in
 * the cloud entrance) and increments VineFlagOffset from 0 to 1.  CheckFrenzyBuffer (8003)
 * then sees VineFlagOffset == 1 on the enemy loader's EOD path and calls Setup_Vine again
 * (FCEUX 2-1: VineFlagOffset is already 2 on the bump frame, VineObjOffset = 5, 1).  The
 * second piece is drawn 48 px below the shared top (VineYPosAdder 1 = $30) and the growth
 * limit becomes VineHeightData[1] = $60 = 96 px:
 *   main area: block top Y = 80 (row 3) -> 96 px up to Y = -16 (byte $f0); the 48-px offset
 *              piece fills the lower half, so the finished vine spans the whole playfield
 *              from the very top of the screen (y = 0) down to the block top;
 *   cloud:     base Y = 240 in hole column 4 -> 96 px up to Y = 144.
 * It grows on the two frames of every four where FrameCounter bit 1 is set (2 px per 4 frames).
 * From VineHeight = $20 on, VineObjectHandler writes the climbing metatile $26 into the block
 * buffer at column (vine X + 4) / 16 and row ((vine top + 16) & $f0 - 32) / 16 as long as
 * that cell is empty: rows 2, 1 and 0 above the main-area block (row 0 from height 49 on),
 * rows 10, 9 and 8 (plus row 12 below the hole) in the cloud (row 11, the hole in the cloud
 * floor, is filled with a dummy byte and never becomes $26).
 * While gripping a CT_CLIMB cell the player has state 3 (climbing) and can move with Up/Down
 * (1 px/frame up with move force $20, 1 px/frame down with move force $ff; the fractional
 * carry is kept in climb_dummy) or shimmy around the vine with Left/Right.  Touching a $26
 * cell with Y < $20 switches to Vine_AutoClimb: forced Up with collision detection disabled;
 * 28 px above the top of the screen (Y < -28) the area changes to the cloud bonus area. */

#define VINE_MAIN_HEIGHT  0x30
#define VINE_CLOUD_HEIGHT 0x60
#define CLIMB_SIDE_TICKS  24

static void reset_vines(Game *g) {
    g->vine_flag = 0; g->vine_height = 0;
    g->vine_top = 0.0f; g->vine_start_y = 0.0f;
    g->vine_block_col = 0; g->vine_dest_area = 0; g->vine_blocked_cell = -1;
    g->cloud_area = 0;
    g->alt_entrance = 0;
}

static bool add_spawn(Game *g, int x, int y, int type) {
    if (g->nspawns >= MAX_SPAWNS) return false;
    EnemyDef *e = &g->spawns[g->nspawns++];
    e->xlo = (uint8_t)(x & 0xFF); e->xhi = (uint8_t)((x >> 8) & 0xFF);
    e->y = (uint8_t)(y & 0xFF); e->type = (uint8_t)type; e->hard = 0;
    return true;
}

/* Load an area: grid, entities, enemy spawn list and timer.  The caller sets g->world /
 * g->level / g->level_index; this works for both regular LEVELS[] entries and the special
 * PIPE_INTRO_LEVEL scene (which lives in the same generated grid pool). */
static void begin_play_area(Game *g, const LevelDef *area) {
    g->lvl = area;
    g->width = g->lvl->width;
    g->end_col = g->lvl->end_col;
    g->level_w = (float)(g->width * TS);
    g->cloud_override = area->cloud ? 1 : 0;
    g->bg_ctrl = area->bgctrl;
    g->warp_room = 0; g->warp_zone = 0; g->warp_pipe_idx = 0; g->bonus_room = 0; g->bonus_water = 0;
    g->pipe_area = 0; g->pipe_page = 0;
    /* Scroll lock: in the cloud areas the camera stops when the scroll lock object at column
     * 84 (day) / 100 (night) reaches the renderer, 22 columns ahead of the screen's left edge
     * (measured in the original: ScreenLeft = 992 / 1248).  Other areas scroll to the end. */
    if (g->cloud_override) {
        g->cam_max_x = (float)((int)g->end_col - 22) * (float)TS;
        if (g->cam_max_x < 0.0f) g->cam_max_x = 0.0f;
    } else {
        g->cam_max_x = g->level_w - (float)SCREEN_W;
        if (g->cam_max_x < 0.0f) g->cam_max_x = 0.0f;
    }
    reset_vines(g);
    clear_dynamic(g);
    g->victory_phase = 0; g->victory_timer = 0; g->collapse_step = 0;
    g->victory_scroll_frac = 0; g->victory_dest_x = 0.0f; g->victory_end_timer = 0;
    g->has_toad = false; g->toad_x = 0.0f; g->toad_y = 0.0f;
    g->nspawns = 0;
    memset(g->grid, 0, sizeof(g->grid));
    memset(g->cell, 0, sizeof(g->cell));
    memset(g->content, 0, sizeof(g->content));
    memcpy(g->grid, LEVEL_GRID + g->lvl->grid_off, (size_t)g->width * MAX_ROWS);
    bool has_coin_brick = false;
    uint32_t coin_brick_pages = 0;
    for (int c = 0; c < g->width; c++) {
        for (int r = 0; r < MAX_ROWS; r++) {
            int i = c * MAX_ROWS + r;
            g->cell[i] = classify_metatile(g->grid[i]);
            if (g->cell[i] == CT_COIN_BRICK) {
                has_coin_brick = true;
                coin_brick_pages |= 1u << (c / 16);
            }
            if (g->cell[i] == CT_HIDDEN)
                g->content[i] = ((g->grid[i] & 0x3F) == 32) ? ITEM_1UP : ITEM_COIN;
        }
    }
    g->coin_brick_pages = coin_brick_pages;
    g->coin_brick_page_cur = -1;
    g->has_flag = false; g->has_castle = false; g->has_bridge = false; g->has_axe = false;
    g->has_star_flag = false; g->flag_phase = 0; g->flag_timer = 0; g->flag_bonus = 0;
    g->flag_y = 48.0f;
    g->flag_score_idx = 0; g->flag_score_paid = 0; g->flag_fnum_y = 176.0f;
    int piranha_count = 0;

    for (int k = 0; k < g->lvl->ent_count; k++) {
        const EntDef *e = &LEVEL_ENTS[g->lvl->ent_start + k];
        int c = e->col, r = e->row;
        int ci = cell_index(g, c, r);
        switch (e->type) {
        case ENT_ITEM_BLOCK:
            if (ci >= 0) {
                g->cell[ci] = (e->item == 0 || e->item == 1 || e->item == 2) ? CT_QUESTION
                            : (e->item == 7 ? CT_COIN_BRICK : CT_BRICK_ITEM);
                if (e->item == 3) { g->cell[ci] = CT_HIDDEN; g->content[ci] = ITEM_1UP; g->grid[ci] = 0; }
                else if (e->item == 0) g->content[ci] = ITEM_MUSHROOM;
                else if (e->item == 1) g->content[ci] = ITEM_COIN;
                else if (e->item == 2) { g->cell[ci] = CT_HIDDEN; g->content[ci] = ITEM_COIN; g->grid[ci] = 0; }
                else if (e->item == 4) g->content[ci] = ITEM_MUSHROOM;
                else if (e->item == 5) {
                    /* vine block: the destination cloud area (43 day / 52 night) comes from the
                     * block's area link record; Setup_Vine uses the block's column and top row. */
                    g->content[ci] = ITEM_VINE;
                    g->vine_dest_area = e->dest_area;
                    g->vine_block_col = c;
                }
                else if (e->item == 6) g->content[ci] = ITEM_STAR;
                else if (e->item == 7) { g->content[ci] = ITEM_COIN; has_coin_brick = true; }
                else if (e->item == 8) g->content[ci] = ITEM_1UP;
                else g->content[ci] = ITEM_COIN;
            }
            break;
        case ENT_HIDDEN_1UP:
            if (ci >= 0) { g->cell[ci] = CT_HIDDEN; g->content[ci] = ITEM_1UP; g->grid[ci] = 0; }
            break;
        case ENT_PIPE:
            /* Only the rows that actually belong to the pipe: the pipe metatiles $10..$15
             * (top lip and body) plus the bottom lip $61 of pipes hanging in mid-air (5-1
             * col 156, 6-2 cols 32/62/111/167).  The loop stops at the first row below the
             * pipe that is no longer pipe art, so the air under a hanging pipe stays open:
             * filling every row down to the bottom of the area (as before) put an invisible
             * wall from the pipe bottom to the ground. */
            for (int rr = (r < 0 ? 0 : r); rr < MAX_ROWS; rr++) {
                bool pipe_row = false;
                for (int cc = c; cc <= c + 1; cc++) {
                    int gi = cell_index(g, cc, rr);
                    if (gi < 0) continue;
                    uint8_t m = g->grid[gi];
                    int idx = m & 0x3F;
                    bool art = ((m & 0xC0) == 0 && idx >= 0x10 && idx <= 0x15) || m == 0x61;
                    if (art) pipe_row = true;
                }
                if (!pipe_row) break;
                for (int cc = c; cc <= c + 1; cc++) {
                    int pi = cell_index(g, cc, rr);
                    if (pi >= 0) g->cell[pi] = CT_PIPE;
                }
            }
            /* Enterable bonus pipes: a vertical pipe whose usage-control bit is set and whose
             * destination is the shared underground coin-room area 66 ($42/$c2 = the original
             * area pointers of the bonus rooms): World 1-1's fourth pipe (col 57, row 7, top
             * y = 144) leads to room 0 (entrance page 0) and 1-2's first pipe (col 103, row 8,
             * top y = 160, the pipe with the piranha plant) leads to room 1 (entrance page 2,
             * the 1-2 enemy-data row $0e link `de c2 02` at column 45).  1-2's three warp pipes
             * are marked enterable in the decoded data too, but their link is the warp-zone
             * record (area 37), not area 66: they are handled by the warp zone code instead. */
            if (e->enterable && (e->dest_area == 66 || e->dest_area == 0) && g->n_enter_pipes < 8) {
                EnterPipe *ep = &g->enter_pipes[g->n_enter_pipes++];
                ep->col = (uint16_t)c; ep->row = (uint8_t)r; ep->height = (uint8_t)e->height;
                ep->area = 0; ep->page = 0;
                if (e->dest_area == 0) {
                    ep->room = 0; ep->water = 1; /* 5-2 col 55 / 6-2 col 56 -> underwater bonus */
                } else {
                    ep->room = (uint8_t)(e->dest_page / 2); /* area $42 rooms 0..4 at pages 0/2/4/6/8 */
                    ep->water = 0;
                }
            } else if (e->enterable && (e->dest_area == 101 || e->dest_area == 2) && g->n_enter_pipes < 8) {
                /* 8-4 pipe route (the castle's enterable pipes, rows 6-9 except the hanging
                 * pipe at row 4): destination area 101 = the same 336-column area at entrance
                 * pages 1 (traps: pipes 51/132/212/266), 7 (pipe 81) and 12 (pipe 152); or
                 * area 2 page 0 (pipe 228 -> the underwater tunnel). */
                EnterPipe *ep = &g->enter_pipes[g->n_enter_pipes++];
                ep->col = (uint16_t)c; ep->row = (uint8_t)r; ep->height = (uint8_t)e->height;
                ep->room = 0; ep->water = 0;
                ep->area = (uint8_t)e->dest_area; ep->page = (uint8_t)e->dest_page;
            }
            break;
        case ENT_EXIT_PIPE:
            /* Sideways exit pipe (1-2 col 166, 4-2 col 187): the pipe art in rows 6-7 stays
             * solid CT_PIPE like in the original block buffer, so Mario can stand and jump on
             * top of the pipe.  Walking right into the mouth while on the ground hits the
             * bottom-left pipe metatile $1f and PipeDwnS starts EnterSidePipe (see
             * player_side_collision_land). */
            g->has_exit_pipe = true;
            g->exit_pipe_col = c;
            g->exit_pipe_row = 6;
            g->exit_pipe_area = e->dest_area;
            g->exit_pipe_page = e->dest_page;
            break;
        case ENT_CANNON:
            /* BulletBillCannon (4095): area object at column c, top row r (the grid already
             * holds its metatiles $64/$65/$66 = solid cannon art).  Cannon_Y_Position =
             * r*16 + 32 = e->row * 16 + HUD_H (the JSON "y"), world X = c*16.  Stored here in
             * stream order and later decoded into the 6-slot Cannon ring as the renderer
             * reaches the column (update_cannons). */
            if (g->ncannons < MAX_CANNONS) {
                CannonDef *cd = &g->cannon_defs[g->ncannons++];
                cd->col = (uint8_t)c; cd->row = (uint8_t)r;
                cd->x = c * TS; cd->y = r * TS + HUD_H;
            }
            break;
        case ENT_PIRANHA:
            if (piranha_count < 8) {
                /* gen_assets packs the piranha plant as: height/enterable = X low/high byte,
                 * dest_area = screen Y of the pipe top. */
                int px = (int)e->height | ((int)e->enterable << 8);
                int py = (int)e->dest_area;
                if (py > 0 && add_spawn(g, px, py, EN_PIRANHA)) piranha_count++;
            }
            break;
        case ENT_FLAGPOLE:
            g->has_flag = true;
            g->flag_col = c;
            g->flag_x = (float)(c * TS);
            g->flag_y = (float)(e->dest_area ? e->dest_area : 48);
            g->flag_base_row = 10;
            g->flag_phase = 0;
            break;
        case ENT_CASTLE:
            g->has_castle = true; g->castle_col = c; g->castle_row = r;
            break;
        case ENT_STAR_FLAG:
            /* gen_assets packs the star flag as: height/enterable = X low/high byte,
             * dest_area = Y (144 in 1-1: low on the castle, behind its bricks). */
            g->has_star_flag = true;
            g->star_flag_x = (float)(e->height | (e->enterable << 8));
            g->star_flag_y = (float)(e->dest_area ? e->dest_area : 144);
            g->star_flag_y_cur = (int)g->star_flag_y;
            break;
        case ENT_BRIDGE:
            g->has_bridge = true; g->bridge_col = c; g->bridge_row = r; g->bridge_len = e->height;
            for (int cc = c; cc < c + e->height; cc++) {
                int bi = cell_index(g, cc, r);
                if (bi >= 0) {
                    g->cell[bi] = CT_BRIDGE;
                    if (g->grid[bi] == 0) g->grid[bi] = 0x89; /* Bowser bridge metatile */
                }
            }
            break;
        case ENT_AXE:
            g->has_axe = true; g->axe_col = c; g->axe_row = r;
            if (ci >= 0) { g->cell[ci] = CT_AXE; if (g->grid[ci] == 0) g->grid[ci] = 0xC5; }
            break;
        case ENT_JUMP_SPRING:
            /* Jumpspring area object (4147): an enemy-stream object at X = col * 16 and
             * FixedYPos = row * 16 + 32 (176); it draws the $67/$68 metatiles into the area
             * (already present in LEVEL_GRID) and is animated when the player lands on it. */
            if (g->nsprings < MAX_SPRINGS) {
                Spring *sp = &g->springs[g->nsprings++];
                sp->active = true;
                sp->col = c;
                sp->x = (float)(c * TS);
                sp->fixed_y = (int)e->dest_area ? (int)e->dest_area : (HUD_H + r * TS);
            }
            break;
        case ENT_SCROLL_LOCK:
            /* ScrollLockObject (3581): the camera stops scrolling when the object's column
             * reaches the renderer, 22 columns ahead of the left screen edge: cam_max =
             * (col - 22) * 16 (1-4 col 149 -> 2032, the Bowser bridge screen; cloud areas stop
             * at 992/1248 which matches their end column).  World 1-2's scroll locks belong
             * to the warp-zone room, which arm_warp_zone locks itself when the camera gets
             * there (cam_x = 2816), so 1-2 keeps its normal scroll limit. */
            if (g->lvl != &LEVELS[1] && e->col > 22) {
                float m = (float)((int)e->col - 22) * (float)TS;
                if (m < g->cam_max_x) g->cam_max_x = m;
            }
            break;
        case ENT_FRENZY:
            /* AreaFrenzy (3607): an area object with zero length executed when the renderer
             * reaches its column (22 columns ahead of the camera).  The objects only queue the
             * frenzy identifier (EnemyFrenzyQueue -> EnemyFrenzyBuffer) once: 8 = flying cheep
             * cheeps ($14), 9 = bullet bills / swimming cheep cheeps ($17), 10 = stop ($18). */
            if (g->nfrenzy < 8) {
                int kind = (int)e->item;
                int buf = (kind == 8) ? 20 : (kind == 9) ? 23 : 0;
                g->frenzy_trig[g->nfrenzy].trigger_x = (c > 22) ? (float)((c - 22) * TS) : 0.0f;
                g->frenzy_trig[g->nfrenzy].kind = buf;
                g->frenzy_trig[g->nfrenzy].done = 0;
                g->nfrenzy++;
            }
            break;
        case ENT_WHIRLPOOL:
            /* Hole_Empty in a water area (4215-4235): Whirlpool_LeftExtent = col*16 - 16 and
             * Whirlpool_Length = (hole length + 2) * 16 (the hole object is two blocks bigger
             * than the gap in the sea floor).  Only water areas store whirlpools. */
            if (in_water(g) && g->nwhirl < 5) {
                g->whirlpools[g->nwhirl].left = (float)(c * TS - 16);
                g->whirlpools[g->nwhirl].len = (int)e->height;
                g->nwhirl++;
            }
            break;
        default:
            break;
        }
    }

    /* Keep the pristine logical area of 4-4 / 7-4 for the seamless loop tape: the baseline is
     * taken after all area objects (pipes, bridge, axe, item blocks) have been applied, so a
     * re-rendered tail is built exactly like the original parser rebuilding a data page. */
    g->loop_ready = is_loop_level_def(area) && area->width <= LOOP_BASE_W;
    g->loop_shift = 0;
    g->loop_r_col = 0;
    if (g->loop_ready) {
        size_t n = (size_t)area->width * MAX_ROWS;
        memcpy(g->loop_base_grid, g->grid, n);
        memcpy(g->loop_base_cell, g->cell, n);
        memcpy(g->loop_base_content, g->content, n);
    }

    /* InitializeArea (2694-2703): SecondaryHardMode is set when PrimaryHardMode is on (world
     * select / hard mode) or for world 5 level 3+ and worlds 6-8.  Enemy stream objects whose
     * data byte has bit 6 set (hard == 1, e.g. the 3 Podoboos and 4 firebars of 1-4/6-4) are
     * only spawned when it is set. */
    bool secondary_hard = secondary_hard_mode(g);
    for (int k = 0; k < g->lvl->en_count; k++) {
        const EnemyDef *e = &LEVEL_ENEMIES[g->lvl->en_start + k];
        if (e->hard && !secondary_hard) continue;
        int x = (int)e->xlo | ((int)e->xhi << 8);
        int y = e->y;
        if (e->type == EN_TOAD) {
            /* InitRetainerObj (8156): the retainer object $35 of the x-4 ending is a static
             * 16x24 sprite at the data X and the fixed Y $b8 (184): Toad in worlds 1-7 and
             * Princess Peach in world 8 (render.c picks row $a2 / $9c by world). */
            g->has_toad = true; g->toad_x = (float)x; g->toad_y = 184.0f;
            continue;
        }
        /* EN_PLATFORM ($28 horizontal, 1-3/1-4) and EN_PLATFORM_V ($25 vertical, 1-3) are
         * enemy stream objects like in the original: they spawn when the right screen edge +
         * 48 px reaches their X (see update_enemies / spawn_platform_from_def), so their
         * counters and phases start at the right moment. */
        if (e->type == EN_PLATFORM_R) {
            /* $2a RightPlatform of the cloud areas: the enemy list Y byte is already the screen Y
             * (160 = row 8, three tiles above the cloud floor); it stays still until the player
             * lands on it and then moves right at 1 px/frame (RightPlatform, 10962). */
            Platform *pl = NULL;
            for (int i = 0; i < 8; i++) if (!g->platforms[i].active) { pl = &g->platforms[i]; break; }
            if (pl) {
                pl->active = true; pl->kind = e->type;
                pl->x = (float)x; pl->y = (float)y;
                pl->base_x = pl->x; pl->base_y = pl->y;
                pl->w = ((g->lvl && g->lvl->area_type == 3) || secondary_hard_mode(g)) ? 32 : 48;
                pl->h = 8; pl->phase = 0; pl->mode = 2; pl->moving = 0;
                pl->y_high = 1; pl->pair = -1; pl->rope = -1;
                pl->prev_x = pl->x; pl->prev_y = pl->y;
            }
            continue;
        }
        add_spawn(g, x, y, e->type);
    }

    g->timer_ticks = 0;
    g->time_left = g->lvl->timer;
    g->stat_frames = 0; g->stat_max_x = 0;
    /* BrickWithCoins ($07): decoding such an object (re)initializes BrickCoinTimerFlag
     * ($06bc) so the first bump starts a fresh BrickCoinTimer window. */
    if (has_coin_brick) g->brick_coin_flag = 0;
}

static void begin_play_level(Game *g, int world, int level) {
    if (world < 1) world = 1;
    if (world > 8) world = 8;
    if (level < 1) level = 1;
    if (level > 4) level = 4;
    g->world = world; g->level = level;
    g->level_index = (world - 1) * 4 + (level - 1);
    begin_play_area(g, &LEVELS[g->level_index]);
}

/* Game status that survives a level change (PlayerStatus in the original keeps Super/Fire
 * across levels; only losing a life or starting a new game resets it). */
typedef struct {
    int score[2], coins[2], lives[2];
    int cur_player, num_players, top_score;
    uint32_t rng;
    bool hard_mode;
    int power;
} SavedStatus;

static void save_status(const Game *g, SavedStatus *s, bool keep_power) {
    memcpy(s->score, g->score, sizeof(s->score));
    memcpy(s->coins, g->coins, sizeof(s->coins));
    memcpy(s->lives, g->lives, sizeof(s->lives));
    s->cur_player = g->cur_player; s->num_players = g->num_players;
    s->top_score = g->top_score; s->rng = g->rng; s->hard_mode = g->hard_mode;
    s->power = keep_power ? g->p.power : 0;
}

static void restore_player(Game *g, const SavedStatus *s, float start_x, float feet_y) {
    memcpy(g->score, s->score, sizeof(s->score));
    memcpy(g->coins, s->coins, sizeof(s->coins));
    memcpy(g->lives, s->lives, sizeof(s->lives));
    g->cur_player = s->cur_player; g->num_players = s->num_players; g->top_score = s->top_score;
    g->rng = s->rng ? s->rng : 1; g->hard_mode = s->hard_mode;
    Player *p = &g->p;
    p->power = s->power;
    p->x = start_x;
    /* the feet stay on the same line no matter whether the player is small or big */
    p->y = feet_y - (float)((p->power > 0) ? PLAYER_H_BIG : PLAYER_H_SMALL);
    p->vx = 0; p->vy = 0; p->facing = 1; p->on_ground = 1;
    p->state = 0; p->dead = 0; p->star_timer = 0; p->invuln = 0; p->fire_cd = 0;
    p->land_jump = 0; p->jump_hold = 0; p->climb = 0; p->ride = 0; p->prev_a = 0; p->prev_b = 0;
    p->ys_speed = 0; p->ys_force = 0; p->ys_dummy = 0;
    g->cam_x = 0.0f;
}

/* ------------------------------------------------------------------ vines & cloud areas (code) */

/* Top of the original 32-px player box (Player_Y_Position): the port stores the hit-box top in
 * p.y, so the small player (16 px) sits 16 px below the box top and the big one 2 px. */
static float player_box_top(const Game *g) {
    return g->p.y + (float)(player_h(g) - 32);
}

/* Setup_Vine (6677): a vine piece whose top starts at the bumped block's top edge
 * (Block_Y_Position) and grows upward; queues Sfx_GrowVine (square 2, $04 -> PlayGrowVine).
 * CheckFrenzyBuffer (8003) fires right away because VineFlagOffset == 1: its second
 * Setup_Vine call takes the free enemy slot and raises VineFlagOffset to 2, so the vine
 * has both 48-px pieces and grows the full $60 = 96 px (VineHeightData[1]) from the start. */
static void setup_vine(Game *g, int col, int row) {
    g->vine_block_col = col;
    g->vine_top = (float)(HUD_H + row * TS);
    g->vine_start_y = g->vine_top;
    g->vine_height = 0;
    g->vine_flag = 2; /* Setup_Vine + CheckFrenzyBuffer's second Setup_Vine */
    g->vine_blocked_cell = -1;
    sfx(g, SND_GROW_VINE); /* Sfx_GrowVine */
}

/* VineObjectHandler growth and WrCMTile: the vine grows 1 px on the two frames of every four
 * with FrameCounter bit 1 set (VineHeightData[0] = $30 for one piece, [1] = $60 for two);
 * once it is at least $20 px tall the climbing metatile $26 is written into the (empty)
 * block buffer cell just above the vine top. */
static void update_vines(Game *g) {
    if (g->vine_flag <= 0) return;
    int target = (g->vine_flag >= 2) ? VINE_CLOUD_HEIGHT : VINE_MAIN_HEIGHT;
    if (g->vine_height < target && (g->tick & 2) != 0) {
        g->vine_top -= 1.0f;
        g->vine_height++;
    }
    if (g->vine_height >= 0x20) {
        int vx = g->cloud_override ? 4 * TS : g->vine_block_col * TS;
        int yv = ((int)floorf(g->vine_top + 16.0f)) & 0xF0;
        int col = (vx + 4) / TS;
        int row = (yv - HUD_H) / TS;
        if (row >= 0 && row < MAX_ROWS) {
            int ci = cell_index(g, col, row);
            if (ci >= 0 && ci != g->vine_blocked_cell && g->grid[ci] == 0 && g->cell[ci] == CT_EMPTY)
                g->cell[ci] = CT_CLIMB;
        }
    }
}

/* HandleClimbing: the physical part of a vine is thinner than a tile - the player's own X
 * low nibble (original X = p.x - 2) must be in 6..9 for the side probes to catch it. */
static bool climb_x_ok(const Player *p) {
    int ox = (int)floorf(p->x - 2.0f);
    int m = ((ox % 16) + 16) % 16;
    return m >= 6 && m <= 9;
}

/* PlayerBGCollision side probes against CT_CLIMB cells (HandleClimbing / CheckForClimbMTiles):
 * left side at X+2 (= p.x) and right side at X+13 (= p.x + 11); big Mario probes Y+8 and Y+24
 * of the 32-px box (while Y is between $20 and $e4 / $08 and $d0), small Mario only Y+24. */
static int climb_side_cell(const Game *g, const Player *p) {
    int h = player_h(g);
    float box_top = p->y + (float)(h - 32);
    bool big = h > PLAYER_H_SMALL;
    float xs[2] = { p->x, p->x + 11.0f };
    for (int side = 0; side < 2; side++) {
        int c = (int)floorf(xs[side] / (float)TS);
        if (big && box_top >= 32.0f && box_top < 228.0f) {
            int ci = cell_index(g, c, (int)floorf((box_top + 8.0f - (float)HUD_H) / (float)TS));
            if (ci >= 0 && g->cell[ci] == CT_CLIMB) return ci;
        }
        if ((box_top >= 32.0f && box_top < 228.0f) || (box_top >= 8.0f && box_top < 208.0f)) {
            int ci = cell_index(g, c, (int)floorf((box_top + 24.0f - (float)HUD_H) / (float)TS));
            if (ci >= 0 && g->cell[ci] == CT_CLIMB) return ci;
        }
    }
    return -1;
}

/* PlayerBGCollision side probes against the flagpole (CheckSideMTiles -> CheckForClimbMTiles ->
 * HandleClimbing -> ChkForFlagpole -> FlagpoleCollision).  FlagpoleObject bakes the pole into
 * the grid: $24 (ball, row 0) and $25 (shaft, rows 1..9) are climbable (ClimbMTileUpperExt[0] =
 * $24, palette 0) while the base block $61 in row 10 is a palette 1 solid (SolidMTileUpperExt[1]
 * = $61).  SideCheckLoop probes each side at original X+2 / X+13 (= p.x / p.x+11):
 *   - standing big Mario: Y+8 (upper half), then BHalf Y+24;
 *   - small or crouching Mario: Y+24 for both probes (the upper probe and BHalf hit the same row).
 * A climbable upper hit is only re-checked by BHalf, so the lower probe must be climbable too;
 * HandleClimbing then requires the player's own X_Position low nibble (X = p.x - 2) to be 6..9
 * because the pole is thinner than a tile.  On the ground the lower probe (Y+24 = 200) lies in
 * row 10 = $61, so both sizes bump into the solid base block and must jump: once Y_Position
 * <= 167 (9 px above the ground) the lower probe reaches row 9 = $25 and the grab happens as
 * soon as X mod 16 is 6..9.  A climbable upper half above an empty lower cell is ignored (and
 * never stops the player), and the shaft $25 never blocks horizontal movement. */
static bool flagpole_side_hit(const Game *g) {
    const Player *p = &g->p;
    int Y = player_y_pos(g);
    bool big = (player_h(g) == PLAYER_H_BIG);
    for (int side = 0; side < 2; side++) {
        int xs = (int)floorf(p->x) + (side == 0 ? 0 : 11);
        if (Y >= 0x20) {
            if (Y >= 0xe4) return false;
            int ci = cell_index(g, xs / TS, (Y + (big ? 8 : 24) - HUD_H) / TS);
            uint8_t m = (ci >= 0) ? g->grid[ci] : 0;
            if (m != 0 && m != 0x1c && m != 0x6b) {
                static const uint8_t CLIMB_EXT[4] = { 0x24, 0x6d, 0x8a, 0xc6 };
                if (m < CLIMB_EXT[m >> 6]) return false; /* CheckSideMTiles: solid wall stops */
            }
        }
        if (Y < 0x08 || Y >= 0xd0) return false;
        int ci2 = cell_index(g, xs / TS, (Y + 24 - HUD_H) / TS);
        uint8_t m2 = (ci2 >= 0) ? g->grid[ci2] : 0;
        if (m2 == 0) continue; /* empty lower probe: try the other side */
        if ((m2 == 0x24 || m2 == 0x25) && climb_x_ok(p)) return true;
        return false; /* solid base / non-climbable stops; climbable with bad X nibble is ignored */
    }
    return false;
}

/* PutPlayerOnVine + VineCollision: grab the vine in column `col`.  The player hangs on the left
 * side of the vine facing right (X = col*16 - 7 -> hit box col*16 - 5) or on the right side
 * facing left (X = col*16 + 7 -> hit box col*16 + 9); near the left screen edge he is turned
 * to face left first.  In the status-bar area (Y < $20) the next frame runs Vine_AutoClimb. */
static void grab_vine(Game *g, int col) {
    Player *p = &g->p;
    p->climb = 1;
    p->climb_auto = 0;
    p->climb_side_timer = 0;
    p->climb_dummy = 0;
    p->vx = 0.0f; p->vy = 0.0f;
    p->on_ground = 0; p->ride = 0; p->crouch = 0;
    p->land_jump = 0; p->jump_hold = 0;
    p->anim = 0; p->anim_timer = 0;
    if (p->x - 2.0f - g->cam_x < 16.0f) p->facing = -1;
    if (p->facing > 0) p->x = (float)(col * TS - 5);
    else p->x = (float)(col * TS + 9);
    if (player_box_top(g) < 32.0f) p->climb_auto = 1; /* VineCollision -> subroutine 1 */
}

/* CloudExit: the player fell out of the bottom of the cloud sky (Player_Y_HighPos >= 4).
 * JoypadOverride and AltEntranceControl become 3: the main area of the current world is
 * reloaded at the page of the cloud area's link record for that world (EntrancePage), with
 * the player at X = $28 (40), Y = 0 (drops in from the top of the screen, Entrance_GameTimerSetup
 * mode 3: AltYPosOffset = 0 -> PlayerStarting_Y_Pos[0] = 0, no BG priority). */
static int cloud_return_page(const Game *g) {
    int n = (int)(sizeof(CLOUD_LINKS) / sizeof(CLOUD_LINKS[0]));
    for (int i = 0; i < n; i++)
        if (CLOUD_LINKS[i].cloud_area == g->cloud_area && CLOUD_LINKS[i].world == g->world)
            return CLOUD_LINKS[i].page;
    return 10;
}

static void cloud_exit(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    int page = cloud_return_page(g);
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &LEVELS[idx]); /* also clears the cloud flags and the vine state */
    g->world = w; g->level = l; g->level_index = idx;
    restore_player(g, &s, (float)(page * 256 + 42), 32.0f); /* X = $28 -> hit box 42, box top Y = 0 */
    g->p.on_ground = 0; g->p.vy = 0.0f; g->p.vx = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0; /* LoadAreaMusic cuts the time-up jingle */
    g->cam_x = (float)(page * 256);
    g->alt_entrance = 3;
    /* ProcessEnemyData only spawns enemy objects whose X is at or right of the screen's right
     * edge (ScreenRight_X_Pos) when an area is loaded at a page: records on the visible page
     * the player drops into are skipped for good, so the welcome-back screen is empty. */
    for (int i = 0; i < g->nspawns; i++) {
        int sx = (int)g->spawns[i].xlo | ((int)g->spawns[i].xhi << 8);
        if ((float)sx < g->cam_x + (float)SCREEN_W) g->spawn_done[i] = 1;
    }
}

/* Vine_AutoClimb -> SetEntr -> ChgAreaMode into the cloud bonus area.  Entrance_GameTimerSetup
 * (AltEntranceControl = 2, JoypadOverride = Up): X = $38 (56), Y = $f0 (240), BG priority bit
 * $20 (behind the cloud floor while rising out of the hole), Player_State = 3; InitBlock_XY_Pos
 * puts the block at X = (56 + 8) & $f0 = 64 = column 4, Block_Y = $f0, and Setup_Vine starts a
 * fresh 96-px vine there (VineFlagOffset 1 -> 2).  The sky's enemy list adds the $2a
 * RightPlatform at x = 256, y = 160.  Note: the cloud makes the vine grow from scratch
 * (VineHeight = 0), so the entrance waits 192 frames for the vine before climbing. */
/* 4-2 hidden vine -> surface / warp room (original area pointer 47, header PlayerEntranceCtrl 2,
 * areaStyle 1 mushroom palette): 19 coins on the mushroom islands and three warp pipes at
 * columns 50/54/58 (row 8) leading to worlds 8/7/6 (WarpZoneControl 6, WarpZoneNumbers row 6 =
 * 8,7,6).  Enter with AltEntranceControl = 2 (SetEntr): X = $38, Y = $f0 (below the screen),
 * the player rises to $90 and lands on the starting platform (port: hit box x=58, feet 208
 * after landing; we place him directly on the left floor platform at x=40, feet 208).  The
 * scroll lock object at column 70 stops the camera at 768. */
static void game_enter_vine47(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &VINE_LEVEL_47);
    g->world = w; g->level = l; g->level_index = idx;
    restore_player(g, &s, 40.0f, 208.0f);
    g->p.on_ground = 1; g->p.vx = 0.0f; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0;
    g->cam_x = 0.0f;
    g->cloud_override = 0;
    g->cloud_area = 47;
    g->alt_entrance = 0;
    g->warp_zone = 6;       /* the three pipes: left 8, middle 7, right 6 */
    g->warp_room = 0;
    g->warp_pipe_idx = 0;
}

static void game_enter_cloud(Game *g) {
    if (g->vine_dest_area == 47) { game_enter_vine47(g); return; }
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    int dest = (g->vine_dest_area == 52) ? 52 : 43;
    const LevelDef *cl = (dest == 52) ? &CLOUD_LEVEL_NIGHT : &CLOUD_LEVEL_DAY;
    int h = player_h(g);
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, cl);
    g->world = w; g->level = l; g->level_index = idx;
    restore_player(g, &s, 58.0f, 272.0f); /* X = $38 (hit box 58), Y = $f0: p.y = 272 - h */
    g->p.on_ground = 0; g->p.vy = 0.0f; g->p.vx = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0; /* LoadAreaMusic cuts the time-up jingle */
    g->cam_x = 0.0f;
    g->cloud_override = 1;
    g->cloud_area = dest;
    g->alt_entrance = 2;
    /* cloud Setup_Vine (X = 64, base Y = 240) is the second vine piece */
    g->vine_flag = 2;
    g->vine_height = 0;
    g->vine_top = 240.0f;
    g->vine_start_y = 240.0f;
    g->vine_blocked_cell = cell_index(g, 4, 11); /* Block_Buffer_1+$b4 = 8 fills the hole cell */
    sfx(g, SND_GROW_VINE); /* Setup_Vine queues Sfx_GrowVine again for the cloud vine */
    g->p.x = 58.0f; g->p.y = 272.0f - (float)h;
    g->p.facing = 1; g->p.behind_bg = 1; g->p.climb = 1; g->p.climb_auto = 1;
    g->stomp_chain = 0; g->stomp_timer = 0;
    g->pipe_scene = 10; g->pipe_timer = 0;
}

/* ClimbingSub + PlayerBGCollision on a vine (normal play, p.climb == 1).
 *  - Up/Down: 1 px/frame up with move force $20 (average 0.875 px/frame, 7 of every 8 frames)
 *    or 1 px/frame down with move force $ff (average 1.875 px/frame);
 *  - Left/Right: shimmy one step (+14, +4, -4, -14 px) when ClimbSideTimer reaches 0, then
 *    the timer is reloaded with 24 (it counts down every frame; releasing Left/Right clears it);
 *    the facing direction is inverted while shimmying;
 *  - afterwards the grip is re-checked: with a climbable cell in reach (and X low nibble in
 *    6..9) the player is snapped to PutPlayerOnVine's position; otherwise he lets go and falls;
 *  - gripping a $26 cell with Y < $20 starts Vine_AutoClimb (climb_auto = 1): forced Up with
 *    collision detection disabled until 28 px above the screen top, then the cloud area loads. */
static void update_climb(Game *g, GameInput in) {
    Player *p = &g->p;
    if (p->climb_auto) {
        if (player_box_top(g) < -28.0f) { game_enter_cloud(g); return; }
        in.up = true; in.down = false;
    }
    int mf = 0, ys = 0;
    if (in.up) { mf = 0x20; ys = -1; }
    else if (in.down) { mf = 0xFF; ys = 1; }
    if (mf != 0) {
        int sum = p->climb_dummy + mf;
        p->climb_dummy = sum & 0xFF;
        int carry = (sum >> 8) & 1;
        p->y += (float)(ys + carry);
    }
    /* ActionClimbing: 2-frame animation; frames last 8 ticks while climbing up, 4 otherwise */
    if (ys != 0) {
        if (p->anim_timer > 0) p->anim_timer--;
        if (p->anim_timer == 0) { p->anim_timer = (ys < 0) ? 8 : 4; p->anim = (p->anim + 1) & 1; }
    } else {
        p->anim = 0; p->anim_timer = 0;
    }
    if (p->climb_auto) return; /* Vine_AutoClimb: collision detection is off */
    if (p->climb_side_timer > 0) p->climb_side_timer--;
    bool l = in.left && !in.right, r = in.right && !in.left;
    if (l || r) {
        if (p->climb_side_timer == 0) {
            static const int CLIMB_ADDER[4] = { 14, 4, -4, -14 };
            int idx = r ? 0 : 2;
            if (p->facing < 0) idx++;
            p->x += (float)CLIMB_ADDER[idx];
            p->facing = r ? -1 : 1; /* Left_Right_Buttons EOR 3 */
            p->climb_side_timer = CLIMB_SIDE_TICKS;
        }
    } else {
        p->climb_side_timer = 0;
    }
    float box_top = player_box_top(g);
    int ci = climb_x_ok(p) ? climb_side_cell(g, p) : -1;
    if (ci >= 0) {
        int col = ci / MAX_ROWS;
        p->vx = 0.0f;
        if (p->x - 2.0f - g->cam_x < 16.0f) p->facing = -1;
        if (p->facing > 0) p->x = (float)(col * TS - 5);
        else p->x = (float)(col * TS + 9);
        if (box_top < 32.0f) p->climb_auto = 1; /* VineCollision: status-bar area */
    } else {
        /* lost the vine: PlayerBGCollision leaves the player in the falling state */
        p->climb = 0;
        p->vy = 0.0f; p->on_ground = 0;
        p->anim = 0; p->anim_timer = 0;
    }
}

/* Scene 10: PlayerEntrance / EntrMode2 / VineEntr in the cloud area (AltEntranceControl = 2,
 * JoypadOverride = Up).  The player waits at the bottom of the hole (X = 56, Y = $f0) while the
 * cloud vine grows to $60; then he climbs up with forced Up and collision detection off until
 * Y < $99 (153).  OffVine: Right is forced - he keeps his grip on the vine and shimmies around
 * it: +14 px to the right side of the vine, 24 frames later +4 px which takes his X to 75
 * (>= $48 = 72) -> PlayerRdy: normal control, facing right, BG priority and alt entrance
 * cleared.  He then drops the 24 px onto the cloud floor beside the hole. */
static void update_cloud_entrance(Game *g) {
    Player *p = &g->p;
    if (g->vine_height < VINE_CLOUD_HEIGHT) return; /* VineEntr: vine not yet at $60 */
    if (player_box_top(g) < 153.0f) {
        /* OffVine: collision detection back on, keep climbing (grip) and move right */
        if (p->climb_side_timer > 0) p->climb_side_timer--;
        if (p->climb_side_timer == 0) {
            p->x += (p->facing < 0) ? 4.0f : 14.0f;
            p->facing = -1;
            p->climb_side_timer = CLIMB_SIDE_TICKS;
        }
        int ci = climb_x_ok(p) ? climb_side_cell(g, p) : -1;
        if (ci >= 0) {
            int col = ci / MAX_ROWS;
            if (p->x - 2.0f - g->cam_x < 16.0f) p->facing = -1;
            if (p->facing > 0) p->x = (float)(col * TS - 5);
            else p->x = (float)(col * TS + 9);
        }
        if (p->x - 2.0f >= 72.0f) {
            /* PlayerRdy */
            p->climb = 0; p->climb_auto = 0; p->climb_side_timer = 0;
            p->vx = 0.0f; p->vy = 0.0f; p->on_ground = 0;
            p->anim = 0; p->anim_timer = 0;
            p->facing = 1; p->behind_bg = 0;
            g->alt_entrance = 0;
            g->pipe_scene = 0; g->pipe_timer = 0;
        }
        return;
    }
    /* forced Up (VineEntr: Player_State = 3, Block_Buffer_1+$b4 = 8, A = 8) */
    int sum = p->climb_dummy + 0x20;
    p->climb_dummy = sum & 0xFF;
    p->y += (float)(-1 + ((sum >> 8) & 1));
    if (p->anim_timer > 0) p->anim_timer--;
    if (p->anim_timer == 0) { p->anim_timer = 8; p->anim = (p->anim + 1) & 1; }
}

/* Original PlayerStarting_Y_Pos indexed by PlayerEntranceCtrl (2815): $b0 (176) for the normal
 * ground/underground start (ctrl 2), $50 (80) for the castle levels (ctrl 3, all x-4 areas).
 * The entry is the top of the 32-px player box in screen coordinates, so the feet line is
 * entry + 32: 208 on the normal floor (row 11), 112 on the upper-left castle ledge (row 5 of
 * the 1-4 layout, columns 0-2). */
static float level_start_feet(const Game *g) {
    if (g->lvl && g->lvl->area_type == 3) return 80.0f + 32.0f; /* $50 + 32 = 112 */
    if (in_water(g)) return 32.0f; /* PlayerStarting_Y_Pos[0] = 0: drops in from the top edge */
    return (float)(HUD_H + 11 * TS); /* 208: normal start on the row-11 floor */
}

/* Fresh level start after the intro card or after losing a life: the player is small again. */
void game_begin_level(Game *g, int world, int level) {
    SavedStatus s;
    save_status(g, &s, false);
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    g->hurry_up = false; g->hurry_timer = 0; /* fresh timer: no hurry-up state carried over */
    g->paused = 0; g->pause_timer = 0; g->pause_snd = 0; /* a fresh life starts unpaused */
    begin_play_level(g, world, level);
    restore_player(g, &s, 40.0f, level_start_feet(g));
    if (g->world == 1 && g->level == 2) {
        /* 1-2 header PlayerEntranceCtrl = 1 (PlayerStarting_Y_Pos = $20): Mario drops in from
         * the gap in the ceiling at the top-left corner (also when restarting after a life) */
        g->p.y = 64.0f - (float)player_h(g);
        g->p.on_ground = 0;
    }
    if (in_water(g)) water_player_setup(g); /* 2-2 / 7-2: swim from the top-left corner */
}

/* Level advance after completing a level: Mario keeps his power-up (Super/Fire). */
static void game_advance_level(Game *g, int world, int level) {
    SavedStatus s;
    save_status(g, &s, true);
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    g->hurry_up = false; g->hurry_timer = 0;
    g->paused = 0; g->pause_timer = 0; g->pause_snd = 0;
    begin_play_level(g, world, level);
    restore_player(g, &s, 40.0f, level_start_feet(g));
    if (in_water(g)) water_player_setup(g);
}

/* Load the pipe-intro scene (original "pipe intro area", L_GroundArea10) for world `world`
 * right before its second level: the WORLD x-2 card is shown, then the player walks to the
 * pipe and enters it (see update_pipe_scene).  Power-ups are kept. */
static void game_start_pipe_intro(Game *g, int world) {
    SavedStatus s;
    save_status(g, &s, true);
    memset(&g->p, 0, sizeof(g->p));
    g->world = world; g->level = 2;
    g->level_index = (world - 1) * 4 + 1;
    g->hurry_up = false; g->hurry_timer = 0;
    begin_play_area(g, &PIPE_INTRO_LEVEL);
    /* the pipes in this scene are pure scenery: Mario walks "behind" the green pipe and into
     * it instead of bumping into a solid wall */
    for (int i = 0; i < g->width * MAX_ROWS; i++) {
        if (g->cell[i] == CT_PIPE) g->cell[i] = CT_EMPTY;
    }
    restore_player(g, &s, 40.0f, 32.0f + 11.0f * TS);
    g->pipe_scene = 1; g->pipe_timer = 0;
}

void game_start(Game *g, int two_players, int world, int level) {
    memset(g->score, 0, sizeof(g->score));
    memset(g->coins, 0, sizeof(g->coins));
    memset(g->lives, 0, sizeof(g->lives));
    g->lives[0] = 3; g->lives[1] = 3;
    g->num_players = two_players ? 2 : 1;
    g->cur_player = 0;
    g->mode = GM_INTRO;
    g->mode_timer = 110;
    g->world = world; g->level = level;
    g->title_sel = two_players ? 1 : 0;
    g->transition = 0;
    g->brick_coin_flag = 0; g->brick_coin_timer = 0; /* InitializeGame/InitializeArea */
    g->paused = 0; g->pause_timer = 0; g->pause_snd = 0;
    game_begin_level(g, world, level);
    g->mode = GM_INTRO; /* begin_level keeps mode */
    g->mode_timer = 110;
    g->p.state = 0;
    sounds_play(SND_INTRO);
}

static void start_death(Game *g) {
    Player *p = &g->p;
    if (p->dead) return;
    /* If big/fiery and not a pit/time-up death, just shrink. */
    p->dead = 1; p->state = 4; p->state_timer = 0;
    p->land_jump = 0; p->jump_hold = 0;
    p->vy = -4.5f; p->vx = 0; p->on_ground = 0; p->power = 0; p->star_timer = 0;
    p->y -= 4.0f;
    g->mode = GM_DEAD;
    g->mode_timer = DEATH_DELAY;
    /* DeathMusic is event music: LoadEventMusic resets NoteLengthTblAdder, so the hurry-up
     * tempo (and any jingle still playing) ends with the life. */
    g->hurry_up = false; g->hurry_timer = 0;
    sfxp(g, SND_DEATH);
}

/* ForceInjury: a Super/Fiery Mario hit by an enemy becomes small at once (small hit box, the
 * feet stay where they were), but the change is shown through subroutine $0a PlayerInjuryBlink:
 * TimerControl counts down from $ff to $c8 (55 frames): the first 15 frames freeze the player
 * in the big jump pose while InjuryTimer blinks him (sprites hidden on every odd frame); from
 * frame 16 he is controllable again while the change-size animation alternates the small and
 * big swimming frames every 4 frames (HandleChangeSize -> ShrinkPlayer, 10 steps = 40 frames);
 * after frame 55 normal play resumes.  InjuryTimer = 8 (an interval timer: one unit every 21
 * frames) keeps him blinking and invulnerable for 221 frames in total. */
#define INJURY_BLINK_TICKS 221
#define SHRINK_TICKS       55
static void hurt_player(Game *g) {
    Player *p = &g->p;
#if ENABLE_DEV_MENU
    if (devmenu_god_mode()) return;
#endif
    if (p->dead || p->invuln > 0 || p->star_timer > 0) return;
    if (p->power > 0) {
        change_player_size(p, 0); /* shrink keeping the feet on the ground */
        p->power = 0;
        p->crouch = 0;
        p->invuln = INJURY_BLINK_TICKS;
        p->state = 1; p->state_timer = SHRINK_TICKS; /* PlayerInjuryBlink: 15 frozen + 39 control frames */
        sfx(g, SND_SHRINK); /* Sfx_PipeDown_Injury, $10 */
    } else {
        start_death(g);
    }
}

/* ------------------------------------------------------------------ blocks & items */

static void spawn_item_from_block(Game *g, int col, int row, uint8_t kind, bool from_brick) {
    Item *it = NULL;
    for (int i = 0; i < MAX_ITEMS; i++) if (!g->items[i].active) { it = &g->items[i]; break; }
    if (!it) return;
    memset(it, 0, sizeof(*it));
    it->active = true; it->kind = kind;
    /* SetupPowerUp: the power-up object takes the block's X position and Y - 8; DrawPowerUp
     * adds 8 back to the sprite Y (and the NES draws sprites one scanline lower), so the
     * power-up sprite starts exactly over the block, hidden behind it, at X = block left. */
    it->x = (float)(col * TS);
    it->y = 32.0f + (float)(row * TS) + 1.0f;
    it->w = 16; it->h = 16;
    it->emerge = ITEM_EMERGE_STEPS; /* GrowThePowerUp: 17 steps of 1 px every 4 frames */
    it->dir = 1;
    it->vx = 0; it->vy = 0;
    if (kind == ITEM_STAR) { it->pal = 2; }
    else if (kind == ITEM_1UP) { it->pal = 1; }
    else if (kind == ITEM_FLOWER) { it->pal = 1; it->vx = 0; }
    else { it->pal = 2; it->vx = 0; } /* rolls when the emerge finishes (see update_items) */
    (void)from_brick;
    sfx(g, SND_POWERUP_APPEAR);
}

static void collect_coin(Game *g, int col, int row, bool from_block) {
    Player *p = &g->p;
    int pl = g->cur_player & 1;
    g->coins[pl]++;
    add_score(g, 200);
    g->stat_coins++;
    bool one_up = false;
    if (g->coins[pl] >= 100) {
        /* GiveOneCoin: CoinTally == 100 -> reset the tally to 0, give the player an extra
         * life and queue Sfx_ExtraLife.  In the original that store overwrites the coin grab
         * sound queued earlier in the same frame (CheckForCoinMTiles / SetupJumpCoin), so the
         * 100th coin plays only the 1-up sound; Square2SfxHandler then shields it from other
         * square 2 sounds.  The 200 points are still awarded below. */
        g->coins[pl] -= 100;
        g->lives[pl]++;
        sfxp(g, SND_1UP);
        one_up = true;
    }
    if (from_block) {
        /* SetupJumpCoin: a coin jumps out of the top of the bumped block (X = column*16+5,
         * Y = block top, Y speed $fb) and turns into the "200" floatey number on the way down */
        add_popup(g, (float)(col * TS + 5), 32.0f + (float)(row * TS), 200, 4);
    } else {
        add_popup(g, (float)(col * TS + 4), 32.0f + (float)(row * TS) - 8.0f, 200, 0);
    }
    if (!one_up) sfx(g, SND_COIN); /* Sfx_CoinGrab (replaced by the 1-up sound on the 100th coin) */
    (void)p;
}

static bool break_brick(Game *g, int col, int row, bool big) {
    int i = cell_index(g, col, row);
    if (i < 0) return false;
    if (!big) {
        if (g->cell[i] == CT_BRICK) {
            add_bump(g, col, row);
            sfx(g, SND_BUMP);
        }
        return false;
    }
    g->grid[i] = 0;
    g->cell[i] = CT_EMPTY;
    g->content[i] = 0;
    add_score(g, 50);
    /* SpawnBrickChunks (7416): two block objects on the broken block's column, one at the
     * block top (Y_Speed $fa = -6) and one 8 px lower (Y_Speed $fc = -4); both X_Speed = $f0
     * (left 1 px/frame) with the second sprite of each pair mirrored to the right.  An older
     * shatter is replaced, like the two shared block-object slots of the original. */
    BrickChunks *bc = &g->brick_chunks;
    memset(bc, 0, sizeof(*bc));
    bc->active = true;
    bc->orig_x = col * TS;
    bc->x = col * TS;
    bc->y[0] = HUD_H + row * TS;
    bc->y[1] = bc->y[0] + 8;
    bc->y_speed[0] = -6;
    bc->y_speed[1] = -4;
    sfx(g, SND_BREAK);
    return true;
}

/* BlockObjectsCore (7443) + ImposeGravityBlock (7660) + MoveObjectHorizontally (7541) for the
 * brick chunks: fractional Y accumulator adds Y_MoveForce, carry goes into Y; then the
 * downward force $50 is added to Y_MoveForce and its carry to Y_Speed; the speed is clamped
 * at MaxSpdBlockData[1] = 8 once Y_MoveForce >= $80; X moves left 1 px/frame.  The animation
 * ends when the top pair leaves the screen vertically (Y_HighPos 0 above or Y >= $f0). */
static void brick_chunk_gravity(int *y, int *ys, int *yf, int *yd) {
    int sumd = *yd + *yf;
    *yd = sumd & 0xFF;
    int carry = (sumd >> 8) & 1;
    *y += *ys + carry;
    int sumf = *yf + 0x50;
    *yf = sumf & 0xFF;
    *ys += (sumf >> 8) & 1;
    if (*ys >= 8 && *yf >= 0x80) { *ys = 8; *yf = 0; }
}

static void update_brick_chunks(Game *g) {
    BrickChunks *bc = &g->brick_chunks;
    if (!bc->active) return;
    for (int j = 0; j < 2; j++)
        brick_chunk_gravity(&bc->y[j], &bc->y_speed[j], &bc->y_force[j], &bc->y_dummy[j]);
    bc->x -= 1;
    if (bc->y[0] < 0 || bc->y[0] >= 0xF0) bc->active = false;
}

static void defeat_enemy(Game *g, Enemy *e, bool silent);

/* A block bumped from below is written as the "blank metatile $23" in the original block
 * buffer; an enemy standing on top of it then fails its ground check (HandleEToBGCollision
 * / KillEnemyAboveBlock):
 *   - a Goomba is defeated outright (ShellOrBlockDefeat): it flips over, pops up and drops
 *     off the bottom of the screen (100 points);
 *   - a Koopa / Buzzy Beetle (or a demoted Paratroopa) is stunned (ChkToStunEnemies ->
 *     SetStun, without the "defeated" bit): it pops up, tumbles as an upside-down shell,
 *     lands as an upside-down shell and walks out of it later (ReviveStunned); 100 points;
 *   - a Hammer Bro is defeated outright (HammerBroBGColl -> ChkUnderEnemy sees the blank
 *     $23 metatile -> KillEnemyAboveBlock -> ShellOrBlockDefeat -> ChkToStunEnemies ->
 *     SetStun with the state bit 5 set, 1000 points, Sfx_EnemySmack, state $22, Y -= 2,
 *     Y_Speed -3 and knocked away at +/-1 px/frame; same as defeat_enemy).  Previously the
 *     port wrongly jumped straight to ChkToStunEnemies/SetStun without killing him.
 * Called for every block that really bumps (question blocks, hidden blocks, bricks with
 * items and plain bricks, including bricks broken by big Mario). */
static void bump_block_enemies(Game *g, int col, int row) {
    float top = (float)(HUD_H + row * TS);
    float left = (float)(col * TS), right = left + (float)TS;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        if (!e->active || e->state == 2) continue;
        if (e->type == EN_BOWSER || e->type == EN_PODOBOO || game_is_firebar(e->type) ||
            e->type == EN_PIRANHA || e->type == EN_BOWSER_FIRE || e->type == EN_BULLET) continue;
        float feet = e->y + (float)e->h;
        if (fabsf(feet - top) > 3.5f) continue;          /* not standing on this block */
        if (e->x + (float)e->w <= left + 0.5f || e->x >= right - 0.5f) continue;
        if (e->type == EN_GOOMBA) {
            defeat_enemy(g, e, false);
            continue;
        }
        if (e->type == EN_HAMMER) {
            /* HammerBroBGColl (12680): ChkUnderEnemy returns the blank metatile $23 left
             * by the bump, cmp #$23 falls into KillEnemyAboveBlock -> ShellOrBlockDefeat:
             * the Hammer Bro is defeated (not merely re-jumped), state $22 with state d5
             * set, Y -= 2, Y_Speed -3, knocked away at +/-1 px/frame, 1000 points and
             * Sfx_EnemySmack; KillEnemyAboveBlock then overrides Y_Speed with $fc (-4). */
            defeat_enemy(g, e, false);
            e->vy = -4.0f;
            continue;
        }
        if (e->type == EN_KOOPA_GREEN || e->type == EN_KOOPA_RED || e->type == EN_BUZZY ||
            e->type == EN_PARATROOPA || e->type == EN_PARATROOPA_JUMP) {
            float away = ((e->x + (float)e->w * 0.5f) >= (g->p.x + 6.0f)) ? 1.0f : -1.0f;
            /* ChkToStunEnemies (12455): $0e/$0f/$10 paratroopas are demoted (id & 1 -> koopa)
             * before SetStun. */
            if (e->type == EN_PARATROOPA || e->type == EN_PARATROOPA_JUMP) {
                e->type = EN_KOOPA_GREEN; e->flying = false; e->h = 24;
            }
            e->state = 2; e->upside = 1; e->stun = 1; e->timer = 0;
            e->y = feet - 14.0f - 2.0f; e->w = 14; e->h = 14; /* shell box, bottom kept, Y -= 2 */
            e->vx = 1.0f * away; e->vy = -3.0f; e->dir = (away > 0.0f) ? 1 : -1;
            e->on_ground = 0;
            add_score(g, 100);
            sfx(g, SND_KICK); /* Sfx_EnemySmack */
        } else {
            defeat_enemy(g, e, false);
        }
    }
}

static void hit_block_from_below(Game *g, int col, int row) {
    int i = cell_index(g, col, row);
    if (i < 0) return;
    Player *p = &g->p;
    bool big = p->power > 0;
    uint8_t ct = g->cell[i];
    g->stat_blocks_hit++;
    if (ct == CT_HIDDEN) {
        uint8_t cont = g->content[i];
        g->cell[i] = CT_USED;
        g->grid[i] = 0xC4;
        if (cont == ITEM_1UP) {
            spawn_item_from_block(g, col, row, ITEM_1UP, false);
        } else {
            collect_coin(g, col, row, true);
        }
        add_bump(g, col, row);
        bump_block_enemies(g, col, row);
        return;
    }
    if (ct == CT_QUESTION) {
        uint8_t cont = g->content[i];
        g->cell[i] = CT_USED;
        g->grid[i] = 0xC4;
        add_bump(g, col, row);
        if (cont == ITEM_COIN) {
            collect_coin(g, col, row, true);
        } else if (cont == ITEM_MUSHROOM) {
            spawn_item_from_block(g, col, row, big ? ITEM_FLOWER : ITEM_MUSHROOM, false);
            add_score(g, 100); /* block hit bonus in SMB style */
        } else if (cont == ITEM_STAR || cont == ITEM_1UP) {
            spawn_item_from_block(g, col, row, cont, false);
        } else {
            collect_coin(g, col, row, true);
        }
        bump_block_enemies(g, col, row);
        return;
    }
    if (ct == CT_COIN_BRICK) {
        /* BrickWithCoins (metatiles $58/$5d): the multi-coin brick, unbreakable even for
         * big Mario (Block_State = $11 in the original).  When BrickCoinTimerFlag ($06bc)
         * is clear the first bump loads BrickCoinTimer ($079d) with $0b and sets the flag.
         * While the timer has not run out the block keeps its old metatile and each bump
         * drops a coin; once the timer is 0 the next bump still drops a coin (BumpBlock
         * uses the original metatile) and turns the brick into the used block $c4.  The
         * interval ticks are counted down in game_tick (every 21 frames, DecTimers). */
        if (!g->brick_coin_flag) {
            g->brick_coin_timer = 11;
            g->brick_coin_flag = 1;
        }
        add_bump(g, col, row);
        collect_coin(g, col, row, true);
        if (g->brick_coin_timer == 0) {
            g->grid[i] = 0xC4;
            g->cell[i] = CT_USED;
        }
        bump_block_enemies(g, col, row);
        return;
    }
    if (ct == CT_BRICK_ITEM) {
        uint8_t cont = g->content[i];
        g->cell[i] = CT_USED;
        g->grid[i] = 0xC4;
        add_bump(g, col, row);
        if (cont == ITEM_VINE) {
            /* Cloud-bonus vines (2-1/5-2 -> day sky 43, 3-1/6-2 -> night sky 52) and the 4-2
             * vine (destination area 47: the 19-coin surface with the 6/7/8 warp pipes) all
             * grow the two-piece 96-px climbable vine (to the very top of the screen) out of
             * the bumped block's top. */
            if (g->vine_dest_area == 43 || g->vine_dest_area == 52 || g->vine_dest_area == 47)
                setup_vine(g, col, row);
            bump_block_enemies(g, col, row);
            return;
        }
        if (cont == ITEM_COIN) collect_coin(g, col, row, true);
        else if (cont == ITEM_MUSHROOM) spawn_item_from_block(g, col, row, big ? ITEM_FLOWER : ITEM_MUSHROOM, true);
        else spawn_item_from_block(g, col, row, cont, true);
        add_score(g, 100);
        bump_block_enemies(g, col, row);
        return;
    }
    if (ct == CT_BRICK) {
        if (big) break_brick(g, col, row, true);
        else { add_bump(g, col, row); sfx(g, SND_BUMP); }
        bump_block_enemies(g, col, row);
        return;
    }
    if (ct == CT_SOLID || ct == CT_USED || ct == CT_PIPE || ct == CT_BRIDGE) {
        sfx(g, SND_BUMP);
    }
}

/* ------------------------------------------------------------------ enemies */

static Enemy *new_enemy(Game *g) {
    for (int i = 0; i < MAX_ENEMIES; i++) if (!g->enemies[i].active) {
        memset(&g->enemies[i], 0, sizeof(Enemy));
        g->enemies[i].active = true;
        return &g->enemies[i];
    }
    return NULL;
}

static void spawn_enemy_from_def(Game *g, const EnemyDef *d) {
    int x = (int)d->xlo | ((int)d->xhi << 8);
    int y = d->y;
    /* ProcessEnemyData BuzzyBeetleMutate (7992-7995): under PrimaryHardMode goombas from the
     * enemy stream are replaced by buzzy beetles. */
    uint8_t ty = d->type;
    if (ty == EN_GOOMBA && g->hard_mode) ty = EN_BUZZY;
    if (ty == EN_PIRANHA) {
        Enemy *e = new_enemy(g);
        if (!e) return;
        e->type = EN_PIRANHA; e->x = (float)x; e->y = (float)y; /* y is pipe top screen y */
        e->base_x = e->x; e->base_y = e->y;
        e->w = 16; e->h = 24; e->state = 0; e->timer = 0; e->pal = 1; e->fireproof = true;
        return;
    }
    Enemy *e = new_enemy(g);
    if (!e) return;
    int bottom = HUD_H + y;
    e->type = ty;
    e->x = (float)x;
    e->base_x = (float)x; e->base_y = (float)bottom;
    e->timer = 0; e->anim = 0; e->anim_timer = 0; e->dir = -1; e->on_ground = 0;
    switch (ty) {
    case EN_GOOMBA: e->w = 14; e->h = 16; e->y = (float)(bottom - 16); e->vx = -ENEMY_SPEED; e->pal = 1; break;
    case EN_KOOPA_GREEN:
    case EN_KOOPA_RED: e->w = 14; e->h = 24; e->y = (float)(bottom - 24); e->vx = -ENEMY_SPEED; e->pal = 1; break;
    case EN_PARATROOPA: e->w = 14; e->h = 24; e->y = (float)(bottom - 24); e->vx = -ENEMY_SPEED; e->pal = 1; e->flying = true; break;
    case EN_PARATROOPA_JUMP:
        /* InitJumpGPTroopa (8868): MovingDir 2 (left), X_Speed $f8 (-0.5 px/frame), 24-px tall
         * box, no initial vertical speed (gravity and EnemyJump make it hop, see update_enemies).
         * y_pos / y_high / y_speed / y_force / y_dummy are the 8-bit vertical state used by
         * ImposeGravity (fly_cheep_gravity). */
        e->w = 14; e->h = 24; e->y = (float)(bottom - 24);
        e->vx = -ENEMY_SPEED; e->pal = 1;
        e->y_pos = (bottom - 24) & 0xff; e->y_high = 1;
        e->y_speed = 0; e->y_force = 0; e->y_dummy = 0; e->vy = 0.0f;
        break;
    case EN_BUZZY: e->w = 14; e->h = 16; e->y = (float)(bottom - 16); e->vx = -ENEMY_SPEED; e->pal = 1; e->fireproof = true; break;
    case EN_PODOBOO:
        /* InitPodoboo (8144): Y_HighPos = 2, Y_Position = 2 (just below the bottom of the
         * screen), EnemyIntervalTimer = 1, Enemy_State = 0, SmallBBox ($09: InitVStf clears
         * Y_Speed and Y_MoveForce).  The sprite X is the data X; the Y is overwritten by
         * InitPodoboo on every launch. */
        e->w = 10; e->h = 6; e->x = (float)x;
        e->y_high = 2; e->y_pos = 2; e->y_speed = 0; e->y_force = 0; e->y_dummy = 0;
        e->timer = 1; e->vy = 0.0f; e->y = 258.0f; e->fireproof = true; e->pal = 2;
        break;
    case EN_BOWSER:
        /* InitBowser (8504): the front object keeps the enemy data position (2160,128 in
         * 1-4; identifiers >= $15 get no +8 Y offset), the rear half is positioned 16 px
         * behind at draw time.  Timers: feet $20, jump frame timer $20, fire breath $df
         * (223 frames), 5 hit points, initial movement speed 2. */
        e->w = 30; e->h = 32; e->y = (float)(HUD_H + y - 32); e->x = (float)x;
        e->base_x = e->x; e->vx = 0; e->dir = 1; e->hit_points = 5; e->timer = 0x20;
        e->bow_orig_x = x; e->bow_speed = 2; e->bow_feet = 0x20; e->bow_fire = 0xdf;
        e->bow_body = 0; e->bow_range = 0; e->bow_force = 0; e->bow_dummy = 0;
        e->vy = 0; e->on_ground = 1;
        e->fireproof = true; e->pal = 1;
        break;
    case EN_HAMMER:
        /* InitHammerBro (8188): HammerThrowingTimer = 0, Enemy_X_Speed = 0, EnemyIntervalTimer
         * = HBroWalkingTimerData[SecondaryHardMode] ($80 normal / $50 hard), BoundBoxCtrl $0b
         * (BoundBoxCtrlData+$16: 4,4,$0c,$1c -> [X+4,X+12] x [Y+4,Y+28]); SetBBox -> InitVStf
         * (Y_Speed / Y_MoveForce = 0) and MovingDir = 2 (left).  CheckpointEnemyID adds 8 to
         * the record Y (orig Enemy_Y_Position) which equals bottom - 24 for the 24-px sprite
         * (e->y = JSON y + 8).  EnemyAttributeData[$05] = 1 (palette 1). */
        e->w = 16; e->h = 24; e->y = (float)(bottom - 24);
        e->vx = 0.0f; e->vy = 0.0f; e->dir = -1; e->pal = 1; e->fireproof = false;
        e->timer = secondary_hard_mode(g) ? 0x50 : 0x80;
        e->hb_jump_timer = 0; e->hb_throw_timer = 0; e->hb_jump_len = 0; e->hb_flags = 0;
        e->y_pos = ((int)floorf(e->y)) & 0xff; e->y_high = 1;
        e->y_speed = 0; e->y_force = 0; e->y_dummy = 0;
        break;
    case EN_BLOOBER:
        /* InitBloober (8206): BlooperMoveSpeed = 0, SmallBBox $09, Enemy_MovingDir = 2 (left),
         * InitVStf clears Y_Speed / Y_MoveForce.  CheckpointEnemyID adds 8 to the enemy data Y
         * (JSON y + 8 = original Enemy_Y_Position = the top of the 24-px sprite); with h = 24
         * the generic bottom = HUD_H + y gives the same value. */
        e->w = 16; e->h = 24; e->y = (float)(bottom - 24);
        e->vx = 0; e->vy = 0; e->dir = -1; e->pal = 3; e->fireproof = false;
        e->blo_speed = 0; e->blo_counter = 0; e->y_force = 0; e->timer = 0;
        break;
    case EN_CHEEP:
        /* InitCheepCheep (8243) for a statically placed swimming cheep cheep (the regular
         * 2-2 / 7-2 cheeps come from the $17 frenzy instead, see spawn_water_cheep_frenzy). */
        e->w = 16; e->h = 24; e->y = (float)(bottom - 24);
        e->vx = 0; e->vy = 0; e->dir = -1; e->pal = 1; e->fireproof = false;
        e->cheep_id = 0x0a; e->cheep_flag = 0; e->cheep_orig_y = (int)e->y;
        e->anim = 0; e->y_dummy = 0; e->timer = 0;
        break;
    case EN_LAKITU:
        /* InitLakitu (8254): if EnemyFrenzyBuffer is already set (another frenzy is armed, or
         * the Spiny buffer of a live Lakitu) KillLakitu erases the new object at once.
         * SetupLakitu: LakituReappearTimer = 0, X_Speed = 0 (InitHorizFlySwimEnemy), TallBBox
         * $03, MovingDir 2; CheckpointEnemyID already added 8 to the data row*16 Y (the y=32
         * records of 4-1/6-1/8-2 give Y_Position 40).  State 0. */
        if (g->frenzy_buf != 0) { e->active = false; return; } /* KillLakitu */
        e->w = 16; e->h = 24; e->pal = 1; e->fireproof = false;
        e->x = (float)x; e->y = (float)(y + 8);
        e->vx = 0.0f; e->vy = 0.0f; e->fly_xs = 0; e->y_speed = 0; e->dir = -1;
        e->state = 0; e->timer = 0;
        g->lakitu_reappear = 0;
        break;
    case EN_SPINY:
        /* Walking Spiny placed directly by a stream record (the normal source is CreateSpiny
         * in lakitu_spiny_handler): h = 24, palette 2, SmallBBox $09, X_Speed $08 (0.5
         * px/frame) to the left. */
        e->w = 16; e->h = 24; e->y = (float)(bottom - 24);
        e->vx = -0.5f; e->vy = 0.0f; e->dir = -1; e->pal = 2; e->fireproof = false;
        e->fly_xs = 0xf8; e->state = 0; e->on_ground = 1;
        break;
    default:
        if (game_is_firebar(ty)) {
            /* InitShortFirebar / InitLongFirebar (8375): centre = data X+4, Y+4 (the firebar
             * Y byte is the screen Y directly, no +8 and no playfield offset), spin state
             * starts at 0, short firebars have 5 balls and long ones 11. */
            int spd, dir, lng;
            firebar_params(ty, &spd, &dir, &lng);
            e->type = ty; e->w = 8; e->h = 8;
            e->x = (float)(x + 4); e->y = (float)(y + 4);
            e->base_x = e->x; e->base_y = e->y;
            e->fb_speed = (uint8_t)spd; e->fb_dir = (uint8_t)dir; e->fb_long = (uint8_t)lng;
            e->fb_high = 0; e->fb_low = 0; e->timer = 0; e->fireproof = true; e->pal = 2;
            break;
        }
        /* Unknown enemy for this scope: harmless walker placeholder. */
        e->w = 14; e->h = 16; e->y = (float)(bottom - 16); e->vx = -ENEMY_SPEED; e->pal = 1; e->fireproof = true;
        e->type = EN_BUZZY;
        break;
    }
}

/* Spawn an enemy of `type` at an explicit world X (HandleGroupEnemies places the members of a
 * group enemy object at ScreenRight_X_Pos + 24*k instead of the object's own X). */
static void spawn_enemy_at(Game *g, int x, int y, uint8_t type) {
    EnemyDef d;
    d.xlo = (uint8_t)(x & 0xFF); d.xhi = (uint8_t)((x >> 8) & 0xFF);
    d.y = (uint8_t)(y & 0xFF); d.type = type; d.hard = 0;
    spawn_enemy_from_def(g, &d);
}

/* LargeLiftUp ($26, id 38) / LargeLiftDown ($27, id 39) and the small lifts PlatLiftUp
 * ($2b, id 43) / PlatLiftDown ($2c, id 44): the lifts over the pits of 1-2 and the lava of
 * 2-4 / 5-4.  The enemy record's Y byte is the original Enemy_Y_Position, which for lift
 * platforms is the screen Y of the platform top itself (no +8 and no playfield offset), and
 * PosPlatform (CommonSmallLift) adds 12 px to X.  The platform then only rises (PlatLiftUp:
 * MoveForce $10, Y_Speed $ff) or only descends (PlatLiftDown: MoveForce $f0, Y_Speed 0),
 * 15/16 px per frame; see update_platforms.  Small lifts belong to the same enemy class in
 * InitEnemyRoutines (CommonSmallLift sets bounding box control 4 = 24x6) but RunSmallPlatform
 * treats them as TWO boxes 128 px apart (Y and (Y+$80)&$ff), see platform_landing and
 * platform_top_y. */
static void spawn_lift_from_def(Game *g, const EnemyDef *d) {
    int x = (int)d->xlo | ((int)d->xhi << 8);
    int y = d->y;
    int small = (d->type == EN_LIFT_SMALL_UP || d->type == EN_LIFT_SMALL_DOWN);
    Platform *pl = NULL;
    for (int i = 0; i < 8; i++) if (!g->platforms[i].active) { pl = &g->platforms[i]; break; }
    if (!pl) return;
    memset(pl, 0, sizeof(*pl));
    pl->active = true; pl->kind = d->type;
    pl->x = (float)(x + 12); pl->y = (float)y;
    pl->base_x = pl->x; pl->base_y = pl->y;
    pl->w = small ? 24 : 48; pl->h = small ? 6 : 8;
    pl->phase = 0; pl->moving = 0;
    pl->mode = (d->type == EN_LIFT_UP || d->type == EN_LIFT_SMALL_UP) ? 4 : 3;
    pl->small = small ? 1 : 0;
    pl->col_flag = 0;
    pl->prev_x = pl->x; pl->prev_y = pl->y;
}

/* Moving platforms of 1-3 / 1-4 from the enemy stream (InitHoriPlatform $28 -> EN_PLATFORM,
 * InitVertPlatform $25 -> EN_PLATFORM_V; enemy identifiers >= $15 do not get the +8 Y
 * adjustment, and there is no playfield offset: the data Y is the screen Y of the platform
 * top).  Horizontal platforms start at their data X with both counters at zero and move left
 * first (XMovePrimaryCounter bit 1 clear); vertical ones store top/centre bounds:
 *   Y < $80: top = Y, centre = Y + $40 (falls first);
 *   Y >= $80: top = -Y ($100 - Y), centre = Y + $c0 (rises first). */
static void spawn_platform_from_def(Game *g, const EnemyDef *d) {
    int x = (int)d->xlo | ((int)d->xhi << 8);
    int y = (int)d->y;
    Platform *pl = NULL;
    for (int i = 0; i < 8; i++) if (!g->platforms[i].active) { pl = &g->platforms[i]; break; }
    if (!pl) return;
    memset(pl, 0, sizeof(*pl));
    pl->active = true; pl->kind = d->type;
    pl->x = (float)x; pl->y = (float)y;
    pl->base_x = pl->x; pl->base_y = pl->y;
    /* CommonPlatCode (8930): bounding box control 5 (32 px wide) in castle areas or secondary
     * hard mode, 6 (48 px wide) otherwise; the sprite is hidden for the last 2 tiles (32 px)
     * in the same cases (DrawLargePlatform 13343). */
    pl->w = ((g->lvl && g->lvl->area_type == 3) || secondary_hard_mode(g)) ? 32 : 48;
    pl->h = 8;
    pl->y_high = 1; pl->pair = -1; pl->rope = -1;
    pl->prev_x = pl->x; pl->prev_y = pl->y;
    if (d->type == EN_PLATFORM_V) {
        pl->mode = 0;
        pl->ypos = y & 0xff; pl->y = (float)pl->ypos;
        if (pl->ypos < 0x80) {
            pl->y_top = pl->ypos;
            pl->y_center = (pl->ypos + 0x40) & 0xff;
        } else {
            pl->y_top = (0x100 - pl->ypos) & 0xff;
            pl->y_center = (pl->ypos + 0xc0) & 0xff;
        }
        pl->y_speed = 0; pl->y_force = 0; pl->y_dummy = 0;
    } else {
        pl->mode = 1;
        pl->prim = 0; pl->sec = 0; pl->xacc = 0;
    }
}

/* ------------------------------------------------------------------ balance / drop platforms
 *
 * Balance platforms (3-3/4-3/6-3, original enemy object $24 InitBalPlatform 8879, run by
 * BalancePlatform 10667) come in pairs: the first record of a pair is the passive platform
 * (Enemy_State = $ff) and the second one the active platform (Enemy_State = passive slot).
 * Only the active slot runs the logic; its own collision code tests both boxes, the pair is
 * moved in opposite directions while the player stands on one of them, and when the other
 * one reaches the top of the rope ($2d) with the player on its partner the rope snaps: both
 * platforms fall (+1000 points), are erased at Y_HighPos 3 and leave the rope tiles written
 * so far in the nametable.
 * Drop platforms ($29 InitDropPlatform 8900 / DropPlatform 10952, 3-3/6-3/7-4) stand still
 * until the player stands on them and then fall with force $7f/max 2. */

/* Calibrate the rope column of a balance platform (SetupPlatformRope 10806): the rope is a
 * 16-px wide pair of BG tiles at tile column ((X + 8 + (hard ? 0 : 16)) & $fff0) >> 3. */
static int rope_alloc(Game *g, const Platform *pl) {
    int col = (((int)pl->x + 8 + (secondary_hard_mode(g) ? 0 : 16)) & ~15) >> 3;
    for (int i = 0; i < g->nropes; i++) if (g->ropes[i].col == col) return i;
    if (g->nropes < 8) {
        int i = g->nropes++;
        g->ropes[i].col = col;
        memset(g->ropes[i].row, 0, sizeof(g->ropes[i].row));
        return i;
    }
    /* all eight columns in use: recycle the leftmost one (scrolled far behind the camera) */
    int best = 0;
    for (int i = 1; i < g->nropes; i++) if (g->ropes[i].col < g->ropes[best].col) best = i;
    g->ropes[best].col = col;
    memset(g->ropes[best].row, 0, sizeof(g->ropes[best].row));
    return best;
}

/* InitBalPlatform (8879) / InitDropPlatform (8900): spawned from the enemy stream. */
static void spawn_bal_platform_from_def(Game *g, const EnemyDef *d) {
    int datax = (int)d->xlo | ((int)d->xhi << 8);
    int datay = (int)d->y;
    Platform *pl = NULL;
    for (int i = 0; i < 8; i++) if (!g->platforms[i].active) { pl = &g->platforms[i]; break; }
    if (!pl) return;
    memset(pl, 0, sizeof(*pl));
    pl->active = true; pl->kind = d->type;
    pl->h = 8;
    pl->pair = -1; pl->rope = -1; pl->phase = 0; pl->small = 0; pl->col_flag = 0;
    pl->y_speed = 0; pl->y_force = 0; pl->y_dummy = 0;
    if (d->type == EN_DROP_PLATFORM) {
        /* InitDropPlatform (8900): PlatformCollisionFlag = $ff, CommonPlatCode.  No Y or X
         * adjustment (enemy identifiers >= $15 get no +8 Y). */
        pl->mode = 6; pl->is_active = 1;
        pl->w = ((g->lvl && g->lvl->area_type == 3) || secondary_hard_mode(g)) ? 32 : 48;
        pl->x = (float)datax; pl->ypos = datay & 0xff; pl->y_high = 1; pl->y = (float)pl->ypos;
        pl->base_x = pl->x; pl->base_y = pl->y; pl->prev_x = pl->x; pl->prev_y = pl->y;
        return;
    }
    /* InitBalPlatform (8879): Y -= 2; PosPlatform(2) subtracts 8 from X unless SecondaryHardMode
     * is set; the first platform of a pair is the passive one (Enemy_State = $ff), the next
     * one the active platform whose Enemy_State points at the passive slot; MovingDir = 0;
     * PosPlatform(0) adds 8 to X back. */
    int x = secondary_hard_mode(g) ? datax : datax - 8;
    pl->mode = 5;
    if (g->bal_align < 0 || g->bal_align >= 8 || !g->platforms[g->bal_align].active) {
        pl->is_active = 0;
        g->bal_align = (int)(pl - g->platforms);
    } else {
        int pas = g->bal_align;
        pl->is_active = 1;
        pl->pair = pas;
        g->platforms[pas].pair = (int)(pl - g->platforms);
        g->bal_align = -1;
    }
    x += 8;
    pl->w = ((g->lvl && g->lvl->area_type == 3) || secondary_hard_mode(g)) ? 32 : 48;
    pl->x = (float)x;
    pl->ypos = (datay - 2) & 0xff; pl->y_high = 1; pl->y = (float)pl->ypos;
    pl->base_x = pl->x; pl->base_y = pl->y; pl->prev_x = pl->x; pl->prev_y = pl->y;
    pl->rope = rope_alloc(g, pl);
}

static void kill_enemy(Game *g, Enemy *e, bool by_fire, bool silent) {
    if (!e->active) return;
    if (e->type == EN_PIRANHA || game_is_firebar(e->type) || e->type == EN_PODOBOO) {
        if (e->type == EN_PIRANHA) {
            e->active = false; add_score(g, 200); g->stat_enemies_killed++;
            if (!silent) sfx(g, SND_KICK);
        }
        return;
    }
    if (e->type == EN_BOWSER) {
        if (by_fire && e->state == 0) {
            e->hit_points--;
            if (e->hit_points <= 0) {
                e->state = 2; e->upside = 1; e->vx = 0; e->vy = -2.0f; e->bow_speed = 0;
                add_score(g, 5000); g->stat_enemies_killed++; sfx(g, SND_BOWSER_FALL);
            }
        }
        return;
    }
    if ((e->type == EN_PARATROOPA || e->type == EN_PARATROOPA_JUMP) && !by_fire) {
        e->type = EN_KOOPA_GREEN; e->flying = false; e->h = 24; e->y += 0; e->vy = 0; e->on_ground = 0;
        add_score(g, 400); g->stat_enemies_killed++;
        return;
    }
    /* stomped goomba (EnemyStomped -> ChkForDemoteKoopa -> HandleStompedShellE): flat for two
     * interval-timer periods (ChkKillGoomba erases it when the timer set to $10 by
     * HandleStompedShellE has counted down to $0e, i.e. about 42 frames).  Like every stomp
     * below ID $09 it is part of the stomp chain (StompChainCounter++ + floatey number); the
     * points/1-UP are paid out by the floatey routine five frames later. */
    e->state = 2; e->timer = 42;
    e->upside = 0; e->stun = 0;
    e->vx = 0; e->vy = 0;
    stomp_chain_register(g, e);
    g->stat_enemies_killed++;
    if (!silent) sfx(g, SND_STOMP);
}

/* ShellOrBlockDefeat + SetStun: an enemy hit by a star, a fireball or a sliding shell is
 * knocked upside-down (state 2 with bit 5 set in the original, represented here by
 * state 2 + upside = 1).  Every defeated enemy pops up (Y -= 2, Y speed = -3) and is pushed
 * away from the player at 1 px/frame; in the original such enemies skip block collision
 * completely (EnemyToBGCollisionDet tests state bit 5) and simply fall through the floor
 * upside-down until they leave the bottom of the screen.  Paratroopas are demoted to
 * ordinary koopas first (ChkToStunEnemies). */
static void defeat_enemy(Game *g, Enemy *e, bool silent) {
    if (!e->active) return;
    if (e->type == EN_PIRANHA) {
        e->active = false; add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK);
        return;
    }
    if (e->type == EN_BOWSER || game_is_firebar(e->type) || e->type == EN_PODOBOO || e->type == EN_BOWSER_FIRE) return;
    /* SetStun: knocked away from the player (EnemyBGCXSpdData = +1.0 / -1.0 px per frame) */
    float away = ((e->x + (float)e->w * 0.5f) >= (g->p.x + 6.0f)) ? 1.0f : -1.0f;
    if (e->type == EN_BLOOBER || e->type == EN_CHEEP) {
        /* ShellOrBlockDefeat -> SetStun in a water area: Y_Speed = $ff (-1); the 24-px sprite
         * box stays (no shell change).  MoveDefeatedBloober / the defeated cheep branch then
         * only falls with MoveEnemySlowVert (see the state 2 branch of update_enemies). */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y -= 2.0f; e->vy = -1.0f; e->vx = 1.0f * away; e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK); /* Sfx_EnemySmack from ShellOrBlockDefeat */
        return;
    }
    if (e->type == EN_FLY_CHEEP) {
        /* ShellOrBlockDefeat -> ChkToStunEnemies -> SetStun on land: Y_Position -= 2 (low byte),
         * Y_Speed = $fd (-3), X_Speed = +/-$10 (EnemyBGCXSpdData, unused because the defeated
         * branch never moves horizontally) and MovingDir away from the player; ShellOrBlockDefeat
         * then sets state bit 5 (state $22), awards the default 200 points and plays
         * Sfx_EnemySmack.  The 8-bit gravity state (Y_MoveForce / YMF_Dummy) is kept and the
         * fish only falls with MoveJ_EnemyVertically (see the state 2 branch of update_enemies). */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y_pos = (e->y_pos - 2) & 0xff;
        e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
        e->y_speed = -3; e->vy = -3.0f;
        e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK); /* Sfx_EnemySmack from ShellOrBlockDefeat */
        return;
    }
    if (e->type == EN_LAKITU) {
        /* ShellOrBlockDefeat -> ChkToStunEnemies -> SetStun (Lakitu $11 >= $11): state $22,
         * Y_Position -= 2, Y_Speed = $fd (-3), MovingDir away, X_Speed +/-$10 (unused: the
         * defeated MoveLakitu branch jumps straight to MoveD_EnemyVertically), 200 points and
         * Sfx_EnemySmack.  Unlike a stomped Lakitu (which starts with Y_Speed 0), a star /
         * fireball defeat keeps the upward kick -3 before gravity force $3d takes over. */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y -= 2.0f; e->vy = -3.0f; e->vx = 0.0f; e->y_speed = 0; e->fly_xs = 0;
        e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK);
        return;
    }
    if (e->type == EN_SPINY) {
        /* ShellOrBlockDefeat -> SetStun: Y_Position -= 2, Y_Speed = $fd (-3), MovingDir and
         * X_Speed +/-$10 (EnemyBGCXSpdData, 1.0 px/frame) away from the player, state $22;
         * 200 points and smack.  The defeated spiny falls with force $3d / max 3 while drifting
         * horizontally (MoveDefeatedEnemy: MoveD_EnemyVertically + MoveEnemyHorizontally). */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y -= 2.0f; e->vy = -3.0f; e->vx = 1.0f * away;
        e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK);
        return;
    }
    if (e->type == EN_PARATROOPA || e->type == EN_PARATROOPA_JUMP) {
        e->type = EN_KOOPA_GREEN; e->flying = false; e->h = 24; /* ChkToStunEnemies demotion */
    }
    if (e->type == EN_HAMMER) {
        /* ShellOrBlockDefeat -> ChkToStunEnemies -> SetStun on land: state $22 (defeated bit +
         * low bits 2), Y -= 2, Y_Speed = $fd (-3), MovingDir away from the player and X_Speed =
         * EnemyBGCXSpdData (+/-$10 = 1.0 px/frame); GoombaPoints: Hammer Bro awards 1000 points
         * (control $06) and Sfx_EnemySmack.  MoveDefeatedEnemy (down force $3d, max 3 and
         * horizontal drift) takes over in the state 2 branch of update_enemies. */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y -= 2.0f; e->vy = -3.0f; e->vx = 1.0f * away; e->dir = (away > 0.0f) ? 1 : -1;
        e->hb_flags = 0; e->hb_jump_timer = 0; e->hb_throw_timer = 0; e->hb_jump_len = 0;
        add_score(g, 1000); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK);
        return;
    }
    if (e->type == EN_BULLET) {
        /* ShellOrBlockDefeat -> ChkToStunEnemies -> SetStun (identifier $33 >= $11): state $22
         * (defeated bit + low bits 2), Y -= 2 (low byte), Y_Speed = $fd (-3), MovingDir away
         * from the player and X_Speed = EnemyBGCXSpdData (+/-$10 = 1 px/frame); default
         * 200 points (control $02) and Sfx_EnemySmack.  BulletBillHandler ChkDSte then runs
         * MoveD_EnemyVertically + MoveEnemyHorizontally, so the bill drifts away and falls
         * (state 2 branch of update_enemies). */
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->y_pos = (e->y_pos - 2) & 0xff;
        e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
        e->vy = -3.0f; e->vx = 1.0f * away; e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 200); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK);
        return;
    }
    if (e->type == EN_GOOMBA) {
        e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
        e->vx = 1.0f * away; e->vy = -3.0f; e->y -= 2.0f; e->dir = (away > 0.0f) ? 1 : -1;
        add_score(g, 100); g->stat_enemies_killed++;
        if (!silent) sfx(g, SND_KICK); /* Sfx_EnemySmack from ShellOrBlockDefeat */
        return;
    }
    /* koopa / buzzy beetle (and demoted paratroopa): the 24 px walk box becomes the 14 px
     * shell box with the same bottom, then Y -= 2 and it is launched upwards */
    e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
    e->y += (float)(e->h - 14); e->w = 14; e->h = 14;
    e->y -= 2.0f;
    e->vx = 1.0f * away; e->vy = -3.0f; e->dir = (away > 0.0f) ? 1 : -1;
    add_score(g, 200); g->stat_enemies_killed++;
    if (!silent) sfx(g, SND_KICK); /* Sfx_EnemySmack from ShellOrBlockDefeat */
}

/* --- EnemiesCollision (enemy vs enemy) ---------------------------------------------------
 * The original runs this check for every normal enemy against the earlier enemy slots, only
 * on odd frames (FrameCounter & 1) and not in water areas, skipping piranha plants, Lakitu
 * and object IDs >= $15 (Bowser, power-ups).  On an overlap:
 *   - a sliding shell (state bit 7 set in the original, port state 4) knocks the other enemy
 *     out via ShellOrBlockDefeat (defeat_enemy: flips it upside-down, +points, smack sound);
 *     two sliding shells knock each other out;
 *   - two ordinary enemies - walking goomba/koopa/buzzy, a resting shell (state 3) or a
 *     squashed goomba - both turn around (EnemyTurnAround negates the horizontal speed and
 *     flips the moving direction).  Enemies whose original ID is >= $07 (the flying green
 *     paratroopa $10 is the only one here) keep their direction, but the other enemy of the
 *     pair still turns.
 * A per-pair latch (original Enemy_CollisionBits: bit j for the partner's slot) makes the
 * turn-around fire only once while the two bodies still overlap, so they do not flip back
 * on the next check before they have walked apart.  Enemies with the original state bit 5
 * (upside-down: defeated or stunned) are ignored. */
static bool enemy_in_pair(const Enemy *e) {
    if (!e->active) return false;
    if (game_is_firebar(e->type)) return false;
    switch (e->type) {
    case EN_PIRANHA: case EN_BOWSER: case EN_BOWSER_FIRE: case EN_LAKITU:
    case EN_PLATFORM: case EN_PLATFORM_V: case EN_BULLET:
        return false; /* EnemiesCollision skips piranha plants, Lakitu and IDs >= $15 (Bullet Bill) */
    default:
        return true;
    }
}

/* EnemyTurnAround (11682): the goomba ($06), green koopa ($00), red koopa ($03) and buzzy
 * beetle ($02) turn around (also as a resting shell or a squashed goomba); Spiny ($12) and
 * GreenParatroopaJump ($0e, EN_PARATROOPA_JUMP) are flipped too (RXSpd: negate X speed, invert
 * MovingDir); Lakitu, Hammer Bro, Piranha Plant, the red/flying paratroopas ($0f/$10) and every
 * other ID >= $07 are left alone. */
static bool enemy_turns_around(const Enemy *e) {
    return e->type == EN_GOOMBA || e->type == EN_KOOPA_GREEN || e->type == EN_KOOPA_RED ||
           e->type == EN_BUZZY || e->type == EN_SPINY || e->type == EN_PARATROOPA_JUMP;
}

static void enemy_turn_around(Enemy *e) {
    if (!enemy_turns_around(e)) return;
    e->vx = -e->vx;
    e->dir = -e->dir;
}

static void enemy_vs_enemies(Game *g, int i) {
    Enemy *e = &g->enemies[i];
    if ((g->tick & 1) == 0) return;                        /* odd FrameCounter only */
    if (g->lvl && g->lvl->area_type == 0) return;          /* water areas skip the check */
    if (!enemy_in_pair(e) || e->upside) return;
    for (int j = 0; j < i; j++) {
        Enemy *o = &g->enemies[j];
        uint32_t bit = (uint32_t)1u << j;
        if (!enemy_in_pair(o) || o->upside) continue;
        bool overlap = e->x + (float)e->w > o->x && e->x < o->x + (float)o->w &&
                       e->y + (float)e->h > o->y && e->y < o->y + (float)o->h;
        if (!overlap) { e->collide_bits &= ~bit; continue; }
        bool e_shell = (e->state == 4); /* sliding shell */
        bool o_shell = (o->state == 4);
        if (e_shell || o_shell) {
            /* ProcEnemyCollisions / ShellCollisions */
            if (e_shell && o_shell) {
                defeat_enemy(g, e, false);
                defeat_enemy(g, o, true); /* one smack sound: ShellOrBlockDefeat runs twice */
                return;                   /* e was knocked out */
            }
            if (e_shell) {
                defeat_enemy(g, o, false);
                continue;
            }
            defeat_enemy(g, e, false);
            return;                       /* e was knocked out */
        }
        if (e->collide_bits & bit) continue; /* contact already handled while still overlapping */
        e->collide_bits |= bit;
        enemy_turn_around(o);
        enemy_turn_around(e);
    }
}

/* ---------------------------------------------------------------- Bowser (1-4)
 * InitBowser / BowserControl (10151) / BowserGfxHandler (10264):
 *   - the front object (Enemy_X_Position/Y_Position) has a 16x19 bounding box (BoundBoxCtrl
 *     $0a: 0,2,16,21); the rear half is placed 16 px behind (-16 facing right, +16 facing
 *     left) and 8 px lower (its own box at rear X, Y+8);
 *   - every 16th frame the moving direction resets to 2 (facing left); while the jump frame
 *     timer is running and the player is to the right of Bowser he turns right and moves at
 *     speed 2 (unless his screen-local X >= $c8);
 *   - every 4th frame Bowser steps by his signed speed byte around the data X within a
 *     random range PRandomRange[rand&3] = $21/$41/$11/$31 (when the direction is not "right",
 *     the speed becomes -1 on the right side of the origin and +1 on the left once the
 *     distance reaches that range);
 *   - when the jump frame timer expires (0) gravity (down force $0f, max speed 2) pulls him
 *     down; as soon as his Y is at least $80 a new random timer ($11..$41) is set; when the
 *     timer reaches 1 he hops (Y-1, Y_Speed -2).  The timer keeps counting down every frame,
 *     so gravity only runs while it is 0 - Bowser appears to hover and hop in place;
 *   - the fire breath timer counts down every frame: at 0 it is reloaded with $20 and the
 *     mouth bit (body controls bit 7) is toggled; when the mouth closes (bit clears) the
 *     flame timer is loaded from FlameTimerData and a Bowser flame object spawns from the
 *     mouth: X = Bowser X - 14, Y = Bowser Y + 8, drifting toward FlameYPosData[rand&3]
 *     ($90/$80/$70/$90) by 1 px/frame; the flame then travels left 1 px/frame + 0x40/256
 *     fractional (ProcBowserFlame 10324), drawn as three 8x8 tiles $51,$52,$53. */
static const int BOWSER_PRANGE[4] = { 0x21, 0x41, 0x11, 0x31 };      /* PRandomRange */
static const int BOWSER_FLAME_T[8] = { 0xbf, 0x40, 0xbf, 0xbf, 0xbf, 0x40, 0x40, 0xbf }; /* FlameTimerData */
static const int BOWSER_FLAME_Y[4] = { 0x90, 0x80, 0x70, 0x90 };    /* FlameYPosData */

static float bowser_rear_x(const Enemy *e) {
    return e->x + ((e->dir >= 0) ? -16.0f : 16.0f);
}

static void bowser_impose_gravity(Enemy *e) {
    /* ImposeGravity (7704) with downward force $0f and max speed 2 (MoveEnemySlowVert). */
    int s = e->bow_dummy + e->bow_force;
    e->bow_dummy = s & 0xff;
    int carry = (s >> 8) & 1;
    int ys8 = ((int)e->vy) & 0xff;
    int ys_s = (ys8 >= 0x80) ? ys8 - 256 : ys8;
    e->y = (float)((int)floorf(e->y) + ys_s + carry);
    int mf2 = e->bow_force + 0x0f;
    e->bow_force = mf2 & 0xff;
    ys8 = (ys8 + ((mf2 >> 8) & 1)) & 0xff;
    if (ys8 < 0x80 && ys8 >= 2 && e->bow_force >= 0x80) { ys8 = 2; e->bow_force = 0; }
    e->vy = (float)((ys8 >= 0x80) ? ys8 - 256 : ys8);
}

/* SpawnFromMouth (8590): a flame fired by Bowser himself: X = Bowser X - 14, Y = Bowser Y + 8,
 * target row FlameYPosData[random&3], vertical drift one pixel per frame toward the target
 * (FlameYMFAdderData $ff/$01).  The global BowserFlameTimerCtrl is not touched here; it was
 * already advanced by SetFlameTimer in the caller (SpawnFBr or InitBowserFlame). */
static void spawn_bowser_flame(Game *g, const Enemy *b) {
    Enemy *f = new_enemy(g);
    if (!f) return;
    int ty = BOWSER_FLAME_Y[rnd(g) & 3];
    f->type = EN_BOWSER_FIRE; f->w = 24; f->h = 8;   /* 3 tiles wide, 8 px tall */
    f->x = b->x - 14.0f; f->y = b->y + 8.0f;
    f->base_x = f->x; f->base_y = (float)ty;
    f->dir = (ty >= (int)f->y) ? 1 : -1;              /* FlameYMFAdderData: $ff / $01 */
    f->anim = 0;                                      /* X_MoveForce */
    f->vx = 0; f->vy = 0; f->timer = 0; f->state = 0; f->pal = 2; f->fireproof = true;
    sfx(g, SND_BOWSER_FIRE);
}

/* InitBowserFlame (8554-8624), no Bowser in the enemy slots (PutAtRightExtent 8579): place a
 * flame 32 px beyond the right screen edge (ScreenRight_X_Pos + $20 with page carry, where
 * ScreenRight = ScreenLeft + 255).  SetFlameTimer advanced BowserFlameTimerCtrl and picked
 * FlameTimerData[old ctrl]; FrenzyEnemyTimer = value + $20 (-$10 in SecondaryHardMode).
 * In 1-4 the enemy stream record $88 $95 (id $15, x=1664) invokes this at camera X = 1362,
 * hundreds of frames before Bowser himself is reached, producing both the flame and the
 * Sfx_BowserFlame noise. */
static void spawn_bowser_flame_at_right(Game *g) {
    int ctrl = g->bowser_flame_ctrl & 7;
    g->bowser_flame_ctrl = (ctrl + 1) & 7;
    g->frenzy_timer = BOWSER_FLAME_T[ctrl] + 0x20 - (secondary_hard_mode(g) ? 0x10 : 0);
    int ty = BOWSER_FLAME_Y[rnd(g) & 3];              /* PseudoRandomBitReg & 3 -> FlameYPosData */
    Enemy *f = new_enemy(g);
    if (!f) return;
    f->type = EN_BOWSER_FIRE; f->w = 24; f->h = 8;
    f->x = (float)((int)floorf(g->cam_x) + 255 + 0x20);
    f->y = (float)ty;
    f->base_x = f->x; f->base_y = (float)ty;
    f->dir = 0; f->anim = 0; f->vx = 0; f->vy = 0; f->timer = 0; f->state = 0;
    f->pal = 2; f->fireproof = true;
    sfx(g, SND_BOWSER_FIRE);
}

/* InitEnemyFrenzy -> InitBowserFlame (8814-8815, 8554): called when a $15 frenzy record of
 * the enemy stream reaches the right boundary.  Leaves immediately while FrenzyEnemyTimer is
 * running; with Bowser already on the field it spawns from the mouth (SpawnFromMouth 8590),
 * otherwise from the right screen edge (see above). */
static void init_bowser_flame_frenzy(Game *g) {
    if (g->frenzy_timer != 0) return;                 /* FlmEx */
    Enemy *bow = NULL;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        if (e->active && e->type == EN_BOWSER && e->state == 0) { bow = e; break; }
    }
    if (bow) { spawn_bowser_flame(g, bow); return; }
    spawn_bowser_flame_at_right(g);
}

/* SpawnHammerObj (6873): defined with the Hammer Bro helpers below. */
static bool spawn_hammer_obj(Game *g, int owner_idx);

static void update_bowser(Game *g, int idx, Enemy *e) {
    if (e->state != 0) return; /* defeated: the generic flipped-enemy fall handles it */
    /* ChkMouth / FeetTmr / ResetMDr */
    if ((e->bow_body & 0x80) == 0) {
        e->bow_feet--;
        if (e->bow_feet <= 0) { e->bow_feet = 0x20; e->bow_body ^= 0x01; }
        if ((g->tick & 0x0f) == 0) e->dir = -1; /* Enemy_MovingDir = 2 (left) */
    }
    bool skip_move = false;
    if (e->timer > 0) {
        int ex16 = (int)floorf(e->x);
        int px16 = (int)floorf(g->p.x) - 2; /* original Player_X_Position */
        if (ex16 < px16) {
            e->dir = 1; e->bow_speed = 2; e->timer = 0x20; e->bow_fire = 0x20;
            if ((ex16 & 0xff) >= 0xc8) skip_move = true;
        }
    }
    if (!skip_move && (g->tick & 3) == 0) {
        int full = (int)floorf(e->x);
        int low = full & 0xff;
        if (low == (e->bow_orig_x & 0xff)) e->bow_range = BOWSER_PRANGE[rnd(g) & 3];
        int nlow = (low + e->bow_speed) & 0xff; /* 8-bit Enemy_X_Position update */
        e->x = (float)((full & ~0xff) | nlow);
        if (e->dir < 0) {
            int orig = e->bow_orig_x & 0xff;
            int diff = (nlow >= orig) ? (nlow - orig) : (orig - nlow);
            int nspeed = (nlow >= orig) ? -1 : 1;
            if (diff >= e->bow_range) e->bow_speed = nspeed;
        }
    }
    /* HammerChk (10215) / MakeBJump (10234) / SetHmrTmr (10225): while EnemyFrameTimer is
     * expired Bowser falls (MoveEnemySlowVert) and, from world 6 on (WorldNumber >= World6),
     * tries to spawn a hammer on every fourth FrameCounter frame (SpawnHammerObj): it appears
     * above his head at X+2 / Y-10 (misc object, 14-frame wind-up, then flies off horizontally
     * at 1 px/frame in his moving direction, ProcHammerObj).  Then, once Y >= $80, a new
     * random timer from PRandomRange is set; at value 1 he hops (Y -= 1, InitVStf, Y_Speed =
     * -2). */
    if (e->timer == 0) {
        bowser_impose_gravity(e);
        if (g->world >= 6 && (g->tick & 3) == 0) (void)spawn_hammer_obj(g, idx);
        if ((int)floorf(e->y) >= 0x80) e->timer = BOWSER_PRANGE[rnd(g) & 3];
    } else if (e->timer == 1) {
        e->y -= 1.0f;
        e->vy = 0; e->bow_force = 0; /* InitVStf */
        e->vy = -2;
    }
    /* ChkFireB / SpawnFBr (10245-10260): World < 6 breathes fire, worlds 6-7 do not, world 8
     * does.  When the mouth closes, SetFlameTimer advances the global BowserFlameTimerCtrl and
     * picks FlameTimerData[old]; SecondaryHardMode shortens the next breath timer by $10. */
    if ((g->world < 6 || g->world >= 8) && e->bow_fire <= 0) {
        e->bow_fire = 0x20;
        e->bow_body ^= 0x80;
        if ((e->bow_body & 0x80) == 0) {
            int ctrl = g->bowser_flame_ctrl & 7;
            g->bowser_flame_ctrl = (ctrl + 1) & 7;
            e->bow_fire = BOWSER_FLAME_T[ctrl] - (secondary_hard_mode(g) ? 0x10 : 0);
            spawn_bowser_flame(g, e);
        }
    }
    /* frame timers decrement once per frame (DecTimers: $078a EnemyFrameTimer, $0790 flame) */
    if (e->timer > 0) e->timer--;
    if (e->bow_fire > 0) e->bow_fire--;
}

/* HurtBowser (11142-11162): the fifth fireball defeats Bowser.  BowserIdentities (11120) is
 * indexed by WorldNumber (0-based): Goomba, Green Koopa, Buzzy Beetle, Spiny, Lakitu,
 * Bloober, Hammer Bro and, in world 8, Bowser himself -- the real dragon dies there.
 * The replacement enemy keeps the slot, gets Y_Speed = -2 (InitVStf cleared X_Speed/Y_MoveForce),
 * the defeated state (d5 set; $23 in worlds 1-3, i.e. low bits 3, so the koopa/buzzy are shown
 * as upside-down shells, $20 otherwise), the BowserFall sound, 5000 points and the EnemySmack
 * sound, then falls off the screen with gravity. */
static void bowser_fire_defeat(Game *g, Enemy *e) {
    static const uint8_t IDENT[8] = { EN_GOOMBA, EN_KOOPA_GREEN, EN_BUZZY, EN_SPINY,
                                      EN_LAKITU, EN_BLOOBER, EN_HAMMER, EN_BOWSER };
    int w = g->world < 1 ? 1 : (g->world > 8 ? 8 : g->world);
    float old_top = e->y; /* top of the 24-px front sprite */
    /* InitVStf clears Y_Speed and Y_MoveForce (YMF_Dummy is left alone), then Y_Speed = $fe */
    e->vx = 0.0f; e->vy = -2.0f; e->bow_force = 0; e->bow_speed = 0;
    e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0; e->touch = 0;
    if (w < 8) {
        e->type = IDENT[w - 1];
        switch (e->type) {
        case EN_KOOPA_GREEN: e->w = 14; e->h = 14; e->y = old_top + 10.0f; break; /* upside-down shell */
        case EN_BUZZY:       e->w = 14; e->h = 14; e->y = old_top + 9.0f;  break;
        default:             e->w = 14; e->h = 16; e->y = old_top + 8.0f;  break;
        }
        e->pal = 1;
    }
    add_score(g, 5000);
    g->stat_enemies_killed++;
    sfx(g, SND_BOWSER_FALL);
}

/* ------------------------------------------------------------------ water enemies
 * Bloober (InitBloober 8206 / MoveBloober 9468 / ProcSwimmingB 9520):
 *   - every frame PseudoRandomBitReg+1 & BlooberBitmasks[SecondaryHardMode] ({$3f, $03}) is
 *     tested; when it is 0 the moving direction changes: odd enemy slots copy the player's
 *     moving direction, even slots turn towards the player (left when the bloober is at or to
 *     the right of it);
 *   - ProcSwimmingB: with counter bit 1 clear, every 8th frame the move force / speed steps:
 *     counter bit 0 clear: force++ (up to 2, then counter++), set: SlowSwim force-- (at 0:
 *     counter++ and EnemyIntervalTimer = 2 interval units = 42 frames);
 *   - with counter bit 1 set (deflated): while EnemyIntervalTimer != 0, or while the bloober's
 *     Y + 16 is above the player's Y_Position, it floats down 1 px on every other frame;
 *     otherwise the counter resets to 0 and the bloober swims up again;
 *   - BlooberSwim: Y_Position -= Enemy_Y_MoveForce (skipped when the result is < $20) and
 *     X_Position +/- BlooperMoveSpeed (1 or 2 px/frame) along Enemy_MovingDir.
 *   - NO background collision: EnemyToBGCollisionDet (12401) skips every identifier >= $07
 *     (CInvu: `cpy #$07; bcs ExEBGChk`) except Spiny and PowerUpObject, and Bloober is $07,
 *     so the original Bloober ignores terrain completely: it swims straight through the
 *     coral/seaweed columns and the sea floor (verified frame by frame in FCEUX on 2-2: a
 *     bloober crossing column 11 at Y=153..166 neither turns nor lands).  For the same
 *     reason Enemy_State stays 0 for its whole life (CheckForBloober's deflated-frame test
 *     uses state 0), and the only vertical limits are the $20 clamp in BlooberSwim and the
 *     ChkNearPlayer sink condition above (Y + 16 vs Player_Y_Position, `adc #$10` carry
 *     ignored).  Defeated bloobers (state bit 5 = port state 2 + upside) fall with
 *     MoveDefeatedBloober -> MoveEnemySlowVert.
 * Swimming Cheep Cheep (InitCheepCheep 8243 / MoveSwimmingCheepCheep 9595):
 *   - X_MoveForce -= SwimCCXMoveData[id - $0a] ($40 for $0a = 0.25 px/frame, $80 for $0b =
 *     0.5 px/frame); X_Position -= borrow -> the fish swims left until it leaves the screen;
 *   - only slots 2..5 move vertically (slots 0 and 1 stay at their Y): with CheepCheepMoveMFlag
 *     below $10 the fish rises, otherwise it sinks; YMF_Dummy is stepped by $20 (1 px per 8
 *     frames); once |Y - CheepCheepOrigYPos| reaches $0f the movement flag is flipped ($00 when
 *     the fish is at/below its origin, $10 when above). */
static void update_bloober(Game *g, int slot, Enemy *e) {
    unsigned r = (unsigned)rnd(g) & 0xffu;
    int mask = secondary_hard_mode(g) ? 0x03 : 0x3f;
    if ((r & (unsigned)mask) == 0) {
        if (slot & 1) {
            /* odd slots copy Player_MovingDir ($45): 1 right, 2 left; the 0 at the water
             * start is stored into Enemy_MovingDir too, which BlooberSwim decodes as left
             * (dey; bne LeftSwim). */
            e->dir = (g->p.moving_dir == 1) ? 1 : -1;
        } else {
            float px = g->p.x - 2.0f; /* original Player_X_Position */
            e->dir = (e->x >= px) ? -1 : 1;
        }
    }
    /* ProcSwimmingB */
    if ((e->blo_counter & 2) == 0) {
        if ((g->tick & 7) == 0) {
            if ((e->blo_counter & 1) == 0) {
                e->y_force = (e->y_force + 1) & 0xff;
                e->blo_speed = e->y_force;
                if (e->blo_speed == 2) e->blo_counter++;
            } else {
                e->y_force = (e->y_force - 1) & 0xff;
                e->blo_speed = e->y_force;
                if (e->blo_speed == 0) { e->blo_counter++; e->timer = 2; }
            }
        }
    } else {
        bool floatdown = false;
        if (e->timer != 0) floatdown = true;
        else if ((int)floorf(e->y) + 0x10 < player_y_pos(g)) floatdown = true;
        else e->blo_counter = 0;
        if (floatdown && (g->tick & 1) == 0) e->y += 1.0f; /* every other frame */
    }
    /* BlooberSwim */
    int ny = (int)floorf(e->y) - e->y_force;
    if (ny >= 0x20) e->y = (float)ny;
    if (e->dir > 0) e->x += (float)e->blo_speed;
    else e->x -= (float)e->blo_speed;
}

static void update_cheep(Game *g, int slot, Enemy *e) {
    (void)g;
    /* MoveSwimmingCheepCheep */
    int data = (e->cheep_id == 0x0b) ? 0x80 : 0x40;
    int s = e->anim - data; /* Enemy_X_MoveForce -= SwimCCXMoveData[id - $0a] */
    int borrow = (s < 0) ? 1 : 0;
    e->anim = s & 0xff;
    if (borrow) e->x -= 1.0f;
    if (slot < 2) return; /* slots 0/1: horizontal movement only */
    if (e->cheep_flag < 0x10) {
        int d = e->y_dummy - 0x20;
        int b = (d < 0) ? 1 : 0;
        e->y_dummy = d & 0xff;
        e->y = (float)((int)floorf(e->y) - b);
    } else {
        int d = e->y_dummy + 0x20;
        int c = (d >> 8) & 1;
        e->y_dummy = d & 0xff;
        e->y += (float)c;
    }
    /* ChkSwimYPos */
    int diff = (int)floorf(e->y) - e->cheep_orig_y;
    int flag = 0;
    if (diff < 0) { flag = 0x10; diff = -diff; }
    if (diff >= 0x0f) e->cheep_flag = flag;
}

/* ------------------------------------------------------------------ flying Cheep Cheep
 * InitFlyingCheepCheep (8419) + MoveFlyingCheepCheep (9922): the $14 AreaFrenzy of 2-3, 7-3
 * and 8-4.  For the whole flight the vertical state is the original 8-bit fixed point
 * (Enemy_Y_HighPos/Y_Position, Y_Speed, Y_MoveForce, YMF_Dummy); every tick:
 *   1. MoveEnemyHorizontally with Enemy_X_Speed = 4.4 fixed point (high nibble signed whole
 *      px/frame, low nibble 1/16 px) -> e->x advances by signed(fly_xs) / 16 px;
 *   2. SetXMoveAmt(force $0d, max 5) = ImposeGravity: dummy += Y_MoveForce (+carry to Y),
 *      Y += Y_Speed (+sign/carry to Y_HighPos), Y_MoveForce += $0d (+carry to Y_Speed),
 *      clamp to Y_Speed = 5 with Y_MoveForce = 0 when Y_Speed >= 5 and Y_MoveForce >= $80;
 *   3. the PRandomSubtracter tweak: with y = Y_MoveForce >> 4 compare the low byte of
 *      Y_Position with PRandomSubtracter[y]; when |diff| < 8 add $10 to Y_MoveForce.  The
 *      table is indexed 0..15 although only 5 bytes belong to it, so the original reads on
 *      into FlyCCBPriority and the first bytes of MoveFlyingCheepCheep ($ced5 in the ROM):
 *      those 16 bytes are reproduced verbatim below.
 * A fish never turns around: it is spawned below the screen (Y_HighPos 1, Y_Position $f8) with
 * Y_Speed $fb (-5), flies up in a fixed high arc (apex Y_Position 17 around frame 88..95) and
 * falls back through the bottom (Y_HighPos 2).  OffscreenBoundsCheck exempts FlyingCheepCheep
 * from the usual left/right erase, so the fish is only removed when Y_HighPos reaches 2 (the
 * erase runs at the top of the enemy loop, one frame after the move that made it 2, like the
 * original's EnemyGfxHandler offscreen check).  Defeated fish (state bit 5 set: stomped or hit
 * by fire/star) fall straight down with MoveJ_EnemyVertically (force $1c, max 3; see the
 * state 2 branch of update_enemies). */
static const uint8_t FLY_CC_XPOS[16] = {
    0x80, 0x30, 0x40, 0x80, 0x30, 0x50, 0x50, 0x70,
    0x20, 0x40, 0x80, 0xa0, 0x70, 0x40, 0x90, 0x68
};
static const uint8_t FLY_CC_XSPD[12] = {
    0x0e, 0x05, 0x06, 0x0e, 0x1c, 0x20, 0x10, 0x0c, 0x1e, 0x22, 0x18, 0x14
};
static const uint8_t FLY_CC_TIMER[4] = { 0x10, 0x60, 0x20, 0x48 };
static const uint8_t FLY_CC_RANDOM[16] = {
    0xf8, 0xa0, 0x70, 0xbd, 0x00, 0x20, 0x20, 0x20,
    0x00, 0x00, 0xb5, 0x1e, 0x29, 0x20, 0xf0, 0x08
};

/* ImposeGravity (7704) for the flying cheep: force = downward force (1/256 px/frame^2),
 * maxspd = vertical speed cap.  Y_Speed is kept signed; Y_Position / Y_HighPos are 8-bit like
 * the original (true screen Y = (Y_HighPos - 1) * 256 + Y_Position). */
static void fly_cheep_gravity(Enemy *e, int force, int maxspd) {
    int s = e->y_dummy + e->y_force;
    e->y_dummy = s & 0xff;
    int carry = (s >> 8) & 1;
    int ys = e->y_speed;
    int u = (ys & 0xff) + e->y_pos + carry;
    e->y_pos = u & 0xff;
    e->y_high += (ys < 0 ? -1 : 0) + (u >> 8);
    int f = e->y_force + force;
    e->y_force = f & 0xff;
    int ns = (ys + ((f >> 8) & 1)) & 0xff;
    int sns = (ns >= 0x80) ? ns - 256 : ns; /* cmp $02 is a signed compare */
    if (sns >= maxspd && e->y_force >= 0x80) { ns = maxspd & 0xff; e->y_force = 0; }
    e->y_speed = (ns >= 0x80) ? ns - 256 : ns;
    e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
}

static void update_fly_cheep(Enemy *e) {
    /* MoveEnemyHorizontally (7530 / 7541): signed 4.4 fixed point Enemy_X_Speed */
    e->vx = (float)((int)(int8_t)(e->fly_xs & 0xff)) / 16.0f;
    e->x += e->vx;
    /* FlyCC: ldy #$0d, lda #$05, jsr SetXMoveAmt */
    fly_cheep_gravity(e, 0x0d, 5);
    /* PRandomSubtracter tweak (9933-9959) */
    int idx = (e->y_force >> 4) & 0x0f;
    int diff = (e->y_pos - FLY_CC_RANDOM[idx]) & 0xff;
    int adiff = (diff >= 0x80) ? (256 - diff) : diff;
    if (adiff < 8) e->y_force = (e->y_force + 0x10) & 0xff;
    /* FlyCCBPriority -> Enemy_SprAttrib is dead code in the original: RunNormalEnemies clears
     * SprAttrib at the top of every frame, so the value is never drawn. */
}

/* InitFlyingCheepCheep (8419): called from the $14 frenzy buffer while FrenzyEnemyTimer is 0.
 * The timer is reloaded from FlyCCTimerData[PseudoRandomBitReg+1 & 3] before the slot check,
 * so it also reloads when all slots 0..2 (0..3 with SecondaryHardMode) are busy.  The fish
 * spawns below the screen at Player_X_Position +/- FlyCCXPositionData[...] with Y_Position
 * $f8 / Y_HighPos 1, Y_Speed $fb and X_Speed = FlyCCXSpeedData[speed index]: the index is a
 * base 0 (standing player) / 4 (slow rightward walk, Player_X_Speed < $19) / 8 (run or any
 * leftward speed, which compares >= $19 unsigned) plus two LFSR bits.  A standing player
 * flips the fish to the left (two's-complement negated speed, MovingDir 2) when bit 1 of the
 * position seed is set; a moving player always gets a rightward fish. */
static void spawn_fly_cheep_frenzy(Game *g) {
    if (g->frenzy_timer != 0) return;
    unsigned r1 = (unsigned)rnd(g);            /* PseudoRandomBitReg+1 */
    int tsel = (int)((r1 >> 8) & 3u);
    g->frenzy_timer = FLY_CC_TIMER[tsel];
    int maxslot = secondary_hard_mode(g) ? 4 : 3;
    int slot = -1;
    for (int i = 0; i < maxslot; i++) if (!g->enemies[i].active) { slot = i; break; }
    if (slot < 0) return;
    unsigned r0 = (unsigned)rnd(g);            /* PseudoRandomBitReg */
    unsigned r2 = (unsigned)rnd(g);            /* PseudoRandomBitReg+2 */
    float pvx = g->p.vx;
    int add = 0;
    if (pvx != 0.0f) add = (pvx < 0.0f || pvx >= 25.0f / 16.0f - 0.001f) ? 8 : 4;
    int sidx = add + (int)(r0 & 3u);           /* Y register at D2XPos1 when the player moves */
    int speed = FLY_CC_XSPD[sidx];
    int dir = 1;
    int s00 = sidx;                            /* $00 seed used for position / direction */
    if (tsel != 0) s00 = (int)(r2 & 0x0fu);    /* lda PR+1,x; and #3; beq RSeed */
    int yoff = (pvx == 0.0f) ? s00 : sidx;
    if (pvx == 0.0f && (s00 & 2)) { speed = (256 - speed) & 0xff; dir = 2; }
    int off = FLY_CC_XPOS[yoff & 0x0f];
    int ppx = (int)floorf(g->p.x) - 2;         /* original Player_X_Position (world low byte) */
    int wx = (yoff & 2) ? (ppx + off) : (ppx - off);
    Enemy *e = &g->enemies[slot];
    memset(e, 0, sizeof(*e));
    e->active = true;
    e->type = EN_FLY_CHEEP;
    e->w = 16; e->h = 24; e->pal = 2;          /* EnemyAttributeData[$14] = 2 (red) */
    e->x = (float)wx;
    e->fly_xs = speed;
    e->dir = (dir == 1) ? 1 : -1;
    e->vx = (float)((int)(int8_t)(speed & 0xff)) / 16.0f;
    e->y_high = 1; e->y_pos = 0xf8; e->y_speed = -5; e->y_force = 0; e->y_dummy = 0;
    e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
    e->state = 0; e->timer = 0;
}

/* ------------------------------------------------------------------ Lakitu and Spiny
 * Lakitu (InitLakitu 8254 / MoveLakitu 9968 / PlayerLakituDiff 10002) appears in the stream
 * records of 4-1 (x = 480, 1792, 3088), 6-1 (512, 1792) and 8-2 (336), chasing the player in
 * the cloud and dropping Spiny eggs every 128 frames (FrenzyEnemyTimer = $80) through
 * LakituAndSpinyHandler (8275) / CreateSpiny (8310).  A live Lakitu keeps EnemyFrenzyBuffer
 * set to Spiny ($12) every frame; new stream Lakitus are erased while the buffer is non-zero
 * (InitLakitu -> KillLakitu).  The AreaFrenzy stop object at the end of the chase (4-1 col 222
 * -> camera 3200, 6-1 col 184 -> 2592, 8-2 col 62 -> 640) sets every Lakitu to state 1, in
 * which MoveLakitu flies it left at 1 px/frame and clears the buffer for good.
 * Stomping a Lakitu (EnemyStomped -> EnemyStompedPts, 800 points, state $20) drops it straight
 * down; the handler then counts seven 128-frame timer expiries (LakituReappearTimer, ~15 s)
 * after the cloud is gone before a new Lakitu is created at ScreenRight + $20, Y = $20.
 * Spiny ($12): egg state 5 (Y_Speed -3, gravity $20 max 3, no horizontal speed) falls from
 * 8 px below the Lakitu, lands on the block under its bottom middle (Y = (Y & $f0) | 8) and
 * becomes a walking Spiny (state 0, X_Speed $08 = 0.5 px/frame, direction toward the player
 * unless FrameCounter & 7 == 0).  Spiny and its egg hurt on any contact (never stompable:
 * EnemyStomped -> Spiny -> InjurePlayer); fireballs and the star knock them out (SetStun,
 * 200 points) and they fall with force $3d / max 3 while drifting away at +/-1 px/frame. */
static void spiny_land_direction(Game *g, Enemy *e) {
    /* ProcEnemyDirection (12533-12553) for Spiny: default MovingDir 1 / X_Speed $08; unless
     * FrameCounter & 7 == 0, compare with the player (PlayerEnemyDiff): a Spiny at or to the
     * right of Player_X_Position turns around to the left (ChkForBump_HammerBroJ -> RXSpd). */
    e->dir = 1; e->vx = 0.5f; e->fly_xs = 0x08;
    if ((g->tick & 7) == 0) return;
    int ex = (int)floorf(e->x);
    int px = (int)floorf(g->p.x) - 2; /* original Player_X_Position */
    if (ex >= px) { e->dir = -1; e->vx = -0.5f; e->fly_xs = 0xf8; }
}

/* Spiny egg (CreateSpiny state 5 -> MoveNormalEnemy FallE -> MoveD_EnemyVertically): force $20
 * with max speed 3 through the same 8-bit ImposeGravity as the flying cheep; X_Speed = 0, so
 * the egg only moves vertically (starting at Y_Speed $fd = -3 it pops up above the Lakitu and
 * then falls).  ChkUnderEnemy probes (X + 8, Y + 24), the bottom middle of the 24-px sprite;
 * when falling onto a solid block, Landing snaps Y_Position to (Y & $f0) | 8, clears the
 * speeds and switches to the walking Spiny state 0.  Y_HighPos 2 (below the screen, e.g. an
 * egg dropped into a pit) erases the egg. */
static void update_spiny_egg(Game *g, Enemy *e) {
    fly_cheep_gravity(e, 0x20, 3);
    if (e->y_speed >= 0 && solid_px(g, e->x + 8.0f, e->y + 24.0f)) {
        int Y = (((int)floorf(e->y)) & 0xf0) | 8;
        e->y_pos = Y & 0xff; e->y_high = 1; e->y = (float)Y;
        e->y_speed = 0; e->y_force = 0; e->vy = 0.0f; e->on_ground = 1;
        e->state = 0;
        spiny_land_direction(g, e);
        return;
    }
    if (e->y_high >= 2) e->active = false;
}

/* MoveLakitu (9968) + PlayerLakituDiff (10002).  LakituMoveSpeed is e->fly_xs (signed 4.4
 * fixed-point byte) and LakituMoveDirection is e->y_speed (0 = left, 1 = right).
 *   - state 0: EnemyFrenzyBuffer = Spiny ($12) every frame.  PlayerLakituDiff computes the
 *     8-bit horizontal difference |EnemyX - PlayerX| (capped at $3c = 60 px, units = (d & $3c)
 *     >> 2), picks a LakituDiffAdj base ($15 standing, $30 moving with scrolling, $40 running
 *     or fast scrolling, only while moving right) and tries to set speed = base - (units + 1).
 *     If Lakitu is farther than 60 px on the far side of its desired direction, it switches to
 *     the right at once when it was moving left, but decelerates by 1/16 px per frame (still
 *     drifting right) when it was moving right until the speed is 0.  The desired direction is
 *     right when Lakitu is left of Player_X_Position, left otherwise (PlayerLakituDiff's
 *     `bpl` treats enemy == player as "to the right" -> left).  X moves by signed speed / 16.
 *   - state 1 (EndFrenzy after Stop_Frenzy): buffer = 0, direction left, speed $10 negated
 *     -> flies left at 1 px/frame until OffscreenBoundsCheck erases it.
 *   - state 2 (defeated): handled in the state 2 branch of update_enemies (falls straight). */
static void update_lakitu(Game *g, Enemy *e) {
    if (e->state == 0) {
        g->frenzy_buf = 18; /* lda #Spiny; sta EnemyFrenzyBuffer (Fr12S) */
        int movdir = e->y_speed & 1;
        int ex = (int)floorf(e->x);
        int px = (int)floorf(g->p.x) - 2; /* original Player_X_Position */
        int low = (ex - px) & 0xff;
        int left_of_player = (ex < px);
        int desired = left_of_player ? 1 : 0;
        int diff = left_of_player ? ((0x100 - low) & 0xff) : low;
        if (diff >= 0x3c) {
            diff = 0x3c;
            if (desired != movdir) {
                if (movdir == 0) {
                    movdir = desired; e->y_speed = movdir; /* SetLMovD: turn right at once */
                } else {
                    /* dec LakituMoveSpeed; nonzero -> ExMoveLak with that speed (still right) */
                    int dec = ((e->fly_xs & 0xff) - 1) & 0xff;
                    e->fly_xs = dec;
                    if (dec != 0) {
                        e->vx = (float)((int)(int8_t)dec) / 16.0f;
                        e->dir = 1;
                        e->x += e->vx;
                        return;
                    }
                    movdir = desired; e->y_speed = movdir; /* speed 0 -> SetLMovD */
                }
            }
        }
        /* ChkPSpeed: units of 4 px; y = 0 standing, 1 moving with scroll, 2 running + fast */
        int units = (diff & 0x3c) >> 2;
        int y = 0;
        int pxs = (int)lroundf(g->p.vx * 16.0f); /* Player_X_Speed in 1/16 px per frame */
        if (pxs != 0 && g->scroll_amount != 0) {
            y = 1;
            if ((pxs & 0xff) >= 0x19 && g->scroll_amount >= 2) y = 2;
        }
        /* ChkSpinyO is skipped for Lakitu; ChkEmySpd: Enemy_Y_Speed != 0 keeps y, else y = 0 */
        if (e->y_speed == 0) y = 0;
        int base = (y == 0) ? 0x15 : (y == 1 ? 0x30 : 0x40);
        int sp = base - (units + 1); /* SubDifAdj: base - ($00 + 1) */
        int dir = e->y_speed & 1;
        int spd = sp;
        if (!dir) spd = (256 - sp) & 0xff;
        e->fly_xs = spd; /* SetLSpd: LakituMoveSpeed (negative while moving left) */
        e->vx = (float)((int)(int8_t)spd) / 16.0f;
        e->dir = dir ? 1 : -1; /* SetLMov */
        e->x += e->vx;         /* MoveEnemyHorizontally */
        return;
    }
    if (e->state == 2) return; /* defeated: see the state 2 branch of update_enemies */
    /* state 1: EndFrenzy retreat */
    g->frenzy_buf = 0;
    e->y_speed = 0;
    e->fly_xs = 0xf0; /* LakituMoveSpeed = $10 negated because direction is left */
    e->vx = -1.0f;
    e->dir = -1;
    e->x += e->vx;
}

/* LakituAndSpinyHandler (8275) / CreateSpiny (8310) / CreateL: attempted every frame while
 * EnemyFrenzyBuffer == $12 (see the end of update_enemies), but acts only once FrenzyEnemyTimer
 * expires.  A free slot among 0..4 is required (the original loader only reaches
 * CheckFrenzyBuffer with the slot x < 5 it is filling). */
static void lakitu_spiny_handler(Game *g) {
    int freeslot = -1;
    for (int i = 0; i < 5; i++) if (!g->enemies[i].active) { freeslot = i; break; }
    if (freeslot < 0) return;
    if (g->frenzy_timer != 0) return;
    g->frenzy_timer = 0x80;
    int lak = -1;
    for (int y = 4; y >= 0; y--)
        if (g->enemies[y].active && g->enemies[y].type == EN_LAKITU) { lak = y; break; }
    if (lak >= 0) {
        /* CreateSpiny (8310): no egg while Player_Y_Position < $2c or Lakitu is not in state 0 */
        if (player_y_pos(g) < 0x2c) return;
        Enemy *l = &g->enemies[lak];
        if (l->state != 0) return;
        Enemy *e = &g->enemies[freeslot];
        memset(e, 0, sizeof(*e));
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 5;
        e->x = (float)((int)floorf(l->x)); /* copies Enemy_X_Position / PageLoc bytes */
        int yy = (int)floorf(l->y) - 8;     /* 8 px above the Lakitu */
        e->y_high = 1; e->y_pos = yy & 0xff; e->y = (float)yy;
        e->y_speed = -3; e->y_force = 0; e->y_dummy = 0;
        e->fly_xs = 0; e->vx = 0.0f; e->vy = 0.0f; e->dir = 1;
        return;
    }
    /* no Lakitu in slots 0..4: count reappear ticks; at 7 create a new Lakitu */
    g->lakitu_reappear++;
    if (g->lakitu_reappear < 7) return;
    int slot = -1;
    for (int i = 4; i >= 0; i--) if (!g->enemies[i].active) { slot = i; break; } /* ChkNoEn 4..0 */
    if (slot < 0) return;
    g->lakitu_reappear = 0; /* SetupLakitu */
    Enemy *e = &g->enemies[slot];
    memset(e, 0, sizeof(*e));
    e->active = true; e->type = EN_LAKITU; e->w = 16; e->h = 24; e->pal = 1; e->state = 0;
    /* PutAtRightExtent: Enemy_Y_Position = $20, X = ScreenRight_X_Pos + $20 */
    e->x = (float)((int)floorf(g->cam_x) + 255 + 0x20);
    e->y = 32.0f;
    e->fly_xs = 0; e->y_speed = 0; e->dir = -1; e->vx = 0.0f; e->vy = 0.0f;
}

/* BulletBillCheepCheep (8685) in a water area: spawn a swimming cheep cheep in enemy slot
 * `slot` (0..2), 32 px beyond the right screen edge, Y from Enemy17YPosData + 8 (CheckpointEnemyID)
 * picked through BitMFilter.  World 2 takes ($0a if LFSR < $aa else $0b), other worlds use the
 * opposite parity (SwimCC_IDData). */
static void spawn_water_cheep_frenzy(Game *g, int slot) {
    static const uint8_t Y17[8] = { 0x40, 0x30, 0x90, 0x50, 0x20, 0x60, 0xa0, 0x70 };
    Enemy *e = &g->enemies[slot];
    memset(e, 0, sizeof(*e));
    e->active = true;
    unsigned r = (unsigned)rnd(g);
    int idx = ((r & 0xffu) >= 0xaau) ? 1 : 0;
    if (g->world != 2) idx++;
    idx &= 1;
    uint8_t id = idx ? 0x0b : 0x0a;
    if (g->bitm_filter == 0xff) g->bitm_filter = 0;
    int yi = (int)(rnd(g) & 7u);
    while (g->bitm_filter & (1 << yi)) yi = (yi + 1) & 7;
    g->bitm_filter |= (1 << yi);
    int y = (int)Y17[yi] + 8;
    e->type = EN_CHEEP; e->cheep_id = id;
    e->x = (float)((int)floorf(g->cam_x) + 255 + 0x20);
    e->y = (float)y;
    e->w = 16; e->h = 24; e->dir = -1;
    e->pal = (id == 0x0b) ? 2 : 1;
    e->cheep_flag = (rnd(g) & 0x10u) ? 0x10 : 0x00;
    e->cheep_orig_y = y;
    e->anim = 0;      /* Enemy_X_MoveForce */
    e->y_dummy = 0;   /* Enemy_YMF_Dummy */
    e->y_high = 1; e->y_pos = (uint8_t)y;
    e->state = 0; e->timer = 0;
    g->frenzy_timer = 0x20; /* FrenzyEnemyTimer: one cheep every 32 frames */
}

/* ------------------------------------------------------------------ Hammer Bro
 * Spawned from the enemy stream records with original identifier $05 (3-1, 5-2, 7-1, 8-3, 8-4);
 * InitHammerBro (8188) is in spawn_enemy_from_def.  Behaviour, in the original's order
 * (RunNormalEnemies: EnemyToBGCollisionDet -> EnemiesCollision -> EnemyMovementSubs):
 *   - HammerBroBGColl (12680): a solid block under the bottom middle (X+8, Y+24) keeps the
 *     Hammer Bro in place while its jump length timer (EnemyFrameTimer, hb_jump_len) is non-zero;
 *     when that timer has expired the landing clears state d0 and snaps Y to (Y & $f0) | 8,
 *     then DoEnemySideCheck (12592) probes the leading edge at Y+20 (X+0 moving left / X+16
 *     moving right) for a wall: a block there makes the Hammer Bro jump straight up (speed
 *     $fa = -6) via SetHJ.  No solid block under it (or the timer still running) sets d0.
 *   - ProcHammerBro (9213): while HammerBroJumpTimer (hb_jump_timer, counting down every frame
 *     from PseudoRandomBitReg+1 | $c0 = 192..255) is non-zero, and when the Hammer Bro is not
 *     partially offscreen horizontally, HammerThrowingTimer decides when to throw: at 0 it is
 *     reloaded with HammerThrowTmrData (SecondaryHardMode ? $1c : $30) and SpawnHammerObj tries
 *     to create a hammer; success sets state d3 (the throw pose) and the timer keeps running.
 *     When the jump timer has expired: with d0 still set (airborne) nothing happens; otherwise
 *     HammerBroJumpCode (9241) starts a new jump: Y_Speed = -3 above the screen middle (Y <
 *     $70, with $00 = 1), -6 in the lower half (Y >= $80) and between $70 and $80 random -3/-6;
 *     d0 is set, EnemyFrameTimer = HammerBroJumpLData[SecondaryHardMode ? ($00 & rand) : 0]
 *     ($20, or $37 in hard mode) and HammerBroJumpTimer = rand | $c0.
 *   - MoveHammerBroXDir (9276): X_Speed = +/-$04 (0.25 px/frame shimmy, flipped every 64 frames
 *     by FrameCounter bit 6).  Facing: to the right when the enemy is left of the player
 *     (PlayerEnemyDiff), otherwise to the left; and once EnemyIntervalTimer (HBroWalkingTimer
 *     Data: $80 normal / $50 hard, 21-frame units) has expired Hammer Bro walks left at $f8
 *     (-0.5 px/frame) towards the player.
 *   - MoveNormalEnemy (9293): with state d0 set, MoveD_EnemyVertically (down force $3d = 61/256,
 *     max 3) applies gravity, then MoveEnemyHorizontally moves by X_Speed/16; without d0 only
 *     the horizontal move runs.  (XSpeedAdderData indexed with Y = 0/2 is 0, so the speed is
 *     neither accelerated nor slowed.)
 * A Hammer Bro is defeated by fireballs, the star or a sliding shell (defeat_enemy: 1000
 * points, enemy state $22 / defeated), or by stomping it (EnemyStomped -> EnemyStompedPtsData
 * [$06] = 1000 points, state $20, Y -= 2, no bounce acceleration: it floats up briefly and
 * falls upside-down); after that the state-2 branch of update_enemies runs MoveDefeatedEnemy.
 * Stomping it does not advance the stomp chain. */

static bool spawn_hammer_obj(Game *g, int owner_idx) {
    /* SpawnHammerObj (6873): slot = PseudoRandomBitReg+1 & 7, or bit 3 when that is 0 (0..8);
     * a slot whose Misc_State (active) is set is busy.  The original also refuses to spawn when
     * the fixed enemy buffer slot HammerEnemyOfsData[slot] ({4,4,4,5,5,5,6,6,6}) is flagged;
     * this port keeps enemies in a 32-entry pool filled first-fit instead of the original
     * 5 stream slots + reserved slots 5/6, so the slot indices mean nothing here (the Hammer
     * Bro itself often lands in slot 5 or 6) and only the hammer slot occupancy is tested. */
    unsigned rr = (unsigned)rnd(g);
    int y = (int)(rr & 7u);
    if (y == 0) y = (int)(rr & 8u);
    if (g->hammers[y].active) return false;
    Hammer *h = &g->hammers[y];
    memset(h, 0, sizeof(*h));
    h->active = true;
    h->state = 0x10;                     /* Misc_State = $90 (d7 = active flag, $10 = wind-up) */
    h->owner = owner_idx;
    h->y_high = 1;
    const Enemy *o = &g->enemies[owner_idx];
    h->x = o->x + 2.0f;                  /* Enemy_X_Position + 2 */
    h->y_pos = (((int)floorf(o->y)) - 10) & 0xff; /* Enemy_Y_Position - 10 */
    h->y = (float)((h->y_high - 1) * 256 + h->y_pos);
    return true;
}

/* ImposeGravity (7704) for a misc object with downward force $10 and max speed 4 (the
 * hammer's ProcHammerObj parameters are $00 = $10, $02 = 4, A = 0). */
static void hammer_impose_gravity(Hammer *h) {
    int s = h->y_dummy + h->y_force;
    h->y_dummy = s & 0xff;
    int carry = (s >> 8) & 1;
    int ys = h->y_speed;
    int u = (ys & 0xff) + h->y_pos + carry;
    h->y_pos = u & 0xff;
    h->y_high += (ys < 0 ? -1 : 0) + (u >> 8);
    int f = h->y_force + 0x10;
    h->y_force = f & 0xff;
    int ns = (ys + ((f >> 8) & 1)) & 0xff;
    int sns = (ns >= 0x80) ? ns - 256 : ns;
    if (sns >= 4 && h->y_force >= 0x80) { ns = 4; h->y_force = 0; }
    h->y_speed = (ns >= 0x80) ? ns - 256 : ns;
    h->y = (float)((h->y_high - 1) * 256 + h->y_pos);
}

/* DoEnemySideCheck (12592) / ChkForBump_HammerBroJ (12613) for a Hammer Bro. */
static void hammer_bro_side_check(Game *g, Enemy *e) {
    int ey = (int)floorf(e->y);
    if (ey < 0x20) return;               /* within the status bar */
    int dir = (e->dir < 0) ? -1 : 1;
    float probe_x = e->x + ((dir < 0) ? 0.0f : 16.0f); /* BlockBuffer adders $16 (X+0) / $17 (X+16) */
    if (!solid_px(g, probe_x, e->y + 20.0f)) return;   /* $14 adder: Y+20 */
    /* bumping a wall: SetHJ with $00 = 0, vertical speed $fa (-6) */
    e->hb_flags |= 1;
    e->y_speed = -6;
    e->hb_jump_len = 0x20;               /* HammerBroJumpLData[0] (hard mode: $00 & rand = 0) */
    e->hb_jump_timer = (int)((((unsigned)rnd(g) >> 8) & 0x3fu) | 0xc0u);
}

/* EnemyToBGCollisionDet -> HammerBroBGColl (12680) (SubtEnemyYPos and ChkUnderEnemy first). */
static void hammer_bro_bgcoll(Game *g, Enemy *e) {
    int ey = (int)floorf(e->y);
    if (ey + 62 < 68) return;            /* SubtEnemyYPos: Y < 6 -> skip */
    bool under = solid_px(g, e->x + 8.0f, e->y + 24.0f); /* $15: X+8, Y+$18 (24) */
    if (!under) { e->hb_flags |= 1; return; }            /* NoUnderHammerBro */
    if (e->hb_jump_len != 0) { e->hb_flags |= 1; return; } /* UnderHammerBro -> NoUnderHammerBro */
    /* landing: keep only state d7 and d3, then EnemyLanding (InitVStf + Y = (Y & $f0) | 8) */
    e->hb_flags &= 0x88;
    int ny = (((int)floorf(e->y)) & 0xf0) | 8;
    e->y_pos = ny & 0xff; e->y_high = 1; e->y = (float)ny;
    e->y_speed = 0; e->y_force = 0; e->vy = 0.0f;
    hammer_bro_side_check(g, e);
}

/* ProcHammerBro (9213) + HammerBroJumpCode (9241) + MoveHammerBroXDir (9276) +
 * MoveNormalEnemy (9293) for one Hammer Bro.  Runs after the block collision check. */
static void update_hammer_bro(Game *g, int idx, Enemy *e) {
    hammer_bro_bgcoll(g, e);
    /* EnemiesCollision: a sliding shell knocks the Hammer Bro out; a walking Hammer Bro is not
     * turned around by EnemyTurnAround (enemy_turns_around excludes it), so only its partner
     * reacts. */
    enemy_vs_enemies(g, idx);
    if (e->state == 2 || !e->active) return;  /* defeated by a sliding shell just now */

    if (e->hb_jump_timer != 0) {
        e->hb_jump_timer--;
        int sx = (int)floorf(e->x) - (int)floorf(g->cam_x);
        bool off_h = (sx < 0 || sx + 16 > SCREEN_W); /* Enemy_OffscreenBits & $0c */
        if (!off_h) {
            if (e->hb_throw_timer == 0) {
                e->hb_throw_timer = secondary_hard_mode(g) ? 0x1c : 0x30;
                if (spawn_hammer_obj(g, idx)) {
                    e->hb_flags |= 8;         /* d3: hammer throw pose */
                } else {
                    e->hb_throw_timer--;      /* DecHT */
                }
            } else {
                e->hb_throw_timer--;          /* DecHT */
            }
        }
    } else if ((e->hb_flags & 1) == 0) {
        /* HammerBroJumpCode (state d0 clear: start a new jump) */
        int ey = (int)floorf(e->y);
        unsigned r = (unsigned)rnd(g);
        int yspeed, mask;
        if (ey >= 0x80) { yspeed = -6; mask = 0; }
        else if (ey < 0x70) { yspeed = -3; mask = 1; }
        else { mask = 0; yspeed = (r & 1u) ? -3 : -6; } /* rand bit 0 -> speed $fd, else $fa */
        e->y_speed = yspeed;
        e->hb_flags |= 1;
        int je = (secondary_hard_mode(g) && (mask & (int)((r >> 8) & 1u))) ? 1 : 0;
        e->hb_jump_len = je ? 0x37 : 0x20;
        e->hb_jump_timer = (int)(((r >> 16) & 0x3fu) | 0xc0u);
    }

    /* MoveHammerBroXDir (9276) */
    e->vx = (g->tick & 0x40) ? -0.25f : 0.25f;
    int ex = (int)floorf(e->x);
    int px = (int)floorf(g->p.x) - 2;        /* original Player_X_Position */
    if (ex < px) {
        e->dir = 1;
    } else {
        e->dir = -1;
        if (e->timer == 0) e->vx = -0.5f;    /* walking timer expired: walk left at $f8 */
    }
    /* MoveNormalEnemy (9293) */
    if (e->hb_flags & 1) {
        fly_cheep_gravity(e, 0x3d, 3);       /* MoveD_EnemyVertically: force $3d, max 3 */
        e->vy = (float)e->y_speed;
    }
    e->x += e->vx;
}

/* MiscObjectsCore -> ProcHammerObj (6903) / PlayerHammerCollision (11203) for the nine hammers
 * (Misc_State d7 = active is the port's h->active).  Runs once per frame after the enemies. */
static void update_hammers(Game *g) {
    Player *p = &g->p;
    for (int i = 0; i < 9; i++) {
        Hammer *h = &g->hammers[i];
        if (!h->active) continue;
        Enemy *owner = &g->enemies[h->owner];
        if (h->state > 2) {
            /* wind-up: State--, position = owner X+2 / Y-10, Y_HighPos = 1 (the original X/Y
             * positions are whole pixels: floor the port's fractional shimmy position) */
            h->state--;
            h->x = (float)((int)floorf(owner->x) + 2);
            h->y_pos = (((int)floorf(owner->y)) - 10) & 0xff;
            h->y_high = 1;
            h->y = (float)((h->y_high - 1) * 256 + h->y_pos);
        } else if (h->state == 2) {
            /* SetHSpd: Y_Speed = $fe (-2), clear the owner's d3 pose, X_Speed = HammerXSpdData
             * [MovingDir - 1] ($10 right / $f0 left); then SetHPos: state 1, same position; the
             * frame skips PlayerHammerCollision (and the gravity / move code). */
            h->y_speed = -2;
            owner->hb_flags &= ~8;
            h->vx_raw = (owner->dir > 0) ? 0x10 : 0xf0;
            h->state = 1;
            h->x = (float)((int)floorf(owner->x) + 2);
            h->y_pos = (((int)floorf(owner->y)) - 10) & 0xff;
            h->y_high = 1;
            h->y = (float)((h->y_high - 1) * 256 + h->y_pos);
        } else {
            /* state 1: flying (ImposeGravity force $10 max 4 + MoveObjectHorizontally) */
            hammer_impose_gravity(h);
            int vx = (int)(int8_t)(h->vx_raw & 0xff); /* signed 8-bit X speed byte, /16 */
            h->x += (float)vx / 16.0f;
            /* PlayerHammerCollision (11203): only on odd FrameCounter, and only while
             * Misc_OffscreenBits is zero (the 8x8 hammer fully on screen).  BoundBoxCtrl $07
             * (0,0,8,8).  Runs in every Player_State (a jumping/climbing player is not
             * immune): the player side is the original PlayerCollisionCore bound box selected
             * by Player_BoundBoxCtrl (5591-5598), i.e. BoundBoxCtrlData rows 0/1/2 relative to
             * Player_X_Position / Player_Y_Position (the port stores X = p.x - 2):
             *   big standing: X+2..X+14, Y+8..Y+32  -> [p.x, p.x+12] x [feet-24, feet]
             *   big crouching: X+2..X+14, Y+20..Y+32 -> [p.x, p.x+12] x [feet-12, feet]
             *   small:        X+3..X+13, Y+20..Y+32 -> [p.x+1, p.x+11] x [feet-12, feet] */
            if ((g->tick & 1) && g->mode == GM_PLAY && !p->dead) {
                float sx = floorf(h->x) - floorf(g->cam_x), sy = floorf(h->y);
                if (sx >= 0.0f && sx + 8.0f <= (float)SCREEN_W &&
                    sy >= 0.0f && sy + 8.0f <= (float)SCREEN_H) {
                    int ph = player_h(g);
                    float hx = floorf(h->x), hy = floorf(h->y);
                    bool big = (p->power > 0);
                    float feet = p->y + (float)ph;
                    float pl = big ? p->x : p->x + 1.0f;
                    float pr = big ? p->x + (float)PLAYER_W_SMALL : p->x + (float)(PLAYER_W_SMALL - 1);
                    float pt = feet - ((big && !p->crouch) ? 24.0f : 12.0f);
                    bool hit = pr > hx && pl < hx + 8.0f && feet > hy && pt < hy + 8.0f;
                    if (hit) {
                        if (!h->hit) {
                            h->hit = 1;               /* Misc_Collision_Flag */
                            h->vx_raw = -h->vx_raw;   /* eor #$ff / adc #1: send it back */
                            if (p->star_timer == 0) hurt_player(g); /* not while StarInvincibleTimer */
                        }
                    } else {
                        h->hit = 0;                   /* ClHCol: clear the collision flag */
                    }
                }
            }
        }
        /* DrawHammer (13199) / GetMiscOffscreenBits: state = 0 once the 8x8 hammer leaves the
         * screen (offscreen bits and #$fc). */
        float sx = floorf(h->x) - floorf(g->cam_x), sy = floorf(h->y);
        if (sx < -2.0f || sx + 8.0f > (float)SCREEN_W + 2.0f ||
            sy < 0.0f || sy + 8.0f > (float)SCREEN_H)
            h->active = false;
    }
}

/* ------------------------------------------------------------------ Bullet Bill cannons
 * BulletBillCannon (4095) draws the cannon metatiles $64/$65/$66 (solid background terrain,
 * stored in the original block buffer) and registers each cannon in the 6-entry Cannon_* ring
 * ($046a..$0482: Cannon_PageLoc / X_Position / Y_Position / Timer) as the area parser renders
 * its column; Cannon_Offset wraps around, so the ring always holds the six most recently
 * decoded cannons (5-1: 3 cannons; 5-2: 2; 7-1: 13; 8-2: 10; 8-3: 3).
 * ProcessCannons (6763, GameEngine after MiscObjectsCore), in a non-water area:
 *   - only enemy slots 2, 1, 0 take part.  If the slot is free, a random test picks a cannon:
 *     PseudoRandomBitReg+1[x] & (SecondaryHardMode ? $07 : $0f) must be < 6; that value 0..5
 *     indexes the Cannon ring, whose page must be non-zero; Cannon_Timer != 0 is decremented
 *     (one per frame), and at 0 FireCannon spawns a Bullet Bill into the slot: Cannon_PageLoc /
 *     X_Position, Y = Cannon_Y_Position - 8, Enemy_Y_HighPos = 1, state 0, BoundBoxCtrl $09
 *     (SmallBBox [X+3,X+13] x [Y+14,Y+20]), identifier BulletBill_CannonVar ($33), timer $0e.
 *   - an occupied slot holding any other enemy is skipped; a Bullet Bill there gets
 *     OffscreenBoundsCheck (erased beyond ScreenLeft-72 / ScreenRight+72) and BulletBillHandler.
 * BulletBillHandler (6824):
 *   - state 0 (just fired): Enemy_OffscreenBits & $0c == $0c -> KillBB (bits 2 and 3 of the X
 *     nibble: Bullet Bill is beyond the right screen edge, X > ScreenLeft+255, or at least
 *     8 px left of the left edge, X <= ScreenLeft-8).  Otherwise it faces the player
 *     (PlayerEnemyDiff: left of the player -> MovingDir 1 / X_Speed $18 = +1.5 px/frame,
 *     otherwise MovingDir 2 / X_Speed $e8 = -1.5 px/frame — BulletBillXSpdData), and if the
 *     8-bit horizontal distance to the player is below $28 (player too close to the cannon:
 *     (low(EnemyX-PlayerX) + $28 + carry) & $ff < $50) it is killed too; else state = 1,
 *     EnemyFrameTimer = $0a and Sfx_Blast plays (the fireworks/gunfire sound, port
 *     SND_FIREWORKS).
 *   - state 1: moves horizontally by X_Speed/16 each frame (no vertical motion, bullets ignore
 *     terrain).  EnemyFrameTimer counts down every frame; while it is non-zero the bill is
 *     drawn behind the background so it slides out from behind the cannon art.
 *   - defeated (state bit 5 -> port state 2 + upside): MoveD_EnemyVertically (force $3d, max 3)
 *     then MoveEnemyHorizontally; a stomped bill has X_Speed 0 and falls straight down, a
 *     fire/star/shell defeat keeps X_Speed +/-$10 (1 px/frame away from the player).
 * Collisions: the SmallBBox $09 is used against the player and fireballs; HandlePECollisions
 * routes BulletBill_CannonVar to ChkForPlayerInjury (falling player or Player_Y_Position+12 <
 * Enemy_Y_Position stomps it; otherwise it hurts).  EnemyStomped -> EnemyStompedPts uses
 * StompedEnemyPtsData[0] = $02: 200 points (not in the stomp chain), Sfx_EnemyStomp, state
 * $20, Y -= 2, speed cleared.  Fireballs are left untouched by HandleEnemyFBallCol (identifier
 * >= $15) and explode silently; star contact runs ShellOrBlockDefeat (200 points, state $22,
 * Y -= 2, Y_Speed = -3, X_Speed = +/-$10, Sfx_EnemySmack); EnemiesCollision skips identifiers
 * >= $15, so sliding shells pass through Bullet Bills.
 * Sprite: EnemyGraphicsTable row $cc {$fc,$fc,$e8,$e7,$ea,$e9}, EnemyAttributeData[$08] = $03
 * (palette 3); CheckForBulletBillCV draws it one pixel higher and HFLips by MovingDir; a
 * defeated bill gets VerticalFlipFlag (rows 0<->2 + VFlip) and vanishes at Y_HighPos 2. */

static void bullet_bill_handler(Game *g, Enemy *e) {
    if (e->state == 0) {
        int ex = (int)floorf(e->x);
        int cam = (int)floorf(g->cam_x);
        /* KillBB: Enemy_OffscreenBits & $0c == $0c (beyond the right edge or >= 8 px left) */
        if (ex > cam + (SCREEN_W - 1) || ex <= cam - 8) { e->active = false; return; }
        /* PlayerEnemyDiff (Enemy_X - Player_X): direction and speed toward the player */
        int pxo = (int)floorf(g->p.x) - 2; /* original Player_X_Position */
        int lx = ex & 0xff, lp = pxo & 0xff;
        int borrow = (lx < lp) ? 1 : 0;
        int low = (lx - lp) & 0xff;
        int page_diff = (ex >> 8) - (pxo >> 8) - borrow;
        if (page_diff < 0) { e->dir = 1; e->vx = 0x18 / 16.0f; }        /* $18 = +1.5 px/frame */
        else { e->dir = -1; e->vx = (float)(int)(int8_t)0xe8 / 16.0f; } /* $e8 = -1.5 px/frame */
        int carry = (page_diff >= 0) ? 1 : 0;
        int val = (low + 0x28 + carry) & 0xff;
        if (val < 0x50) { e->active = false; return; } /* player too close to the cannon */
        e->state = 1;
        e->timer = 0x0a;                               /* EnemyFrameTimer: behind-BG pose */
        sfx(g, SND_FIREWORKS);                         /* Sfx_Blast (fireworks/gunfire sound) */
    }
    if (e->state == 2 && e->upside) return; /* defeated: falls in the state 2 branch */
    e->x += e->vx;                          /* MoveEnemyHorizontally (X_Speed / 16) */
}

/* ProcessCannons (6763) + cannon registration (BulletBillCannon 4095): called once per frame
 * after the enemies and hammers, in the original order (GameEngine: enemy loop, blocks,
 * MiscObjectsCore, ProcessCannons). */
static void update_cannons(Game *g) {
    /* Decode the area's cannon objects into the 6-slot Cannon ring as the renderer reaches
     * their column (same look-ahead as the AreaFrenzy objects: camera left = (col-22)*16). */
    while (g->next_cannon < g->ncannons) {
        const CannonDef *cd = &g->cannon_defs[g->next_cannon];
        float trig = (cd->col > 22) ? (float)(((int)cd->col - 22) * TS) : 0.0f;
        if (g->cam_x < trig - 0.01f) break;
        Cannon *c = &g->cannons[g->cannon_offset];
        c->active = true;
        c->page = cd->x >> 8; /* Cannon_PageLoc (page 0 cannons never fire) */
        c->x = cd->x;         /* Cannon_X_Position: world X = col*16 */
        c->y = cd->y;         /* Cannon_Y_Position: row*16 + 32 */
        /* SetupCannon (4110-4122) stores page/X/Y into the ring slot at Cannon_Offset and
         * leaves Cannon_Timer alone: when 7-1's 13 or 8-2's 10 cannons wrap the 6-slot ring,
         * the 7th cannon inherits slot 0's remaining cooldown (the ring starts zeroed). */
        g->cannon_offset = (g->cannon_offset + 1) % 6; /* Cannon_Offset wraps 0..5 */
        g->next_cannon++;
    }
    if (in_water(g)) return; /* AreaType 0: ExCannon */
    for (int slot = 2; slot >= 0; slot--) { /* ThreeSChk: slots 2, 1, 0 only */
        Enemy *e = &g->enemies[slot];
        if (e->active) {
            if (e->type != EN_BULLET) continue; /* Chk_BB: not a cannon bullet -> next slot */
            int ex = (int)floorf(e->x);
            int cam = (int)floorf(g->cam_x);
            /* OffscreenBoundsCheck (11006): erase beyond ScreenLeft-72 / ScreenRight+72 */
            if (ex < cam - 72 || ex >= cam + (SCREEN_W - 1) + 72) { e->active = false; continue; }
            bullet_bill_handler(g, e);
            continue;
        }
        /* free slot: random cannon selection */
        unsigned r = (unsigned)rnd(g);
        int v = (int)(r & (secondary_hard_mode(g) ? 7u : 15u)); /* CannonBitmasks {$0f, $07} */
        if (v >= 6) continue;                                   /* cmp #$06 / bcs Chk_BB */
        Cannon *c = &g->cannons[v];
        if (!c->active || c->page == 0) continue;               /* Cannon_PageLoc == 0 */
        if (c->timer != 0) { c->timer--; continue; }            /* sbc #$00 (borrow clear) */
        /* FireCannon (6784): spawn the bullet into this slot (next frame it is handled) */
        c->timer = 0x0e;
        memset(e, 0, sizeof(*e));
        e->active = true;
        e->type = EN_BULLET;
        e->x = (float)c->x; e->base_x = e->x;
        e->y = (float)(c->y - 8); e->base_y = e->y; /* Cannon_Y_Position - 8 */
        e->w = 16; e->h = 24;
        e->pal = 3;                    /* EnemyAttributeData[$08] = $03 */
        e->fireproof = true;           /* fireballs pass on and explode silently */
        e->state = 0;                  /* Enemy_State = 0 (just fired) */
        e->dir = -1;
        e->y_pos = ((int)e->y) & 0xff; e->y_high = 1;
        e->timer = 0;                  /* EnemyFrameTimer */
    }
}

static void update_enemies(Game *g) {
    Player *p = &g->p;
    float cam_r = g->cam_x + SCREEN_W + 48.0f;
    /* AreaFrenzy objects (ENT_FRENZY): each acts once when the renderer reaches its column
     * (camera left = (col - 22) * 16): kind 20 = $14 FlyingCheepCheep (2-3 col 26/137, 7-3
     * col 26/137, 8-4 col 221), kind 23 = $17 BulletBillCheepCheep sets EnemyFrenzyBuffer,
     * kind 0 (stop $18 = EndFrenzy: 2-3/7-3 col 197, 8-4 col 234, 4-1 col 222, 6-1 col 184,
     * 8-2 col 62) clears it again and, like EndFrenzy (8852), sets every Lakitu to state 1 so
     * it retreats to the left (update_lakitu) instead of dropping Spinies. */
    int stop_frenzy = 0;
    for (int i = 0; i < g->nfrenzy; i++) {
        if (g->frenzy_trig[i].done) continue;
        if (g->cam_x >= g->frenzy_trig[i].trigger_x - 0.01f) {
            g->frenzy_trig[i].done = 1;
            g->frenzy_buf = g->frenzy_trig[i].kind;
            if (g->frenzy_trig[i].kind == 0) stop_frenzy = 1;
        }
    }
    if (stop_frenzy) {
        for (int i = 0; i < MAX_ENEMIES; i++)
            if (g->enemies[i].active && g->enemies[i].type == EN_LAKITU) g->enemies[i].state = 1;
    }
    /* Enemy stream frenzy $17 in water (BulletBillCheepCheep): with FrenzyEnemyTimer expired a
     * cheep cheep appears in the first free enemy slot 0..2 32 px off the right edge (when all
     * three slots are taken nothing spawns, exactly like the cpx #$03 guard in the original). */
    if (g->frenzy_buf == 23 && in_water(g) && g->frenzy_timer == 0) {
        int slot = -1;
        for (int i = 0; i < 3; i++) if (!g->enemies[i].active) { slot = i; break; }
        if (slot >= 0) spawn_water_cheep_frenzy(g, slot);
    }
    /* spawn pending enemies when approaching (ProcessEnemyData: objects are consumed in stream
     * order once the right screen edge + 48 px reaches their X) */
    for (int i = 0; i < g->nspawns; i++) {
        if (g->spawn_done[i]) continue;
        const EnemyDef *d = &g->spawns[i];
        int sx = (int)d->xlo | ((int)d->xhi << 8);
        if ((float)sx < cam_r && (float)sx > g->cam_x - 80.0f) {
            g->spawn_done[i] = 1;
            if (d->type == EN_FRENZY_FLAME) {
                /* Enemy-stream frenzy object $15 (InitEnemyFrenzy -> InitBowserFlame): 1-4's
                 * record at x=1664 fires from the right screen edge once the boundary reaches it. */
                init_bowser_flame_frenzy(g);
            } else if (d->type & EN_GROUP_FLAG) {
                /* HandleGroupEnemies (8755): 2 or 3 enemies at ScreenRight_X_Pos + 24*k on the
                 * frame the screen's extended right boundary reaches the group object.  The
                 * first one appears at the right edge of the screen, never at the JSON X (which
                 * can lie inside a pipe at the original spawn time). */
                int cnt = ((d->type >> 5) & 3) + 1;
                uint8_t base = (uint8_t)(d->type & 0x1F);
                int gx = (int)floorf(g->cam_x) + 255;
                for (int k = 0; k < cnt; k++) spawn_enemy_at(g, gx + 24 * k, (int)d->y, base);
            } else if (d->type == EN_LIFT_UP || d->type == EN_LIFT_DOWN ||
                       d->type == EN_LIFT_SMALL_UP || d->type == EN_LIFT_SMALL_DOWN) {
                spawn_lift_from_def(g, d);
            } else if (d->type == EN_PLATFORM || d->type == EN_PLATFORM_V) {
                spawn_platform_from_def(g, d);
            } else if (d->type == EN_BALANCE_PLATFORM || d->type == EN_DROP_PLATFORM) {
                spawn_bal_platform_from_def(g, d);
            } else {
                spawn_enemy_from_def(g, d);
            }
        } else if ((float)sx <= g->cam_x - 80.0f) {
            g->spawn_done[i] = 1; /* missed behind camera */
        }
    }

    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        if (!e->active) continue;
        /* Live Bullet Bills from cannons are driven entirely by update_cannons (ProcessCannons
         * -> BulletBillHandler); only a defeated bill (state 2) uses the falling branch. */
        if (e->type == EN_BULLET && e->state != 2) continue;
        if (e->type == EN_FLY_CHEEP) {
            /* OffscreenBoundsCheck skips FlyingCheepCheep: the fish is never erased for being
             * left or right of the screen (it keeps its arc) and is removed only once it has
             * fallen below the screen: Y_HighPos 2, checked before the move like the original's
             * EnemyGfxHandler offscreen test (so it disappears one frame after reaching 2). */
            if ((e->y_high & 0xff) >= 2) { e->active = false; continue; }
        } else if (e->x + (float)e->w < g->cam_x - ((e->type == EN_HAMMER) ? 0.0f : 96.0f) ||
                   e->x > g->cam_x + SCREEN_W + 160.0f) {
            if (e->x > g->cam_x + SCREEN_W + 40.0f) {
                /* still offscreen right: keep waiting, do not update physics */
                continue;
            }
            e->active = false; continue;
        }
        /* Piranha plant (MovePiranhaPlant): state is the number of pixels it has risen out of
         * the pipe (0..24), so it is handled before the generic "state 2 = dying" branch.
         * It moves half a pixel per frame, rests at the top and at the bottom, and only starts
         * rising when the player is not standing right next to the pipe horizontally (the
         * original checks |dx| >= $21 = 33 px).  Once it moves it completes the trip. */
        if (e->type == EN_PIRANHA) {
            if (e->dir == 0) {
                if (e->timer > 0) e->timer--;
                else if (e->state == 0) {
                    float dx = (p->x + 6.0f) - (e->base_x + 8.0f);
                    if (dx >= 33.0f || dx <= -33.0f) e->dir = 1;
                } else if (e->state >= 24) {
                    e->dir = -1;
                } else {
                    e->dir = (e->state > 0) ? -1 : 0;
                }
            }
            if (e->dir != 0 && (g->tick & 1) == 0) {
                int ns = (int)e->state + e->dir;
                if (ns <= 0) { e->state = 0; e->dir = 0; e->timer = 24; }
                else if (ns >= 24) { e->state = 24; e->dir = 0; e->timer = 60; }
                else e->state = (uint8_t)ns;
            }
            e->y = e->base_y - (float)e->state;
            continue;
        }
        if (game_is_firebar(e->type)) {
            /* ProcFirebar: GetEnemyOffscreenBits bit d3 (object off the right edge) skips
             * spinning, drawing and collision.  The bar starts turning the moment its centre
             * comes on screen (observed in the original: no spin while Screen X > ~255). */
            float sx = e->x - g->cam_x;
            if (sx <= 255.0f) {
                int spd = e->fb_speed, low = e->fb_low, high = e->fb_high;
                if (e->fb_dir) {
                    low -= spd;
                    int borrow = (low < 0);
                    if (borrow) low += 256;
                    high = (high - borrow) & 0x1f;
                } else {
                    low += spd;
                    int carry = (low > 255);
                    if (carry) low -= 256;
                    high = (high + carry) & 0x1f;
                }
                e->fb_low = (uint8_t)low; e->fb_high = (uint8_t)high;
                /* long firebars ($1f) skip the perfectly horizontal angles */
                if (e->fb_long && (e->fb_high == 8 || e->fb_high == 24))
                    e->fb_high = (uint8_t)((e->fb_high + 1) & 0x1f);
            }
            continue;
        }
        if (e->type == EN_BOWSER && e->state == 2) {
            /* Defeated Bowser: the star/bridge fall (upright) and, in world 8 only, the real
             * Bowser killed by fireballs (d5 set, upside-down): RunBowser -> MoveD_Bowser
             * (MoveEnemySlowVert: down force $0f, max 2) until Y >= $e0 (224), then KillAllEnemies
             * (world 1-7 fake Bowsers have already turned into BowserIdentities, see
             * bowser_fire_defeat). */
            bowser_impose_gravity(e);
            if ((int)floorf(e->y) >= 0xe0) {
                if (e->upside) {
                    for (int k = 0; k < MAX_ENEMIES; k++) g->enemies[k].active = false;
                } else {
                    e->active = false;
                }
            }
            continue;
        }
        if (e->state == 2) { /* dying squash / defeated (flipped) enemy */
            if (e->type == EN_FLY_CHEEP) {
                /* MoveFlyingCheepCheep (9922-9928): state bit 5 set -> clear SprAttrib and jump
                 * to MoveJ_EnemyVertically: down force $1c (28/256), max 3, no horizontal movement
                 * (a fireball-defeated fish gets X_Speed = +/-$10 from SetStun, but the defeated
                 * branch never calls MoveEnemyHorizontally).  Y_HighPos 2 erases it in the loop. */
                fly_cheep_gravity(e, 0x1c, 3);
                e->vy = (float)e->y_speed;
                continue;
            }
            if (e->type == EN_LAKITU) {
                /* MoveLakitu state bit 5 (9969-9972): MoveD_EnemyVertically, i.e. downward
                 * force $3d (61/256 px/frame^2) with max speed 3 and no horizontal movement
                 * (MoveLakitu never calls MoveEnemyHorizontally for a defeated cloud). */
                e->vy += 61.0f / 256.0f; if (e->vy > 3.0f) e->vy = 3.0f;
                e->y += e->vy;
                if (e->y > 250.0f) e->active = false;
                continue;
            }
            if (e->type == EN_SPINY || e->type == EN_HAMMER || e->type == EN_BULLET) {
                /* MoveNormalEnemy state $22 -> MoveDefeatedEnemy: downward force $3d / max 3
                 * and horizontal drift at X_Speed = +/-$10 (1.0 px/frame away from the player,
                 * set by SetStun).  A stomped Hammer Bro goes through the same MoveDefeatedEnemy
                 * (EnemyStompedPts: state $20, Y -= 2, Y_Speed / Y_MoveForce / X_Speed all
                 * cleared), so it rises a little and drops straight down; fire/star/shell
                 * floats it away with the drift.  A cannon Bullet Bill uses the same movement
                 * in BulletBillHandler ChkDSte (MoveD_EnemyVertically + MoveEnemyHorizontally):
                 * stomped -> X_Speed 0 falls straight, star/shell -> drifts at 1 px/frame. */
                e->vy += 61.0f / 256.0f; if (e->vy > 3.0f) e->vy = 3.0f;
                e->x += e->vx;
                e->y += e->vy;
                if (e->y > 250.0f) e->active = false;
                continue;
            }
            if (e->upside) {
                if (e->type == EN_BLOOBER || e->type == EN_CHEEP) {
                    /* MoveDefeatedBloober / defeated cheep -> MoveEnemySlowVert: down force $0f
                     * (15/256), max vertical speed 2; the fish / squid only falls (no drift). */
                    e->vy += 0.0586f; if (e->vy > 2.0f) e->vy = 2.0f;
                    e->y += e->vy;
                    if (e->y > 250.0f) e->active = false;
                    continue;
                }
                e->vy += 0.3f; if (e->vy > MAX_FALL) e->vy = MAX_FALL;
                e->x += e->vx;
                float ny = e->y + e->vy;
                if (e->stun) {
                    /* Knocked out of a bumped block (ChkToStunEnemies / SetStun: state 2 without
                     * the "defeated" bit): it tumbles, lands upside-down on the first floor it
                     * meets (landing sets state 3 + the revival timer) and stays there as an
                     * upside-down shell until ReviveStunned lets the koopa crawl out again. */
                    if (e->vy > 0.0f) {
                        float feet_y = ny + (float)e->h;
                        if (solid_px(g, e->x + 2.0f, feet_y) || solid_px(g, e->x + (float)e->w - 2.0f, feet_y)) {
                            int rr = (int)floorf((feet_y - HUD_H) / TS);
                            e->y = (float)(HUD_H + rr * TS - e->h);
                            e->vy = 0.0f; e->vx = 0.0f; e->on_ground = 1;
                            e->state = 3; e->stun = 0; e->timer = SHELL_REVIVE_TICKS;
                            continue;
                        }
                    }
                    e->y = ny;
                    if (e->y > 250.0f) e->active = false;
                    continue;
                }
                /* Defeated (ShellOrBlockDefeat, state bit 5): MoveDefeatedEnemy moves it with
                 * gravity and its knock-back speed.  Defeated enemies ignore block collision
                 * entirely, so they tumble upside-down straight through the floor and are
                 * erased once they have left the bottom of the screen. */
                e->y = ny;
                if (e->y > 250.0f) e->active = false;
                continue;
            }
            /* a squashed goomba (upside = 0) is still a solid body for EnemiesCollision like
             * the original's state 4: other enemies turn around on it and a sliding shell
             * knocks it away */
            enemy_vs_enemies(g, i);
            if (e->upside) continue; /* knocked out by a sliding shell just now */
            e->timer--;
            if (e->type == EN_GOOMBA || e->type == EN_BUZZY) {
                if (e->timer < 15) e->y += 0.0f;
            } else {
                e->vy += 0.3f; e->y += e->vy; e->x += e->vx;
            }
            if (e->timer <= 0) e->active = false;
            continue;
        }
        /* Water enemies (2-2, 7-2): Bloober and the swimming Cheep Cheep of the $17 frenzy;
         * flying Cheep Cheeps of the $14 frenzy (2-3, 7-3, 8-4); Lakitu (4-1, 6-1, 8-2) and its
         * Spiny eggs (state 5); walking Spinies continue through the ground enemy block below. */
        if (e->type == EN_BLOOBER) { update_bloober(g, i, e); continue; }
        if (e->type == EN_CHEEP) { update_cheep(g, i, e); continue; }
        if (e->type == EN_FLY_CHEEP) { update_fly_cheep(e); continue; }
        if (e->type == EN_LAKITU) { update_lakitu(g, e); continue; }
        if (e->type == EN_SPINY && e->state == 5) { update_spiny_egg(g, e); continue; }
        if (e->type == EN_PODOBOO) {
            /* MovePodoboo (9187): while EnemyIntervalTimer (an interval timer: one unit per
             * 21 frames) is non-zero only gravity applies.  When it expires InitPodoboo resets
             * the object to Y_HighPos 2 / Y_Position 2 with timer 1, then the LFSR byte
             * PseudoRandomBitReg+1,x (here the port's RNG) gives Y_MoveForce = byte | $80,
             * EnemyIntervalTimer = (byte & $0f) | 6 (6..21 units = 126..441 frames) and
             * Y_Speed = $f9 (-7).  Gravity is MoveJ_EnemyVertically -> ImposeGravitySprObj:
             * downward force $1c (28/256 px per frame^2), max speed 3; YMF_Dummy is the
             * persistent fractional accumulator (never cleared, also across launches). */
            if (e->timer == 0) {
                /* InitPodoboo + launch (InitVStf clears Y_Speed and Y_MoveForce, not dummy) */
                e->y_high = 2; e->y_pos = 2; e->y_speed = 0; e->y_force = 0; e->state = 0;
                unsigned r = (unsigned)rnd(g) & 0xffu;
                e->y_force = (int)(r | 0x80u);
                e->timer = (int)((r & 0x0fu) | 6u);
                e->y_speed = -7;
            }
            int sum = e->y_dummy + e->y_force;
            e->y_dummy = sum & 0xff;
            int carry = (sum >> 8) & 1;
            int ys = e->y_speed;
            /* ADC Y_Position with A = Y_Speed (8-bit): carry out is the unsigned overflow of
             * (Y_Speed & $ff) + Y_Position + carry; a negative Y_Speed additionally
             * decrements Y_HighPos via $07 = $ff. */
            int u = (ys & 0xff) + e->y_pos + carry;
            e->y_pos = u & 0xff;
            e->y_high += ((ys < 0) ? -1 : 0) + (u >> 8);
            int fsum = e->y_force + 0x1c;
            e->y_force = fsum & 0xff;
            int ys8 = (ys + ((fsum >> 8) & 1)) & 0xff;
            int yss = (ys8 >= 0x80) ? ys8 - 256 : ys8;
            if (yss >= 3 && e->y_force >= 0x80) { ys8 = 3; e->y_force = 0; }
            e->y_speed = (ys8 >= 0x80) ? ys8 - 256 : ys8;
            e->vy = (float)e->y_speed;
            e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
            enemy_vs_enemies(g, i); /* Podoboo ($0c) takes part in EnemiesCollision (ID < $15) */
            continue;
        }
        if (e->type == EN_BOWSER) {
            update_bowser(g, i, e);
            continue;
        }
        if (e->type == EN_BOWSER_FIRE) {
            /* ProcBowserFlame (10324): X_MoveForce -= $40 ($60 in SecondaryHardMode), then
             * X -= 1 + borrow; Y steps 1 px/frame toward its target row. */
            e->anim -= secondary_hard_mode(g) ? 0x60 : 0x40;
            int borrow = (e->anim < 0);
            if (borrow) e->anim += 256;
            e->x -= (float)(1 + borrow);
            if (e->y < e->base_y) e->y += 1.0f;
            else if (e->y > e->base_y) e->y -= 1.0f;
            if (e->x < g->cam_x - 72.0f) e->active = false; /* OffscreenBoundsCheck */
            continue;
        }
        if (e->type == EN_HAMMER) {
            /* ProcHammerBro / HammerBroBGColl / hammer throwing (see above) */
            update_hammer_bro(g, i, e);
            continue;
        }
        if (e->type == EN_PARATROOPA_JUMP && e->state == 0) {
            /* GreenParatroopaJump ($0e, 2-1/3-1/5-1/8-1...): InitJumpGPTroopa (8868) sets
             * MovingDir 2 and X_Speed $f8 (-0.5 px/frame).  RunNormalEnemies runs the
             * collision checks before the movement:
             *   - EnemyToBGCollisionDet -> EnemyJump (12661): when (Y_Speed + 2) >= 3 and
             *     ChkUnderEnemy finds a solid block at the bottom middle (X+8, Y+24) of the
             *     24-px sprite, EnemyLanding -> InitVStf clears Y_Speed / Y_MoveForce, snaps
             *     Y to (Y & $f0) | 8 and sets Y_Speed = $fd (-3) so it hops again;
             *   - EnemyJump -> DoEnemySideCheck (12592): one block probe on the leading edge
             *     at Y+20 (BlockBufferChk_Enemy: X+0 when moving left, X+16 when moving
             *     right) turns it around (RXSpd);
             *   - EnemiesCollision (EnemyTurnAround flips $0e as well).
             * MoveJumpingEnemy (9371) then applies gravity through MoveJ_EnemyVertically ->
             * ImposeGravitySprObj (force $1c = 28/256, max speed 3) and moves horizontally.
             * Unlike a flying paratroopa it stays on the ground, hops to the left and is
             * erased by the generic OffscreenBoundsCheck like any normal enemy, so it never
             * lingers at the left screen edge to walk into the flagpole/castle scene once
             * the camera stops. */
            int ys8 = e->y_speed & 0xff;
            if (((ys8 + 2) & 0xff) >= 3 && solid_px(g, e->x + 8.0f, e->y + 24.0f)) {
                int ny = (((int)floorf(e->y)) & 0xf0) | 8; /* EnemyLanding */
                e->y_pos = ny & 0xff; e->y_high = 1; e->y = (float)ny;
                e->y_speed = 0; e->y_force = 0; /* InitVStf */
                e->y_speed = -3; e->vy = -3.0f; /* jump again */
            }
            int probe_col = (e->vx < 0.0f) ? (int)floorf(e->x / TS)
                                           : (int)floorf((e->x + 16.0f) / TS);
            int probe_row = (int)floorf((e->y + 20.0f - HUD_H) / TS);
            if (game_cell_solid(g, probe_col, probe_row)) {
                e->vx = -e->vx; e->dir = -e->dir; /* RXSpd */
            }
            enemy_vs_enemies(g, i);
            fly_cheep_gravity(e, 0x1c, 3);
            e->vy = (float)e->y_speed;
            e->x += e->vx;
            e->on_ground = solid_px(g, e->x + 8.0f, e->y + 24.0f) ? 1 : 0;
            if (e->y_high >= 2) { e->active = false; continue; }
            continue;
        }
        if (e->type == EN_PARATROOPA && e->state == 0) {
            /* Flying paratroopa ($0f/$10): bob up and down and walk slowly.  No camera clamp:
             * once it drifts 72+ px behind the screen edge OffscreenBoundsCheck (the generic
             * left-edge check at the top of this loop) erases it. */
            e->timer++;
            e->x += e->vx;
            e->y = (float)(e->base_y - 24.0 - 20.0 - 18.0 * sinf((float)e->timer * 0.06f));
            int c = (int)((e->x - (e->vx < 0 ? 2.0f : (float)e->w - 2.0f)) / TS);
            int r = (int)((e->y + e->h * 0.5f - HUD_H) / TS);
            if (game_cell_solid(g, c, r)) { e->vx = -e->vx; e->x += e->vx * 2.0f; }
            /* the flying paratroopa ($10) never turns in EnemyTurnAround, but the enemy it
             * touches does */
            enemy_vs_enemies(g, i);
            continue;
        }

        /* ground enemies: goomba, koopa, buzzy, shell, flying-off koopa, walking Spiny */
        bool shell_type = (e->type == EN_KOOPA_GREEN || e->type == EN_KOOPA_RED || e->type == EN_BUZZY);
        bool is_shell = shell_type && (e->state == 3 || e->state == 4);
        bool is_spiny = (e->type == EN_SPINY);
        if (is_shell) {
            e->w = 14; e->h = 14;
        }
        /* Walking off a ledge: a Spiny falls with MoveD_EnemyVertically's force $3d (61/256,
         * max 3) like the original; the other walkers keep the port's own gravity. */
        if (is_spiny) { e->vy += 61.0f / 256.0f; if (e->vy > 3.0f) e->vy = 3.0f; }
        else { e->vy += 0.32f; if (e->vy > MAX_FALL) e->vy = MAX_FALL; }
        /* horizontal move */
        float nx = e->x + e->vx;
        int dir = e->vx < 0 ? -1 : 1;
        float probe_x = nx + (dir < 0 ? 1.0f : (float)e->w - 1.0f);
        if (solid_px(g, probe_x, e->y + e->h * 0.5f) || solid_px(g, probe_x, e->y + e->h - 2.0f)) {
            e->vx = -e->vx; e->dir = -dir;
            nx = e->x;
        }
        /* red koopa / shell stops at ledges? Red koopa turns around at ledges */
        if (!is_shell && e->type == EN_KOOPA_RED && e->on_ground) {
            float ahead_x = dir < 0 ? nx : nx + (float)e->w;
            if (!solid_px(g, ahead_x, e->y + e->h + 2.0f)) { e->vx = -e->vx; e->dir = -dir; nx = e->x; }
        }
        e->x = nx;
        /* vertical move */
        int was_ground = e->on_ground;
        float ny = e->y + e->vy;
        if (e->vy > 0) {
            float feet_y = ny + (float)e->h;
            bool land = solid_px(g, e->x + 2.0f, feet_y) || solid_px(g, e->x + (float)e->w - 2.0f, feet_y);
            if (land) {
                int rr = (int)floorf((feet_y - HUD_H) / TS);
                e->y = (float)(HUD_H + rr * TS - e->h);
                e->vy = 0; e->on_ground = 1;
                /* ProcEnemyDirection: a falling Spiny that just landed again turns toward the
                 * player (unless FrameCounter & 7 == 0) and walks at 0.5 px/frame. */
                if (is_spiny && !was_ground) spiny_land_direction(g, e);
            } else { e->y = ny; e->on_ground = 0; }
        } else if (e->vy < 0) {
            if (solid_px(g, e->x + 2.0f, ny) || solid_px(g, e->x + (float)e->w - 2.0f, ny)) {
                e->vy = 0;
            } else e->y = ny;
        } else {
            e->on_ground = solid_px(g, e->x + 2.0f, e->y + (float)e->h + 1.0f) ||
                           solid_px(g, e->x + (float)e->w - 2.0f, e->y + (float)e->h + 1.0f);
        }
        if (is_shell) {
            if (e->state == 3) {
                /* ReviveStunned: when EnemyIntervalTimer expires the untouched shell is left alone
                 * and the koopa crawls back out: state 0, a pseudo-random walking direction taken
                 * from FrameCounter bit 0 and RevivedXSpeed (+0.5 or -0.5 px/frame).  Kicking the
                 * shell (state 4, handled in player_enemy_collisions) makes it slide instead. */
                e->timer--;
                if (e->timer <= 0) {
                    int rdir = (g->tick & 1) ? -1 : 1;
                    int nh = (e->type == EN_BUZZY) ? 16 : 24;
                    e->y -= (float)(nh - 14);
                    e->state = 0; e->upside = 0;
                    e->w = 14; e->h = nh;
                    e->vx = 0.5f * (float)rdir; e->dir = rdir;
                    e->timer = 0; e->vy = 0.0f;
                }
            }
        }
        /* EnemiesCollision: turn around on other walking enemies, and a sliding shell
         * (state 4) knocks out whatever it runs into (see enemy_vs_enemies) */
        enemy_vs_enemies(g, i);
        if (e->y > 260.0f) e->active = false;
    }
    /* Enemy stream frenzy $14 (InitFlyingCheepCheep): while FlyingCheepCheep is the active
     * frenzy buffer, each time FrenzyEnemyTimer is 0 a fish appears in the first free slot 0..2
     * (0..3 in SecondaryHardMode) below the screen; the timer is reloaded from FlyCCTimerData
     * even when no slot is free.  Spawning after the movement loop keeps the new fish at
     * Y_Position $f8 / X_Speed as set for its spawn frame, like the original's loader. */
    if (g->frenzy_buf == 20) spawn_fly_cheep_frenzy(g);
    /* Enemy stream frenzy $12 (LakituAndSpinyHandler): a live Lakitu sets the buffer every frame
     * in update_lakitu; the handler is attempted each frame and acts once the 128-frame
     * FrenzyEnemyTimer expires (Spiny egg or, after seven expiry ticks without a Lakitu, a new
     * Lakitu at the right screen edge). */
    if (g->frenzy_buf == 18) lakitu_spiny_handler(g);
}

/* ------------------------------------------------------------------ platforms */

/* Top of the platform box the rider stands on: for small lifts the original has two boxes,
 * one at Enemy_Y_Position and one at (Y + $80) & $ff; col_flag remembers which one
 * (PlayerPosSPlatData: flag 2 = box at Y, flag 1 = box at Y + $80). */
static float platform_top_y(const Platform *pl) {
    if (pl->small) {
        int b = (pl->col_flag == 1) ? 1 : 0;
        return (float)(((int)pl->y + (b ? 128 : 0)) & 0xFF);
    }
    return pl->y;
}

/* Stop riding the current platform and clear its saved collision box flag. */
static void release_ride(Game *g) {
    Player *p = &g->p;
    if (p->ride > 0 && p->ride <= 8) g->platforms[p->ride - 1].col_flag = 0;
    p->ride = 0;
}

/* ---- balance / drop platforms: original ImposeGravity (7704), StopPlatforms (10873),
 *      InitPlatformFall (10860), PlatformFall (10879), PositionPlayerOnVPlat (11846),
 *      DrawEraseRope (10746) / SetupPlatformRope (10806), DropPlatform (10952). ---- */

/* Screen Y of an object with 8-bit Y_Position and Y_HighPos: (Y_HighPos - 1) * 256 + Y. */
static float plat_screen_y(const Platform *pl) {
    return (float)(((pl->y_high - 1) << 8) + pl->ypos);
}

/* ImposeGravity (7704) for a platform: YMF_Dummy += MoveForce, Y += Y_Speed + carry,
 * Y_HighPos += carry (+ -1 while moving up), MoveForce += down_force, Y_Speed += carry, then
 * clamp to max_spd when the fraction is >= $80.  With dir != 0 (MovePlatformUp) the upward
 * force up_force is subtracted from MoveForce / Y_Speed afterwards and the negated speed is
 * clamped to -max_spd while MoveForce < $80; MovePlatformDown passes dir 0. */
static void plat_impose_gravity(Platform *pl, int dir, int down_force, int up_force, int max_spd) {
    int sum = pl->y_dummy + pl->y_force;
    pl->y_dummy = sum & 0xff;
    int carry = (sum >> 8) & 1;
    int neg = (pl->y_speed >= 0x80) ? -1 : 0;
    int pos = pl->ypos + pl->y_speed + carry;
    pl->ypos = pos & 0xff;
    pl->y_high = (pl->y_high + ((pos >> 8) & 1) + neg) & 0xff;
    int fs = pl->y_force + down_force;
    pl->y_force = fs & 0xff;
    int sp = (pl->y_speed + ((fs >> 8) & 1)) & 0xff;
    pl->y_speed = sp;
    int ssp = (sp >= 0x80) ? sp - 256 : sp;
    if (ssp >= max_spd && pl->y_force >= 0x80) { pl->y_speed = max_spd; pl->y_force = 0; }
    if (dir) {
        int d = pl->y_force - up_force;
        int borrow = d < 0;
        pl->y_force = d & 0xff;
        sp = (pl->y_speed - borrow) & 0xff;
        pl->y_speed = sp;
        int ssp2 = (sp >= 0x80) ? sp - 256 : sp;
        if (ssp2 < -max_spd && pl->y_force < 0x80) {
            pl->y_speed = (256 - max_spd) & 0xff;
            pl->y_force = 0xff;
        }
    }
    pl->y = plat_screen_y(pl);
}

/* StopPlatforms (10873): InitVStf (Y_Speed = Y_MoveForce = 0) for both platforms. */
static void plat_stop_pair(Platform *act, Platform *pas) {
    act->y_speed = 0; act->y_force = 0;
    if (pas) { pas->y_speed = 0; pas->y_force = 0; }
}

/* PositionPlayerOnVPlat (11846): only with Y_HighPos == 1, put the player 32 px above the
 * platform top (Player_Y_Position = Enemy_Y_Position - $20) and clear his vertical speed. */
static void position_player_on_vplat(Game *g, const Platform *on) {
    if (on->y_high != 1) return;
    g->p.y = (float)on->ypos - (float)player_h(g);
    g->p.vy = 0.0f;
}

static void erase_platform(Game *g, int i) {
    Platform *pl = &g->platforms[i];
    if (g->p.ride == i + 1) { g->p.ride = 0; g->p.on_ground = 0; }
    pl->col_flag = 0;
    pl->active = false;
}

/* OffscreenBoundsCheck (11006) for the large platform objects: 72 px beyond either edge. */
static bool plat_offscreen(const Game *g, const Platform *pl) {
    return pl->x < g->cam_x - 72.0f || pl->x > g->cam_x + 255.0f + 72.0f;
}

/* InitPlatformFall (10860): the rope snaps: a floatey number control 6 (+1000 points) at
 * the player's position, MovingDir = 1 (the falling flag, port field phase) and StopPlatforms. */
static void init_platform_fall(Game *g, int i) {
    Platform *act = &g->platforms[i];
    Platform *pas = (act->pair >= 0 && act->pair < 8) ? &g->platforms[act->pair] : NULL;
    add_floatey(g, g->p.x, player_box_top(g), 6);
    act->phase = 1;
    plat_stop_pair(act, pas);
}

/* BalancePlatform (10667) for slot i.  The passive slot only checks Y_HighPos == 3; the
 * active slot runs CheckBalPlatform: PlatformFall when the fall flag is set, otherwise
 * ChkForFall (both platforms vs the rope top $2d), ChkToMoveBalPlat (the platform the player
 * stands on goes down, the other way up, or with no rider the momentum decays), then
 * DoOtherPlatform moves the passive partner by the opposite delta, positions the rider and
 * draws/erases the rope. */
static void update_balance_platform(Game *g, int i) {
    Platform *act = &g->platforms[i];
    if (act->y_high == 3) { erase_platform(g, i); return; }
    if (!act->is_active) {
        if (plat_offscreen(g, act)) erase_platform(g, i);
        return;
    }
    Platform *pas = (act->pair >= 0 && act->pair < 8) ? &g->platforms[act->pair] : NULL;
    if (!pas || !pas->active) {
        /* partner gone: nothing left to balance against, only the fall keeps going */
        if (act->phase != 0) plat_impose_gravity(act, 0, 0x20, 0, 3);
        if (plat_offscreen(g, act)) erase_platform(g, i);
        return;
    }
    /* PlatformCollisionFlag[active]: which platform of the pair the player stands on
     * (LargePlatformCollision tests the passive box first, then the active box). */
    int flag = 0;
    if (g->p.ride == i + 1) flag = i + 1;
    else if (g->p.ride == act->pair + 1) flag = act->pair + 1;

    if (act->phase != 0) {
        /* PlatformFall (10879): MoveFallingPlatform (force $20, max 3) on the active platform
         * and then on the passive one; the rider is positioned on whichever carries him. */
        plat_impose_gravity(act, 0, 0x20, 0, 3);
        plat_impose_gravity(pas, 0, 0x20, 0, 3);
        if (flag) position_player_on_vplat(g, &g->platforms[flag - 1]);
        if (plat_offscreen(g, act)) erase_platform(g, i);
        return;
    }

    if (act->ypos <= 0x2d) {
        /* ChkForFall (10684): the active platform reached the rope top.  With the player on
         * the passive platform the rope snaps, otherwise the active platform is pushed back
         * to $2f and both stop (no DoOtherPlatform: StopPlatforms returns to the caller). */
        if (flag == act->pair + 1) { init_platform_fall(g, i); if (plat_offscreen(g, act)) erase_platform(g, i); return; }
        act->ypos = 0x2f;
        act->y = plat_screen_y(act);
        plat_stop_pair(act, pas);
        if (plat_offscreen(g, act)) erase_platform(g, i);
        return;
    }
    if (pas->ypos <= 0x2d) {
        /* ChkOtherForFall (10698): the passive platform reached the rope top. */
        if (flag == i + 1) { init_platform_fall(g, i); if (plat_offscreen(g, act)) erase_platform(g, i); return; }
        pas->ypos = 0x2f;
        pas->y = plat_screen_y(pas);
        plat_stop_pair(act, pas);
        if (plat_offscreen(g, act)) erase_platform(g, i);
        return;
    }
    /* ChkToMoveBalPlat (10708) */
    int dir;
    if (flag) {
        dir = (flag == i + 1) ? 0 : 1;              /* ColFlg: beq PlatDn, else PlatUp */
    } else {
        int fs = act->y_force + 5;                  /* force + $05, carry joins the speed */
        int sp = (act->y_speed + ((fs >> 8) & 1)) & 0xff;
        if (sp & 0x80) dir = 0;                     /* bmi PlatDn */
        else if (sp != 0) dir = 1;                  /* bne PlatUp */
        else if ((fs & 0xff) < 0x0b) dir = 2;       /* cmp #$0b; bcc PlatSt */
        else dir = 1;
    }
    int old_ya = act->ypos;
    if (dir == 0) plat_impose_gravity(act, 0, 5, 10, 3);     /* MovePlatformDown */
    else if (dir == 1) plat_impose_gravity(act, 1, 5, 10, 3); /* MovePlatformUp */
    else plat_stop_pair(act, pas);                           /* StopPlatforms */
    /* DoOtherPlatform (10733): the passive partner moves by the opposite of the active
     * delta (8-bit only: its Y_HighPos is left untouched), then the rider is positioned. */
    int diff = (old_ya - act->ypos) & 0xff;
    pas->ypos = (pas->ypos + diff) & 0xff;
    pas->y = plat_screen_y(pas);
    if (flag) position_player_on_vplat(g, &g->platforms[flag - 1]);
    /* DrawEraseRope (10746): only while the active platform is moving.  Active column: row
     * Y>>3 while moving down (rope tiles written, the rope grows), row (Y+8)>>3 while moving
     * up (blank tiles, the rope is erased).  Passive column (speed inverted): row Y>>3 while
     * the active platform moves up (rope tiles, because the passive one moves down), row
     * (Y+8)>>3 while it moves down (blank). */
    if (((act->y_speed | act->y_force) & 0xff) != 0) {
        int up = (act->y_speed & 0x80) != 0;
        if (act->rope >= 0 && act->rope < g->nropes) {
            int row = (up ? ((act->ypos + 8) & 0xff) : act->ypos) >> 3;
            g->ropes[act->rope].row[row] = up ? 2 : 1;
        }
        if (pas->rope >= 0 && pas->rope < g->nropes) {
            int row = (up ? pas->ypos : ((pas->ypos + 8) & 0xff)) >> 3;
            g->ropes[pas->rope].row[row] = up ? 1 : 2;
        }
    }
    if (plat_offscreen(g, act)) erase_platform(g, i);
}

/* DropPlatform (10952) / InitDropPlatform (8900): stands still until the player stands on
 * it, then MoveDropPlatform (force $7f, max 2) moves it down and PositionPlayerOnVPlat
 * keeps the player on top.  OffscreenBoundsCheck erases it when it leaves the screen. */
static void update_drop_platform(Game *g, int i) {
    Platform *pl = &g->platforms[i];
    if (pl->y_high == 3) { erase_platform(g, i); return; }
    if (g->p.ride == i + 1) {
        plat_impose_gravity(pl, 0, 0x7f, 0, 2);
        position_player_on_vplat(g, pl);
    }
    if (plat_offscreen(g, pl)) erase_platform(g, i);
}

static void update_platforms(Game *g) {
    for (int i = 0; i < 8; i++) {
        Platform *pl = &g->platforms[i];
        if (!pl->active) continue;
        pl->prev_x = pl->x; pl->prev_y = pl->y;
        if (pl->mode == 5) { update_balance_platform(g, i); continue; }
        if (pl->mode == 6) { update_drop_platform(g, i); continue; }
        if (pl->mode == 2) {
            /* RightPlatform ($2a, cloud areas): RightPlatform (10962) sets Enemy_X_Speed = $10
             * (1 px/frame to the right) once the player stands on it and never clears it; before
             * that the platform stands still.  PositionPlayerOnHPlat moves the player with it. */
            if (g->p.ride == i + 1) pl->moving = 1;
            if (pl->moving) pl->x += 1.0f;
            continue;
        }
        if (pl->mode == 3 || pl->mode == 4) {
            /* MoveLiftPlatforms (10982): dummy (8-bit) += MoveForce, carry and Y_Speed move Y.
             * LargeLiftDown ($27): MoveForce $f0, Y_Speed 0   -> down 15 px in 16 frames.
             * LargeLiftUp   ($26): MoveForce $10, Y_Speed $ff -> up   15 px in 16 frames.
             * There is no reversal and no end: Enemy_Y_Position is a single byte, so the lift
             * wraps around endlessly (down: 255 -> 0 at the top of the screen; up: 0 -> 255 at
             * the bottom) and keeps coming back, exactly like the original (a player riding it
             * is positioned relative to the smart platform Y, PositionPlayerOnVPlat, so he
             * rides through the wrap too).  The lift is erased only by OffscreenBoundsCheck
             * once it is 72 px past the left or right screen edge (Enemy_X < ScreenLeft - 72
             * or >= ScreenRight + 72), never because of its Y. */
            int mf = (pl->mode == 3) ? 0xF0 : 0x10;
            int ys = (pl->mode == 3) ? 0 : -1;
            int sum = pl->phase + mf;
            pl->phase = sum & 0xFF;
            int carry = (sum >> 8) & 1;
            int ny = ((int)pl->y + ys + carry) & 0xFF; /* 8-bit Enemy_Y_Position wrap */
            pl->y = (float)ny;
            if (pl->x < g->cam_x - 72.0f || pl->x > g->cam_x + 255.0f + 72.0f) {
                if (g->p.ride == i + 1) { g->p.ride = 0; g->p.on_ground = 0; }
                pl->col_flag = 0;
                pl->active = false;
            }
            continue;
        }
        if (pl->mode == 0) {
            /* Vertical platform ($25): YMovingPlatform (10896) + ImposeGravity (7704).
             * While speed and movement force are both zero and the platform is above its top
             * bound it creeps down 1 px every eighth frame; otherwise it falls while above the
             * centre bound and rises while below it (downward force 5, upward force 10, max
             * speed 3).  The 16-bit fractional position lives in y_dummy / y_force exactly
             * like SprObject_YMF_Dummy / SprObject_Y_MoveForce. */
            int arg;
            if (((pl->y_speed | pl->y_force) & 0xff) == 0) {
                pl->y_dummy = 0;
                if (pl->ypos < pl->y_top) {
                    if ((g->tick & 7) == 0) pl->ypos = (pl->ypos + 1) & 0xff;
                    pl->y = (float)pl->ypos;
                    goto vert_bounds;
                }
                arg = (pl->ypos < pl->y_center) ? 0 : 1;
            } else {
                arg = (pl->ypos < pl->y_center) ? 0 : 1;
            }
            int s = pl->y_dummy + pl->y_force;
            pl->y_dummy = s & 0xff;
            int carry = (s >> 8) & 1;
            int ys = pl->y_speed;
            pl->ypos = (pl->ypos + ys + carry) & 0xff;
            int mf2 = pl->y_force + 5;
            pl->y_force = mf2 & 0xff;
            ys = (ys + ((mf2 >> 8) & 1)) & 0xff;
            int sys = (ys >= 0x80) ? ys - 256 : ys;
            if (sys >= 3 && pl->y_force >= 0x80) { ys = 3; pl->y_force = 0; }
            if (arg) {
                int d = pl->y_force - 0x0a;
                int borrow = (d < 0);
                pl->y_force = d & 0xff;
                ys = (ys - borrow) & 0xff;
                sys = (ys >= 0x80) ? ys - 256 : ys;
                if (sys < -3 && pl->y_force < 0x80) { ys = 0xfd; pl->y_force = 0xff; }
            }
            pl->y_speed = ys;
            pl->y = (float)pl->ypos;
        vert_bounds:
            if (pl->x < g->cam_x - 72.0f || pl->x > g->cam_x + 255.0f + 72.0f) {
                if (g->p.ride == i + 1) { g->p.ride = 0; g->p.on_ground = 0; }
                pl->active = false;
            }
            continue;
        }
        if (pl->mode == 1) {
            /* Horizontal platform ($28): XMovingPlatform (10927) = XMoveCntr_Platform +
             * MoveWithXMCntrs.  Every fourth frame the secondary counter walks 0..$0e or
             * $0e..0 (primary bit 0 clear: up; set: down); when it hits the end the primary
             * counter increments (bit 1 = moving right).  Each frame the platform moves by
             * +/-secondary/16 px (4.4 fixed point in MoveObjectHorizontally), so it travels
             * 13.125 px left of its data X and back in a 224-frame cycle. */
            if ((g->tick & 3) == 0) {
                if ((pl->prim & 1) == 0) {
                    if (pl->sec == 0x0e) pl->prim = (pl->prim + 1) & 0xff;
                    else pl->sec++;
                } else {
                    if (pl->sec == 0) pl->prim = (pl->prim + 1) & 0xff;
                    else pl->sec--;
                }
            }
            int spd = (pl->prim & 2) ? pl->sec : -pl->sec;
            pl->xacc += spd;
            int off = (pl->xacc >= 0) ? (pl->xacc / 16) : -(((-pl->xacc) + 15) / 16);
            pl->x = pl->base_x + (float)off;
            if (pl->x < g->cam_x - 72.0f || pl->x > g->cam_x + 255.0f + 72.0f) {
                if (g->p.ride == i + 1) { g->p.ride = 0; g->p.on_ground = 0; }
                pl->active = false;
            }
            continue;
        }
    }
}

/* Landing on one box of a balance or drop platform (LargePlatformCollision 11709 ->
 * CheckPlayerVertical 11867 -> ProcLPlatCollisions): the box only exists while Y_HighPos == 1
 * and its top is on screen; CheckPlayerVertical skips the whole collision while the player's
 * 32-px box top is off screen (below $d0 = 208, or above the top); the top collision needs
 * the player's feet 0..5 px below the box top (ChkForTopCollision: diff < 6, Y_Speed >= 0). */
static bool plat_box_landing(const Platform *bx, float px, float py, float prev_feet) {
    if (bx->y_high != 1) return false;
    float top = (float)bx->ypos;
    if (py - 32.0f < 0.0f || py - 32.0f >= 208.0f) return false;
    if (top < 32.0f || top >= 240.0f) return false;
    if (!(px + 12.0f > bx->x && px < bx->x + (float)bx->w)) return false;
    return prev_feet <= top + 2.0f && py >= top;
}

/* Returns the index of the moving lift the feet just landed on, or -1. */
static int platform_landing(Game *g, float px, float py, float prev_feet) {
    for (int i = 0; i < 8; i++) {
        Platform *pl = &g->platforms[i];
        if (!pl->active) continue;
        if (pl->mode == 5) {
            /* Balance pair: only the active slot's collision code exists (LargePlatformCollision
             * leaves at once for the passive slot, state < 0); it tests the passive box first,
             * then its own box, and stores the offset of the box that collided. */
            if (!pl->is_active || pl->pair < 0) continue;
            Platform *pas = &g->platforms[pl->pair];
            if (pas->active && plat_box_landing(pas, px, py, prev_feet)) return pl->pair;
            if (plat_box_landing(pl, px, py, prev_feet)) return i;
            continue;
        }
        if (pl->mode == 6) {
            if (plat_box_landing(pl, px, py, prev_feet)) return i;
            continue;
        }
        if (pl->small) {
            /* SmallPlatformCollision (11743) / ChkForTopCollision (11793): two 24x6 boxes,
             * at Y and (Y + $80) & $ff.  A box whose top is above the status bar (Y < $20) is
             * skipped, and CheckPlayerVertical skips the whole collision while the player's
             * 32-px box top is at $d0 (208) or below; landing on a box at by puts the box top
             * at by - 32, so both restrictions mean by in $20..$ef (32..239).  The landing
             * itself triggers when the player's box overlaps the lift box and his feet are
             * 0..5 px below the box top while moving down (feet - by < 6): the original then
             * snaps him onto the box top (at its position after MoveLiftPlatforms), so a fast
             * fall or a descending box still catches him (max fall 4.8 < 6). */
            if (px + 12.0f <= pl->x || px >= pl->x + (float)pl->w) continue;
            for (int b = 0; b < 2; b++) {
                int by = ((int)pl->y + (b ? 128 : 0)) & 0xFF;
                if (by < 32 || by >= 240) continue;
                float diff = py - (float)by;
                if (diff >= 0.0f && diff < 6.0f) {
                    pl->col_flag = b ? 1 : 2; /* PlayerPosSPlatData index: 2 -> $00, 1 -> $80 */
                    return i;
                }
            }
            continue;
        }
        /* LargePlatformCollision -> CheckPlayerVertical: the player no longer collides with a
         * large lift once his 32-px box top is at $d0 (208, the bottom of the screen): the
         * lift carries its rider only while there is floor under him on screen; past that the
         * player drops off and falls to his death (the lift itself keeps cycling).  A landing
         * puts the box top at pl->y - 32, so this is the same as pl->y >= 240. */
        if ((pl->mode == 3 || pl->mode == 4) && pl->y >= 240.0f) continue;
        if (px + 12.0f > pl->x && px < pl->x + (float)pl->w) {
            if (prev_feet <= pl->y + 2.0f && py >= pl->y) return i;
        }
    }
    return -1;
}

/* ProcSPlatCollisions (11779) for the small lifts of 2-4/5-4: besides landing on top, the
 * original 24x6 boxes (Y and (Y+$80)&$ff) also block the player horizontally when his box
 * overlaps them only shallowly (PlatformSideCollisions + ImpedePlayerMove, 11816/12318:
 * left side when player_right - plat_left < 8, right side when plat_right - player_left < 9;
 * vx is zeroed and the player nudged 1 px out), and a rising player whose feet are in the top
 * 4 px of a box has his jump killed (Y_Speed = 1) so he drops onto the box top.  Landing
 * itself is handled by platform_landing / move_player_y. */
static void small_lift_collisions(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    float feet = p->y + (float)h;
    float btop = player_box_top(g);
    if (btop < 0.0f || btop >= 208.0f) return; /* CheckPlayerVertical (11867) */
    float py0 = feet - ((h == PLAYER_H_BIG) ? 24.0f : 12.0f);
    float px0 = p->x, px1 = p->x + (float)PLAYER_W_SMALL;
    for (int i = 0; i < 8; i++) {
        Platform *pl = &g->platforms[i];
        if (!pl->active || !pl->small || p->ride == i + 1) continue;
        for (int b = 0; b < 2; b++) {
            int by = ((int)pl->y + (b ? 128 : 0)) & 0xFF;
            if (by < 32 || by >= 240) continue;
            if (px1 < pl->x || px0 > pl->x + (float)pl->w) continue;
            if (feet < (float)by || py0 > (float)by + 6.0f) continue;
            float diff = feet - (float)by;
            if (diff < 4.0f && p->vy < 0.0f) { p->vy = 1.0f; continue; }
            if (diff < 6.0f && p->vy >= 0.0f) continue; /* top: platform_landing handles it */
            if (px1 - pl->x < 8.0f) {
                if (p->vx >= 0.0f) { p->vx = 0.0f; p->x -= 1.0f; }
            } else if (pl->x + (float)pl->w - px0 < 9.0f) {
                if (p->vx < 1.0f) { p->vx = 0.0f; p->x += 1.0f; }
            }
        }
    }
}

/* ProcLPlatCollisions (11782) for the large platforms that have only top-landing in
 * platform_landing (modes 0..4: $25 vertical, $28 horizontal, $2a RightPlatform, $26/$27 large
 * lifts).  In the original every large platform uses LargePlatformCollision with bounding box
 * control 5/6 (w x 13: BoundBoxCtrlData {00,00,20,0d} / {00,00,30,0d}) and the player's real
 * 32-px-box-relative bounding box: big 12x24 (top at feet-24), small 12x12 (top at feet-12,
 * inset 1 px each side), big crouching 12x12.  Besides landing on top (move_player_y) this
 * gives the cloud platform ($2a) the original underside and side collisions:
 *   - rising into the underside: when the platform bottom - player top is 0..3 px and
 *     Player_Y_Speed < 0, the jump is killed (Y_Speed = 1) so the player bonks the cloud
 *     instead of passing through it (the fast sweep against tunnelling is in move_player_y);
 *   - PlatformSideCollisions (11816): with the boxes overlapping and not landing on top,
 *     player_right - plat_left < 8 pushes the player left, plat_right - player_left < 9
 *     pushes him right (ImpedePlayerMove: zero X speed and nudge 1 px out). */
static void large_platform_collisions(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    float feet = p->y + (float)h;
    float btop = player_box_top(g);
    if (btop < 0.0f || btop >= 208.0f) return; /* CheckPlayerVertical (11867) */
    bool big = p->power > 0;
    float pleft = p->x + (big ? 0.0f : 1.0f);
    float pright = p->x + (big ? 12.0f : 11.0f);
    float ptop = feet - ((big && !p->crouch) ? 24.0f : 12.0f);
    for (int i = 0; i < 8; i++) {
        Platform *pl = &g->platforms[i];
        if (!pl->active || pl->small || pl->mode > 4 || p->ride == i + 1) continue;
        float py0 = pl->y, py1 = pl->y + 13.0f;
        float px0 = pl->x, px1 = pl->x + (float)pl->w;
        if (pright < px0 || pleft > px1) continue;
        if (ptop > py1 || feet < py0) continue;
        float dbot = py1 - ptop;
        if (dbot >= 0.0f && dbot < 4.0f && p->vy < 0.0f) { p->vy = 1.0f; continue; }
        float dtop = feet - py0;
        if (dtop >= 0.0f && dtop < 6.0f && p->vy >= 0.0f) continue; /* top: platform_landing */
        if (pright - px0 < 8.0f) {
            if (p->vx >= 0.0f) { p->vx = 0.0f; p->x -= 1.0f; }
        } else if (px1 - pleft < 9.0f) {
            if (p->vx < 1.0f) { p->vx = 0.0f; p->x += 1.0f; }
        }
    }
}

/* ProcLPlatCollisions (11782) for the balance and drop platform boxes ($24/$29, bounding box
 * control 5/6: [X, X + 32/48] x [Y, Y + 13]): a rising player whose feet are inside the top
 * 4 px of a box has his jump killed (Y_Speed = 1), and PlatformSideCollisions (11816) +
 * ImpedePlayerMove (12318) block the player horizontally with the same 8/9-px thresholds as
 * the small lifts.  Landing on top is handled by platform_landing / move_player_y. */
static void balance_drop_collisions(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    float feet = p->y + (float)h;
    float btop = player_box_top(g);
    if (btop < 0.0f || btop >= 208.0f) return; /* CheckPlayerVertical (11867) */
    /* player bbox height: BoundBoxCtrlData small [Y+8, Y+32] = 24 px, big/crouch [Y+20, Y+32] = 12 px */
    float py0 = feet - ((p->power > 0) ? 12.0f : 24.0f);
    float px0 = p->x, px1 = p->x + (float)PLAYER_W_SMALL;
    for (int i = 0; i < 8; i++) {
        Platform *pl = &g->platforms[i];
        if (!pl->active) continue;
        int boxes[2], nb = 0;
        if (pl->mode == 5) {
            if (!pl->is_active || pl->pair < 0) continue;
            if (g->platforms[pl->pair].active) boxes[nb++] = pl->pair;
            boxes[nb++] = i;
        } else if (pl->mode == 6) {
            boxes[nb++] = i;
        } else continue;
        for (int b = 0; b < nb; b++) {
            int bi = boxes[b];
            Platform *bx = &g->platforms[bi];
            if (bx->y_high != 1 || p->ride == bi + 1) continue;
            float by = (float)bx->ypos;
            if (by < 32.0f || by >= 240.0f) continue;
            if (px1 < bx->x || px0 > bx->x + (float)bx->w) continue;
            if (feet < by || py0 > by + 13.0f) continue;
            float diff = feet - by;
            if (diff < 4.0f && p->vy < 0.0f) { p->vy = 1.0f; continue; }
            if (diff < 6.0f && p->vy >= 0.0f) continue; /* top: platform_landing handles it */
            if (px1 - bx->x < 8.0f) {
                if (p->vx >= 0.0f) { p->vx = 0.0f; p->x -= 1.0f; }
            } else if (bx->x + (float)bx->w - px0 < 9.0f) {
                if (p->vx < 1.0f) { p->vx = 0.0f; p->x += 1.0f; }
            }
        }
    }
}

/* ------------------------------------------------------------------ items/fireballs */

static void spawn_fireball(Game *g) {
    Player *p = &g->p;
    if (p->power < 2 || p->fire_cd > 0) return;
    int count = 0;
    Fireball *slot = NULL;
    for (int i = 0; i < MAX_FIREBALLS; i++) {
        if (g->fireballs[i].active) count++;
        else if (!slot) slot = &g->fireballs[i];
    }
    if (count >= 2 || !slot) return;
    slot->active = true;
    slot->x = p->x + (p->facing > 0 ? 10.0f : -6.0f);
    slot->y = p->y + (p->power > 0 ? (p->crouch ? 10.0f : 12.0f) : 4.0f);
    slot->vx = p->facing > 0 ? 3.8f : -3.8f;
    slot->vy = 1.5f;
    slot->bounces = 0; slot->timer = 200; slot->explode = 0;
    p->fire_cd = 18;
    sfx(g, SND_FIREBALL);
}

static void update_items(Game *g) {
    for (int i = 0; i < MAX_ITEMS; i++) {
        Item *it = &g->items[i];
        if (!it->active) continue;
        if (it->emerge > 0) {
            /* GrowThePowerUp: every fourth frame (FrameCounter & 3 == 0) the power-up rises
             * one pixel.  While emerging it keeps the background priority bit ($20) and is
             * drawn before the grid (see draw_play), so the block it came from hides its
             * lower part: it visibly grows out of the block instead of appearing on top of
             * it.  After 17 steps its bottom sits flush with the block top; the priority bit
             * is dropped (state $80), moving power-ups roll off at Enemy_X_Speed $10 =
             * 1 px/frame and the stationary fire flower stays there. */
            if ((g->tick & 3) == 0) {
                it->y -= 1.0f;
                it->emerge--;
                if (it->emerge == 0 && it->kind != ITEM_FLOWER) {
                    it->vx = 1.0f * (float)(it->dir ? it->dir : 1);
                }
            }
            continue;
        }
        if (it->kind == ITEM_FLOWER) continue; /* stationary */
        it->vy += 0.32f; if (it->vy > MAX_FALL) it->vy = MAX_FALL;
        float nx = it->x + it->vx;
        if (solid_px(g, nx + (it->vx < 0 ? 0.0f : (float)it->w - 1.0f), it->y + 8.0f)) {
            it->vx = -it->vx; it->dir = -it->dir; nx = it->x;
        }
        it->x = nx;
        float ny = it->y + it->vy;
        if (it->vy > 0) {
            float feet = ny + (float)it->h;
            if (solid_px(g, it->x + 2.0f, feet) || solid_px(g, it->x + (float)it->w - 2.0f, feet)) {
                int rr = (int)floorf((feet - HUD_H) / TS);
                it->y = (float)(HUD_H + rr * TS - it->h);
                it->vy = 0; it->on_ground = 1;
            } else { it->y = ny; it->on_ground = 0; }
        } else it->y = ny;
        if (it->y > 260.0f) it->active = false;
    }
}

/* InitFireballExplode: a fireball that hits a wall, a ceiling or lands a second time starts
 * the 6-frame explosion (4 sprites of tiles $68/$67/$66, see DrawExplosion_Fireball) and
 * plays the bump sound; the explosion itself is animated in update_fireballs. */
static void explode_fireball(Game *g, Fireball *f, bool sound) {
    /* rendered as 6 frames (tiles $68,$68,$67,$67,$66,$66); removed when the counter hits 0 */
    f->explode = 6;
    f->vx = 0.0f; f->vy = 0.0f;
    if (sound) sfx(g, SND_BUMP);
}

static void update_fireballs(Game *g) {
    for (int i = 0; i < MAX_FIREBALLS; i++) {
        Fireball *f = &g->fireballs[i];
        if (!f->active) continue;
        if (f->explode > 0) {
            f->explode--;
            if (f->explode <= 0) f->active = false;
            continue;
        }
        f->timer--;
        if (f->timer <= 0) { f->active = false; continue; }
        float nx = f->x + f->vx;
        if (solid_px(g, nx + (f->vx < 0 ? 0.0f : 7.0f), f->y + 4.0f)) {
            explode_fireball(g, f, true); /* wall */
            continue;
        }
        f->x = nx;
        f->vy += 0.25f; if (f->vy > 4.0f) f->vy = 4.0f;
        float ny = f->y + f->vy;
        if (f->vy > 0 && (solid_px(g, f->x + 1.0f, ny + 7.0f) || solid_px(g, f->x + 5.0f, ny + 7.0f))) {
            int rr = (int)floorf((ny + 7.0f - HUD_H) / TS);
            f->y = (float)(HUD_H + rr * TS - 8.0f);
            /* first landing: bounce silently (FireballBouncingFlag is set); the next landing
             * explodes (InitFireballExplode); the flag is cleared while flying over a gap */
            if (f->bounces >= 1) { explode_fireball(g, f, true); continue; }
            f->vy = -2.8f; f->bounces = 1;
        } else if (f->vy < 0 && (solid_px(g, f->x + 1.0f, ny) || solid_px(g, f->x + 5.0f, ny))) {
            explode_fireball(g, f, true); /* ceiling */
            continue;
        } else {
            f->y = ny;
        }
        /* ClearBounceFlag: no block right under the fireball -> a later landing bounces again */
        if (f->bounces && !solid_px(g, f->x + 4.0f, f->y + 10.0f)) f->bounces = 0;
        if (f->x < g->cam_x - 16.0f || f->x > g->cam_x + SCREEN_W + 16.0f) f->active = false;
    }
}

static void collect_item(Game *g, Item *it) {
    Player *p = &g->p;
    it->active = false;
    if (it->kind == ITEM_MUSHROOM) {
        add_score(g, 1000);
        if (p->power == 0) {
            change_player_size(p, 1); /* grow upwards, the feet stay where they were */
            p->power = 1; p->crouch = 0;
            p->state = 1; p->state_timer = 36; p->grow_y = p->y;
        }
        add_popup(g, p->x, p->y - 4.0f, 1000, 0);
        sfx(g, SND_POWERUP);
    } else if (it->kind == ITEM_FLOWER) {
        add_score(g, 1000);
        if (p->power == 0) {
            change_player_size(p, 1);
            p->power = 2; p->crouch = 0;
            p->state = 1; p->state_timer = 36; p->grow_y = p->y;
        } else p->power = 2;
        add_popup(g, p->x, p->y - 4.0f, 1000, 0);
        sfx(g, SND_POWERUP);
    } else if (it->kind == ITEM_STAR) {
        add_score(g, 1000);
        p->star_timer = 600;
        add_popup(g, p->x, p->y - 4.0f, 1000, 0);
        sfx(g, SND_POWERUP);
    } else if (it->kind == ITEM_1UP) {
        int pl = g->cur_player & 1;
        g->lives[pl]++;
        add_popup(g, it->x, it->y, 0, 3);
        sfxp(g, SND_1UP);
    }
}

/* ------------------------------------------------------------------ level end */

/* FlagpoleCollision: FlagpoleCollisionYPos = Player_Y_Position and FlagpoleScore from the
 * height thresholds FlagpoleYPosData ($18, $22, $50, $68, $90):
 *   Player_Y_Position <  $22 -> index 0, 5000 points (top of the pole)
 *                    <  $50 -> index 1, 2000
 *                    <  $68 -> index 2, 800
 *                    <  $90 -> index 3, 400
 *                    >= $90 -> index 4, 100 (at the base, including every low grab)
 * (ChkFlagpoleYPosLoop starts at X = 4 and compares from data[4] down to data[1];
 * data[0] is never compared because the loop ends when X reaches 0.) */
static int flagpole_score_index(int y_pos) {
    static const uint8_t FLAGPOLE_Y_POS[5] = { 0x18, 0x22, 0x50, 0x68, 0x90 };
    int i = 4;
    while (i > 0 && y_pos < (int)FLAGPOLE_Y_POS[i]) i--;
    return i;
}

/* FlagpoleScoreMods / FlagpoleScoreDigits as awarded through AddToScore. */
static const int FLAGPOLE_POINTS[5] = { 5000, 2000, 800, 400, 100 };

/* GiveFPScr: the points are awarded once, when the flag has reached the bottom or
 * Player_Y_Position >= $a2 ends the slide. */
static void flagpole_give_score(Game *g) {
    if (g->flag_score_paid) return;
    g->flag_score_paid = 1;
    add_score(g, g->flag_bonus);
}

static void start_flagpole(Game *g) {
    Player *p = &g->p;
    if (g->flag_phase != 0) return;
    p->state = 2; p->state_timer = 0; p->vx = 0; p->vy = 0;
    p->land_jump = 0; p->jump_hold = 0;
    /* PutPlayerOnVine: while sliding, the original puts the player at
     *   Player_X_Position = flagpole metatile X + ClimbXPosAdder[facing right] = column X - 7
     * which is the left edge of the 16 px player sprite (his right half hugs the pole shaft,
     * which runs through the middle of the flagpole column).  In this port p->x is the left
     * edge of the 12 px hit box, i.e. sprite X + 2, hence column X - 5. */
    p->x = g->flag_x - 5.0f;
    p->facing = 1; p->anim = 0; p->anim_timer = 0;
    /* FlagpoleCollision stores Player_Y_Position and looks up FlagpoleScore before the
     * climb starts.  The flag and its floatey number (FlagpoleObject) start at Y = 48 and
     * Y = $b0 = 176. */
    g->flag_score_idx = flagpole_score_index(player_y_pos(g));
    g->flag_bonus = FLAGPOLE_POINTS[g->flag_score_idx];
    g->flag_score_paid = 0;
    g->flag_fnum_y = 176.0f;
    sfxp(g, SND_FLAGPOLE);
    /* FlagpoleRoutine runs later in the same frame as the grab (GameEngine):
     *  - low grab (Player_Y_Position >= $a2 -> feet >= 194): GiveFPScr fires at once, the
     *    points are awarded, the flag stays at the top, the floatey number stays at Y = 176
     *    and GameEngineSubroutine becomes 5 (PlayerEndLevel = phase 2) on this frame;
     *  - otherwise the flag descends its first pixel ($30 = 48 -> 49) and the floatey
     *    number rises 2 px (176 -> 174): FlagpoleFNum_YMFDummy starts at 0, so the first
     *    move subtracts 2 from FlagpoleFNum_Y_Pos ($b0 -> $ae). */
    if (player_y_pos(g) >= 0xa2) {
        g->flag_phase = 2;
        g->flag_timer = 0;
        flagpole_give_score(g);
    } else {
        g->flag_phase = 1;
        g->flag_timer = 0;
        g->flag_y += 1.0f;
        g->flag_fnum_y -= 2.0f;
    }
}

/* Camera follows the player (same rule as in normal play): used when Mario walks from the
 * flagpole to the castle, so that the star flag and the fireworks in the sky stay visible. */
static void flag_camera_follow(Game *g) {
    float target = g->p.x - 112.0f;
    float maxcam = g->level_w - (float)SCREEN_W;
    if (maxcam < 0.0f) maxcam = 0.0f;
    if (target > g->cam_x) g->cam_x = clampf(target, 0.0f, maxcam);
}

static void update_flag_sequence(Game *g) {
    Player *p = &g->p;
    int ph = player_h(g);
    if (g->flag_phase == 1) {
        /* FlagpoleSlide (subroutine 4) + FlagpoleRoutine:
         *  - the forced Down input slides the player 2 px/frame (Climb_Y_Speed $01 + MForce
         *    $ff) while Player_Y_Position < $9e (158); he then hangs still with his feet at
         *    $9e + 32 = 190, just above the pole's base block (row 10, y = 192);
         *  - the flag descends 2 px/frame (after the 1 px of the grab frame) until its Y
         *    reaches $aa (170) while its floatey number (FlagpoleFNum_Y_Pos) rises 2 px/frame
         *    from Y = 176 (to 52 after the 62-frame slide);
         *  - GiveFPScr (subroutine 5 = PlayerEndLevel) awards the height score through
         *    AddToScore and starts the rest ONLY once the flag is down (flag_y >= 170) -
         *    the player waits on the pole until then.  A low grab (Player_Y_Position >= $a2)
         *    already ran GiveFPScr in FlagpoleRoutine on the grab frame (start_flagpole). */
        float feet = p->y + (float)ph;
        if (feet < 190.0f) { p->y += 2.0f; feet += 2.0f; }
        if (g->flag_y >= 170.0f || feet >= 194.0f) {
            flagpole_give_score(g);
            g->flag_phase = 2;
            g->flag_timer = 0;
            p->facing = 1; p->state = 2; p->state_timer = 0;
            p->anim = 0; p->anim_timer = 0;
        } else {
            g->flag_y += 2.0f;
            if (g->flag_y > 171.0f) g->flag_y = 171.0f;
            g->flag_fnum_y -= 2.0f;
        }
    } else if (g->flag_phase == 2) {
        /* PlayerEndLevel (subroutine 5): the player leaves the pole exactly like ClimbingSub's
         * sideways shimmy.  The forced Right input (PlayerEndLevel calls AutoControlPlayer
         * with A = 1) also sets the facing direction: ClimbingSub stores
         * Left_Right_Buttons EOR 3 into PlayerFacingDir, i.e. Mario always ends a shimmy
         * facing opposite to the button pressed - towards the pole he is hanging on.
         * Verified on the original ROM:
         *  - frame 1 of sub 5: +14 px to the right side of the pole (ClimbAdderLow[0]) and
         *    facing left (PlayerFacingDir = 2), 24 frames of ClimbingSub timer ($18);
         *  - frame 25: +4 px (ClimbAdderLow[1]), still facing left, he starts to fall off;
         *  - the first frame back on his feet (OnGroundStateSub stores the forced Right in
         *    PlayerFacingDir) turns him to face right, and he runs to the castle.
         * The port's sprite is mirrored by p->facing, so facing left = -1 while hanging on
         * the right side of the pole and during the slip off, then +1 for the run.
         * The flag stays at the bottom. */
        float ground_top = (float)(HUD_H + 11 * TS);
        g->flag_timer++;
        if (g->flag_timer == 1) { p->x += 14.0f; p->facing = -1; return; }
        if (g->flag_timer <= 24) return;
        if (g->flag_timer == 25) {
            p->x += 4.0f;
            p->vy = 0.0f; p->on_ground = 0;
            p->state = 3; p->anim = 0; p->anim_timer = 0;
            return;
        }
        if (!p->on_ground) {
            p->vy += GRAVITY; if (p->vy > MAX_FALL) p->vy = MAX_FALL;
            p->y += p->vy;
            p->x += 0.5f;
            if (p->y + (float)ph >= ground_top) {
                p->y = ground_top - (float)ph;
                p->vy = 0.0f; p->on_ground = 1;
                p->facing = 1; /* OnGroundStateSub: the forced Right turns him towards the castle */
                /* PlayerEndLevel: once the player's Y is back at ground level ($ae) and the
                 * scroll lock set at the grab is still on, the course-clear jingle starts
                 * (and the scroll lock is cleared so it plays only once). */
                sfxp(g, SND_STAGE_CLEAR);
            }
            return;
        }
        /* walk to castle */
        p->x += 1.3f;
        flag_camera_follow(g);
        /* walk animation while walking to the castle (1.3 px/tick -> timer set 4) */
        if (p->anim_timer > 0) p->anim_timer--;
        if (p->anim_timer == 0) { p->anim_timer = 4; p->anim = (p->anim + 1) % 3; }
        float door_x = g->has_castle ? (float)(g->castle_col * TS + 24) : (g->flag_x + 90.0f);
        if (p->x >= door_x) {
            g->flag_phase = 3;
            g->clear_timer = 0;
            g->level_finished = true;
            /* PlayerEndLevel -> InCastle: the background priority bit ($20) is set, so Mario
             * is drawn behind the castle tiles from now on: he keeps walking right into the
             * doorway and vanishes behind the castle wall / black door arch. */
            p->behind_bg = 1;
            p->anim = 0; p->anim_timer = 0;
            /* GameTimerFireworks: the last digit of the timer when Mario enters the castle
             * selects the fireworks: 1 -> 1 burst, 3 -> 3 bursts, 6 -> 6 bursts, otherwise
             * none.  The same digit selects one of three launch patterns (star flag state
             * 5 / 3 / 0 in the original) that shift the index into FireworksX/YPosData. */
            int digit = g->time_left % 10;
            g->fireworks_left = (digit == 1 || digit == 3 || digit == 6) ? digit : 0;
            g->star_flag_state = (digit == 1) ? 5 : (digit == 3) ? 3 : 0;
            g->fireworks_timer = 32;     /* FrenzyEnemyTimer reload: one launch every 32 frames */
            g->star_flag_y_cur = (int)g->star_flag_y; /* star flag starts low on the castle */
            /* star flag rises 30 px (1 px/frame), fireworks go off every 32 frames and each
             * explosion lasts 24 frames; a short pause after the last one ends the level */
            g->ending_timer = 140 + g->fireworks_left * 36;
        }
    }
}

static void update_player_play(Game *g, GameInput in);

/* HandleAxeMetatile (12127): grabbing the axe switches to the original VictoryMode
 * (OperMode = 2, OperMode_Task = 0): player input/movement is suspended (PlayerCtrlRoutine
 * is no longer called), the bridge collapses from right to left, Bowser falls, then the
 * screen scrolls one page right to the retainer object (Toad in worlds 1-7, Princess in
 * world 8).  The player's horizontal speed is set to $18 (1.5 px/frame) like the original. */
static void trigger_axe(Game *g) {
    if (g->axe_taken) return;
    g->axe_taken = 1;
    g->victory_phase = 1;
    g->victory_timer = 0;
    g->collapse_step = 0;
    g->bridge_collapsed = true;
    g->bridge_timer = 0;
    g->p.vx = 1.5f; g->p.vy = 0.0f;
    /* HandleAxeMetatile awards no points (the axe only starts the bridge collapse). */
}

/* VictoryMode (1112) frames after the axe:
 *   phase 1 - BridgeCollapse (10073): if Bowser is still on the bridge his feet timer runs;
 *       every 4 frames the next BridgeCollapseData entry is erased (0 = axe tile, 1 = chain
 *       brick, 2..14 = the 13 bridge tiles from the right end to the left end), with the
 *       blast/brick sound; after entry 14 Bowser's state becomes defeated and he falls
 *       (MoveEnemySlowVert: down force $0f, max 2) until Y >= $e0 (224).  If Bowser was
 *       already defeated by fireballs the collapse is skipped.  Then all enemy objects are
 *       erased (KillAllEnemies), the event music stops and SetupVictoryMode runs:
 *       DestinationPageLoc = ScreenRight_PageLoc + 1, EndOfCastle fanfare.
 *   phase 2 - PlayerVictoryWalk (1144): Mario walks right automatically while his page is
 *       not the destination page or his X < $60; the screen scrolls right until
 *       ScreenLeft_PageLoc reaches DestinationPageLoc (ScrollFractional += $80: 1 px/frame
 *       plus a second pixel every other frame = 1.5 px/frame).  When neither the player nor
 *       the screen moves any more the message task starts.
 *   phase 3 - PrintVictoryMessages (1176): "THANK YOU MARIO!" (or LUIGI) appears at row 10
 *       column 8.  Worlds 1-7: at counter 2 (128 frames) "BUT OUR PRINCESS IS IN" (row 14,
 *       column 5) and "ANOTHER CASTLE!" (row 16, column 5); the original leaves the task
 *       about 380 frames after it starts (PrintVictoryMessages sets WorldEndTimer = 6 and
 *       PlayerEndWorld waits for it to expire).  Then the next world begins at once, like
 *       the original: WorldNumber++, AreaNumber = 0, LevelNumber = 0, LoadAreaPointer and
 *       InitializeArea -> the "WORLD x-1 / MARIO x N" card -> normal play.  After 1-4 that
 *       is World 2-1; no "COURSE CLEAR" screen and no Start press are involved.
 *       World 8 (WorldNumber >= World8): the object $35 is Princess Peach instead of the
 *       mushroom retainer; the messages are "THANK YOU MARIO!" (frame 0), "YOUR QUEST IS
 *       OVER." (row 13, column 7; frame 192, where VictoryMusic is queued), "WE PRESENT
 *       YOU A NEW QUEST." (row 15, column 3; frame 256), "PUSH BUTTON B" (row 18,
 *       column 10; frame 320) and "TO SELECT A WORLD" (row 20, column 8; frame 384).
 *       At frame 447 (primary counter 7) SetEndTimer loads WorldEndTimer = 6 and task 4
 *       (phase 4) begins.  The next world / GM_VICTORY fallback is kept for finish_level
 *       ending 8-4 without the axe. */
static void victory_setup(Game *g) {
    for (int i = 0; i < MAX_ENEMIES; i++) g->enemies[i].active = false;
    for (int i = 0; i < MAX_FIREBALLS; i++) g->fireballs[i].active = false;
    int dest_page = ((int)floorf(g->cam_x) + 255) / 256 + 1;
    g->victory_dest_x = (float)(dest_page * 256);
    g->victory_scroll_frac = 0;
    if (g->cam_max_x < g->victory_dest_x) g->cam_max_x = g->victory_dest_x;
    g->victory_phase = 2;
    g->victory_timer = 0;
    sfxp(g, SND_STAGE_CLEAR); /* EndOfCastleMusic */
}

/* PlayerEndWorld (1231) once WorldEndTimer has expired (or after an x-4 castle finish):
 * WorldNumber++, AreaNumber = 0, LevelNumber = 0, LoadAreaPointer -> InitializeArea ->
 * ScreenRoutines shows the "WORLD x-1 / MARIO x N" card (GM_INTRO, 110 frames) and the
 * next world starts with its timer refilled and score/coins/lives/power kept by
 * game_advance_level.  After 1-4 that is World 2-1; no "COURSE CLEAR" screen and no
 * Start press are involved.  World 8 keeps the port's GM_VICTORY fallback (the original's
 * 8-4 ending waits for B on EndChkBButton). */
static void player_end_world(Game *g) {
    g->victory_phase = 0;
    if (g->world < 8) {
        game_advance_level(g, g->world + 1, 1);
        g->mode = GM_INTRO;
        g->mode_timer = 110;
        g->p.state = 0;
        sounds_play(SND_INTRO);
    } else {
        g->mode = GM_VICTORY;
        g->mode_timer = 0;
    }
}

static void update_victory(Game *g, GameInput in) {
    if (g->victory_phase == 1) {
        Enemy *bow = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) {
            Enemy *e = &g->enemies[i];
            if (!e->active || e->type != EN_BOWSER) continue;
            if (e->state == 0) { bow = e; break; }
            /* Falling upright from the collapsed bridge: only after the 15 collapse steps.
             * (A Bowser already defeated by fireballs/star before the axe makes SetM2 run at
             * once: BridgeCollapse sees Enemy_ID != Bowser or state bit 6 clear.) */
            if (e->state == 2 && !e->upside && g->collapse_step >= 15) { bow = e; break; }
        }
        if (!bow) {
            /* Bowser defeated before the axe: go straight to the page scroll. */
            victory_setup(g);
            return;
        }
        if (bow->state == 0) {
            /* RemoveBridge (10095): feet timer, then one entry every 4 frames. */
            bow->bow_feet--;
            if (bow->bow_feet <= 0) {
                bow->bow_feet = 4;
                bow->bow_body ^= 0x01;
                int k = g->collapse_step;
                if (k == 0) {
                    /* axe tile: already erased by HandleAxeMetatile */
                } else if (k == 1) {
                    int cc = g->bridge_col + g->bridge_len - 1;
                    int bi = cell_index(g, cc, g->bridge_row - 1);
                    if (bi >= 0) { g->cell[bi] = CT_EMPTY; g->grid[bi] = 0; }
                } else if (k >= 2 && k <= 14) {
                    int cc = g->bridge_col + g->bridge_len - 1 - (k - 2);
                    int bi = cell_index(g, cc, g->bridge_row);
                    if (bi >= 0 && g->cell[bi] == CT_BRIDGE) { g->cell[bi] = CT_EMPTY; g->grid[bi] = 0; }
                }
                sfxp(g, SND_BREAK); /* blast + brick shatter of the collapsing bridge */
                g->collapse_step++;
                if (g->collapse_step >= 15) {
                    /* InitVStf + defeated state d6: Bowser falls upright (state bit 5 clear) */
                    bow->state = 2; bow->upside = 0;
                    bow->vy = 0; bow->bow_force = 0; bow->bow_dummy = 0;
                    sfxp(g, SND_BOWSER_FALL);
                }
                g->bridge_timer++;
            }
        } else {
            /* MoveD_Bowser: MoveEnemySlowVert until Y >= $e0, then SetM2 -> next task. */
            bowser_impose_gravity(bow);
            if ((int)floorf(bow->y) >= 0xe0) victory_setup(g);
        }
        return;
    }
    if (g->victory_phase == 2) {
        Player *p = &g->p;
        int dest_page = (int)(g->victory_dest_x / 256.0f + 0.5f);
        int orig_x = (int)floorf(p->x) - 2;
        int pl_page = orig_x >= 0 ? orig_x / 256 : 0;
        int pl_pos = orig_x & 0xff;
        bool walk = (pl_page != dest_page) || (pl_pos < 0x60);
        GameInput ai; memset(&ai, 0, sizeof(ai)); ai.right = walk;
        float cam_prev = g->cam_x;
        update_player_play(g, ai);
        g->cam_x = cam_prev; /* the page scroll below drives the camera, not ScrollHandler */
        bool moved = walk;
        if (((int)floorf(g->cam_x)) / 256 != dest_page) {
            g->victory_scroll_frac += 0x80;
            int carry = (g->victory_scroll_frac >> 8) & 1;
            g->victory_scroll_frac &= 0xff;
            g->cam_x += (float)(1 + carry);
            if (g->cam_x > g->victory_dest_x) g->cam_x = g->victory_dest_x;
            moved = true;
        }
        g->victory_timer++;
        if (!moved) { g->victory_phase = 3; g->victory_timer = 0; }
        return;
    }
    if (g->victory_phase == 3) {
        g->victory_timer++;
        if (g->world >= 8) {
            /* PrintVictoryMessages (1176) world-8 branch: primary message counter reaches
             * 7 on frame 447 (secondary counter += 4 every frame, so primary advances every
             * 64 frames); SetEndTimer stores WorldEndTimer = 6 and IncModeTask_A moves on
             * to PlayerEndWorld (task 4).  The timers of the earlier messages are in
             * render.c: 192 / 256 / 320 / 384. */
            if (g->victory_timer >= 447) {
                g->victory_phase = 4;
                g->victory_end_timer = 6;
            }
        } else if (g->victory_timer >= 380) {
            player_end_world(g);
        }
        return;
    }
    if (g->victory_phase == 4) {
        /* PlayerEndWorld (1231) / EndChkBButton (1247): WorldEndTimer is an interval timer
         * (victory_end_timer, decremented with the other $0780-$07a3 timers every 21
         * frames); while it runs EndExitOne returns.  Once it has expired, B on either
         * controller sets WorldSelectEnableFlag (ported as PrimaryHardMode) and
         * TerminateGame ends the game at the title screen. */
        g->victory_timer++;
        if (g->victory_end_timer <= 0 && in.b) {
            g->hard_mode = true;
            game_return_to_title(g);
        }
        return;
    }
}

/* WarpZoneNumbers (1682) as read by HandlePipeEntry (12270): three rows of warp numbers,
 * indexed by (WarpZoneControl & 3) * 4 + pipe (0 = left, 1 = middle, 2 = right):
 *   control 4 (World 1-2, underground): 4, 3, 2
 *   control 5 (other underground zones): -, 5, -   ($24 entries lead to the Minus World)
 *   control 6 (ground zone, 4-2):       8, 7, 6 */
static const uint8_t WARP_ZONE_NUMBERS[12] = {
    4, 3, 2, 0,
    0x24, 5, 0x24, 0,
    8, 7, 6, 0
};

int game_warp_number(const Game *g, int pipe) {
    if (pipe < 0 || pipe > 2) return 0;
    int n = (int)WARP_ZONE_NUMBERS[(g->warp_zone & 3) * 4 + pipe];
    return (n >= 1 && n <= 8) ? n : 0;
}

/* Horizontal exit pipe of World 1-2 -> the flagpole ending area.
 *
 * In the original the sideways pipe at the end of 1-2 (columns 166-168, rows 6-7 on top of
 * the tower) is the normal level exit: the enemy-data row $0e object at column 158 sets
 * AreaPointer = $25 (the ground area 6 that holds 1-1's ending: pipe, staircase, flagpole,
 * castle) and EntrancePage = 11, and SideExitPipeEntry reloads exactly that at page 11 and
 * places the player inside the pipe at column 179 (AltEntranceControl = 2):
 *   PlayerStarting_X_Pos[2] = $38, PlayerStarting_Y_Pos[8] = $f0, PlayerBGPriorityData[8] = $20
 *   -> world X = 11*256 + 56 = 2872 (port hit box 2874), Y starts at $f0 (port feet 272) and
 *   rises 1 px/frame until Player_Y_Position < $91 ($90 = 144, port feet 176, the top of the
 *   column-179 pipe) where PlayerRdy resumes normal play; the flagpole is right there at
 *   column 198 and finishing it advances to 1-3.  Status, power, remaining time and hurry-up
 *   state are kept; the ground music starts (fast if hurry-up is active) and a running event
 *   jingle is cut.  (The warp zone is a separate secret room reached along the brick ceiling,
 *   see arm_warp_zone / update_player_tail.) */
static void enter_ending_area(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    int page = g->exit_pipe_page;
    if (page < 1) page = 11;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &LEVELS[0]); /* 1-1's data at page 11 = the shared flagpole ending */
    g->world = w; g->level = l; g->level_index = idx;
    restore_player(g, &s, (float)(page * 256 + 58), 272.0f); /* page*256 + $38 + 2 */
    g->p.on_ground = 0; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0; /* LoadAreaMusic cuts a running event jingle */
    g->cam_x = (float)(page * 256); /* StartPage = EntrancePage 11 */
    /* ProcessEnemyData / PositionEnemyObj: when the area is reloaded at page 11 the enemy
     * stream starts with the first object again and every enemy object at or left of the
     * right screen edge is skipped without spawning (X < ScreenRight_X_Pos).  1-1's enemy
     * list ends with the goomba group at x = 2832 (page 11, right in the middle of the ending
     * screen), so NO regular enemy appears near the flagpole — the ending screen is empty of
     * goombas/koopas, as in the original.  Piranha plants are not part of the enemy stream:
     * the original spawns them from the pipe objects while the page is rendered, so the
     * piranha of the column-179 exit pipe stays (it only comes out after Mario has walked
     * away from the pipe, like in the original); the one at column 163 is far behind the
     * camera and is skipped by the "missed behind camera" rule of the spawn list. */
    for (int i = 0; i < g->nspawns; i++) {
        int sx = (int)g->spawns[i].xlo | ((int)g->spawns[i].xhi << 8);
        if (g->spawns[i].type != EN_PIRANHA && (float)sx < g->cam_x + (float)SCREEN_W)
            g->spawn_done[i] = 1;
    }
    g->emerge_stop_y = 176.0f;      /* top of the pipe at column 179 (row 9) */
    g->p.behind_bg = 1;             /* BG priority bit: rises from behind the pipe */
    g->pipe_scene = 8;
}

/* World 1-2 secret warp zone (ScrollLockObject_Warp, column 198, 3566).
 *
 * The warp room is not a separate area: it is page 11 (columns 176..191: floor up to column
 * 189, solid wall at columns 190-191) of 1-2's own
 * underground area (L_UndergroundArea1), right next to the exit tower.  In the original the
 * player reaches it along the top of the brick ceiling: the up-lift in the second pit carries
 * him to the top of the screen, he jumps right onto the ceiling bricks (row 0, top y = 32,
 * columns 161..185 — the tower wall columns 169..175 has the same top), runs right above the
 * exit pipe / tower, and the camera scrolls into the room.  When the renderer reaches column
 * 198 (22 columns ahead of the camera, i.e. camera x = 2816 = column 176) the area object
 * ScrollLockObject_Warp runs: it sets WarpZoneControl = 4 for World 1 (numbers 4-3-2), queues
 * "WELCOME TO WARP ZONE!" with the numbers (WriteGameText 4 / PrintWarpZoneNumbers, our
 * render banner), calls KillEnemies(PiranhaPlant) and toggles the scroll lock on, so the
 * camera stays on the room.  The ceiling has a gap at columns 186..188: running further
 * right the player drops through it into the room (onto the third warp pipe at columns
 * 186-187 or the floor at column 188).  The three pipes at columns 178/182/186 (top row 8,
 * y = 160) are then enterable warp pipes (see update_player_tail / update_player_play).
 *
 * In the port the renderer is implicit, so the trigger is simply the moment the camera
 * scrolls onto the room (cam_x = 2816): the camera is clamped there for good, the banner and
 * numbers appear, and the piranha plants of the three pipes (which were spawned as the camera
 * passed columns 152..168) are removed — pending ones never spawn. */
/* KillEnemies(PiranhaPlant) of ScrollLockObject_Warp: pending piranha spawns never appear
 * and those already active are removed. */
static void warp_kill_piranhas(Game *g) {
    for (int i = 0; i < g->nspawns; i++)
        if (g->spawns[i].type == EN_PIRANHA) g->spawn_done[i] = 1;
    for (int i = 0; i < MAX_ENEMIES; i++)
        if (g->enemies[i].active && g->enemies[i].type == EN_PIRANHA) g->enemies[i].active = false;
}

static void arm_warp_zone(Game *g) {
    g->warp_room = 1;
    int ctrl = 4; /* ScrollLockObject_Warp: World 1 -> 4 (4-3-2) */
    if (g->world != 1) ctrl = (g->lvl && g->lvl->area_type == 1) ? 6 : 5;
    g->warp_zone = ctrl;
    g->warp_pipe_idx = 0;
    g->cam_max_x = 2816.0f; /* col 176 * 16: ScrollLock keeps the camera on the warp room */
    g->cam_x = g->cam_max_x;
    warp_kill_piranhas(g); /* KillEnemies(PiranhaPlant) */
}

/* HandlePipeEntry (12270) for the warp pipes: the number of the pipe the player stands on
 * picks the target world; HandlePipeEntry resets the level counter (AreaNumber, LevelNumber,
 * EntrancePage, AltEntranceControl = 0, FetchNewGameTimerFlag) and loads the first area of
 * that world (x-1 is 2-1 / 3-1 / 4-1 for the 1-2 warp zone).  The status (score, coins,
 * lives, power-up) is kept, the timer is refilled from the new area's header and the
 * "WORLD x-1" card is shown like after any other area change. */
static void warp_to_world(Game *g, int pipe) {
    int num = game_warp_number(g, pipe);
    if (num < 1) num = 1;
    g->warp_zone = 0; g->warp_room = 0; g->warp_pipe_idx = 0;
    g->pipe_scene = 0; g->pipe_timer = 0;
    game_advance_level(g, num, 1);
    g->mode = GM_INTRO; g->mode_timer = 110;
    g->p.state = 0;
    sounds_play(SND_INTRO);
}

static void finish_level(Game *g) {
    /* time bonus (after a flagpole ending the timer has already been drained to 0) */
    int bonus = g->time_left * 50;
    add_score(g, bonus);
    if (g->world >= 1 && g->level >= 4) {
        /* x-4 castle end: PlayerEndWorld moves on to (x+1)-1 (World 2-1 after 1-4). */
        player_end_world(g);
        return;
    }
    int nw = g->world, nl = g->level + 1;
    if (nl > 4) { nl = 1; nw++; if (nw > 8) nw = 8; }
    g->next_world = nw; g->next_level = nl;
    /* Worlds 1, 2, 4 and 7 continue with the pipe-intro scene (the shared "pipe intro area",
     * L_GroundArea10) before their second level: WORLD x-2 card, then Mario walks to the pipe
     * and enters it, and only then the next area starts (without a second card). */
    if (nl == 2 && (nw == 1 || nw == 2 || nw == 4 || nw == 7)) {
        game_start_pipe_intro(g, nw);
    } else {
        game_advance_level(g, nw, nl);
    }
    g->mode = GM_INTRO; g->mode_timer = 110;
    g->p.state = 0;
    sounds_play(SND_INTRO);
}

/* Pipe-intro scene (original "pipe intro area", PlayerEntranceCtrl = 7):
 *   scene 1: Mario walks right by himself (PlayerEntrance forces Right); when the right
 *            side probe touches the green pipe at x = 160 (original X + $0d >= 160, i.e.
 *            original X = 147 = port p->x = 149, the left edge of the 16-px sprite at
 *            floor(p->x) - 2) PipeDwnS sets the BG priority bit and reloads ChangeAreaTimer;
 *   scene 2: he steps behind the green pipe and EnterSidePipe keeps him moving right at
 *            0.5 px/frame until Player_X_Position & $0f == 0: original X = 160 is the
 *            sprite's left edge, which in the port is p->x = 162 (draw_player uses
 *            floor(p->x) - 2), so the whole 16-px sprite sits under the pipe (x = 160..191);
 *   scene 3: he stands inside the pipe: ChangeAreaTimer was last reloaded to $a0 (160) while
 *            he was still moving and decremented to 159 at the end of that frame; on the stop
 *            frame X & $0f == 0 skips the reload and IntroEntr decrements it to 158, so 158
 *            further frames run out before the next area loads;
 * then the real next level is loaded at once (DisableIntermediate: no second WORLD card). */
/* Vertical bonus pipe -> underground coin room (shared area pointer 66 = L_UndergroundArea3):
 * the original stores five 32-column rooms in one area at entrance pages 0, 2, 4, 6, 8
 * (room = page / 2).  Every room keeps the game status (score, coins, lives, Super/Fire,
 * remaining time) and still shows the WORLD of the level it was entered from; it plays the
 * underground palette and music because its area type is 2.  Start: AltEntranceControl = 1
 * (VerticalPipeEntry: ldy #1) -> X = $18 (24), Y = $20 (32): Mario drops in from the
 * top-left corner of the room (hit box X = page*256 + 26, feet line 64).  Each room has a
 * sideways exit pipe at local columns 13..15, rows 9..10; its destination depends on the
 * world and room through the enemy-data link records of area 66 (BONUS_LINKS). */
static int level_by_area(int world, int area_ptr) {
    for (int i = 0; i < 32; i++)
        if (LEVELS[i].world == world && LEVELS[i].area_ptr == area_ptr) return i;
    return -1;
}

static void game_enter_bonus(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int room = g->bonus_room;
    if (room < 0 || room > 4) room = 0;
    int page = room * 2;
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &BONUS_LEVEL);
    g->bonus_room = room;
    restore_player(g, &s, (float)(page * 256 + 26), 64.0f); /* X = page*256 + $18 + 2 */
    g->cam_x = (float)(page * 256);                         /* StartPage = EntrancePage */
    /* Room 0 keeps the port's old 272-px camera allowance (the 1-1 room test checks the
     * fractional camera while walking into the exit pipe); room 1 is clamped at its page
     * start (512); the other rooms stay on their single page. */
    g->cam_max_x = (room == 0) ? 272.0f : (room == 1) ? 512.0f : (float)(page * 256);
    g->world = w; g->level = l; g->level_index = idx;
    g->p.on_ground = 0; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0; /* LoadAreaMusic cuts a running event jingle */
    /* The sideways exit pipe cells (local columns 13..15, rows 9..10) keep their normal
     * CT_PIPE collision from the grid: the pipe top is solid like in the original block
     * buffer; walking right into the mouth on the floor hits metatile $1f and PipeDwnS
     * starts the scripted walk behind the pipe (player_side_collision_land). */
}

/* Underwater bonus room of 5-2 (pipe col 55) / 6-2 (pipe col 56): original area pointer 0
 * (L_WaterArea1), area type 0.  AltEntranceControl = 1: X = $18 (port 26), Y = $20, swimming
 * in from the top-left; collect the 20 coins / swim through the whirlpools to the sideways
 * water pipe at columns 62 rows 5-6 ($6b/$6c), which returns to the parent level's page 7
 * (area $31 for 5-2, area $23 for 6-2). */
static void game_enter_water_bonus(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    int w = g->world, l = g->level, idx = g->level_index;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &WATER_BONUS_LEVEL);
    g->bonus_water = 1;
    restore_player(g, &s, 26.0f, 32.0f);
    g->world = w; g->level = l; g->level_index = idx;
    water_player_setup(g);
    g->p.x = 26.0f; g->p.y = 32.0f - (float)player_h(g);
    g->p.on_ground = 0; g->p.vx = 0.0f; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0;
    g->cam_x = 0.0f;
    g->alt_entrance = 1;
    /* The sideways water pipe at column 62 rows 5-6 ($6b/$6c) stays a solid CT_SOLID cell
     * (pipe top/underside collide in the water block buffer); entering requires standing on
     * the ledge in front of the mouth (pstate 0, facing right, bottom metatile $6c) as in the
     * original PipeDwnS. */
}

/* 8-4 pipe route, area 101 destination: the same 336-column castle area reloaded at
 * EntrancePage = page with AltEntranceControl = 2 (castle areas: VerticalPipeEntry sets
 * mode 2).  EntrMode2 rises the player out of the pipe at page*256 + $38 ($38 -> hit box +2),
 * behind the pipe (PlayerBGPriorityData[8] = $20), up to its top at row 9 (feet y = 176).
 * The pipe at that position is column 19 (page 1), 115 (page 7), 195 (page 12) or 259
 * (page 16) — the first pipe of the section, which is where the trap/forward pipes send the
 * player.  Like a pipe change in the original the game timer, power-up and score carry over
 * (FetchNewGameTimerFlag is not set); enemies up to the visible screen are skipped by the
 * reloaded enemy stream. */
static void game_enter_84(Game *g, int page) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &LEVELS[31]);
    g->world = 8; g->level = 4; g->level_index = 31;
    restore_player(g, &s, (float)(page * 256 + 58), 272.0f);
    g->p.on_ground = 0; g->p.vy = 0.0f; g->p.vx = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    g->cam_x = (float)(page * 256);
    g->emerge_stop_y = 176.0f;
    g->p.behind_bg = 1;
    for (int i = 0; i < g->nspawns; i++) {
        int sx = (int)g->spawns[i].xlo | ((int)g->spawns[i].xhi << 8);
        if (g->spawns[i].type == EN_PIRANHA) {
            if ((float)sx < g->cam_x) g->spawn_done[i] = 1; /* pipe not rendered on this page */
        } else if ((float)sx < g->cam_x + (float)SCREEN_W) {
            g->spawn_done[i] = 1; /* skipped by the enemy stream */
        }
    }
    g->pipe_scene = 8;
}

/* 8-4 pipe 228 -> underwater tunnel: area pointer 2 (L_WaterArea3, area type 0, 96 columns).
 * The player rises out of the pipe at column 3 (page 0, X = $38 -> hit box 58) up to its top
 * (feet y = 176) and then swims right through the flooded tunnel; the sideways water pipe at
 * columns 68 rows 5-6 ($6b/$6c) is the exit (pipe_scene 5/6 -> game_enter_84(page 16)).  The
 * scroll lock at column 78 holds the camera at 896 = (78 - 22) * 16. */
static void game_enter_84_water(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int time_left = g->time_left, ticks = g->timer_ticks;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &WATER_TUNNEL_LEVEL);
    g->world = 8; g->level = 4; g->level_index = 31;
    restore_player(g, &s, 58.0f, 272.0f);
    water_player_setup(g);
    g->p.x = 58.0f; g->p.y = 272.0f - (float)player_h(g);
    g->p.on_ground = 0; g->p.vx = 0.0f; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    g->cam_x = 0.0f;
    g->emerge_stop_y = 176.0f;
    g->p.behind_bg = 1;
    /* The sideways water pipe at column 68 rows 5-6 ($6b/$6c) keeps its solid CT_SOLID
     * cells (solid top/underside in the water block buffer); it is entered like the other
     * water pipes through PipeDwnS from the ledge at column 67. */
    g->pipe_scene = 8;
}

/* Bonus room exit pipe -> back to the world's main area at the linked entrance page, emerging
 * from the short pipe there: AltEntranceControl = 2 (EntrMode2) -> X = page*256 + $38 (port
 * hit box page*256 + 58), Y from $f0 (240, below the screen) up to $90 = feet 176 (pipe top
 * row 9), behind the pipe (PlayerBGPriorityData[8] = $20). */
static void game_leave_bonus(Game *g) {
    SavedStatus s;
    save_status(g, &s, true);
    int room = g->bonus_room;
    int w = g->world;
    int dest_area = -1, dest_page = 10;
    if (g->lvl == &WATER_BONUS_LEVEL) {
        dest_area = (w == 5) ? 0x31 : 0x23; /* 5-2 / 6-2 (area $31 / $23) */
        dest_page = 7;
    } else {
        int nb = (int)(sizeof(BONUS_LINKS) / sizeof(BONUS_LINKS[0]));
        for (int i = 0; i < nb; i++)
            if (BONUS_LINKS[i].room == room && BONUS_LINKS[i].world == w) {
                dest_area = BONUS_LINKS[i].area_ptr;
                dest_page = BONUS_LINKS[i].page;
                break;
            }
    }
    int idx = (dest_area >= 0) ? level_by_area(w, dest_area) : -1;
    if (idx < 0) { idx = g->level_index; dest_page = 10; }
    int time_left = g->time_left, ticks = g->timer_ticks;
    memset(&g->p, 0, sizeof(g->p));
    g->pipe_scene = 0; g->pipe_timer = 0;
    begin_play_area(g, &LEVELS[idx]);
    g->world = LEVELS[idx].world; g->level = LEVELS[idx].level; g->level_index = idx;
    restore_player(g, &s, (float)(dest_page * 256 + 58), 272.0f); /* X = page*256 + $38 + 2 */
    g->p.on_ground = 0; g->p.vy = 0.0f;
    g->time_left = time_left; g->timer_ticks = ticks;
    if (g->hurry_timer > 0) g->hurry_timer = 0;
    g->cam_x = (float)(dest_page * 256);
    g->emerge_stop_y = 176.0f;
    g->p.behind_bg = 1;
    for (int i = 0; i < g->nspawns; i++) {
        int sx = (int)g->spawns[i].xlo | ((int)g->spawns[i].xhi << 8);
        if (g->spawns[i].type == EN_PIRANHA) {
            if ((float)sx < g->cam_x) g->spawn_done[i] = 1; /* pipe not rendered on this page */
        } else if ((float)sx < g->cam_x + (float)SCREEN_W) {
            g->spawn_done[i] = 1; /* skipped by the enemy stream (inside the visible screen) */
        }
    }
    g->pipe_scene = 8;
}

static void update_pipe_scene(Game *g) {
    Player *p = &g->p;
    if (g->pipe_scene <= 3) g->cam_x = 0.0f; /* the intro scene fits on one screen (ScrollLock) */
    if (g->pipe_scene == 1) {
        /* PipeDwnS: side collision with the green pipe.  The original checks the block
         * under the right side probe, X + $0d (big and small share the same X adders:
         * $02,$02,$0d,$0d); the pipe at x = 160 is touched at original X = 147, where the
         * sprite's left edge (original X = port floor(p->x) - 2) is 147 -> port p->x = 149.
         * Player_SprAttrib gets the background priority bit ($20) from here on. */
        if (p->x >= 149.0f) { g->pipe_scene = 2; p->behind_bg = 1; }
    } else if (g->pipe_scene == 2) {
        /* EnterSidePipe stops on Player_X_Position & $0f == 0.  In the original the sprite
         * is drawn at Player_X_Position itself (RenderPlayerSub), so X = 160 puts the whole
         * 16-px sprite at 160..175 behind the pipe (BG x = 160..191).  The port draws the
         * player at floor(p->x) - 2 (hit box = X + 2), so the matching stop is p->x = 162:
         * floor(162) - 2 = 160, flush with the pipe, and no sprite column sticks out to
         * the left of x = 160 while he stands inside (also for the big/fire sprite).
         * ChangeAreaTimer is 158 here: on this frame X & $0f == 0 skipped the reload and
         * the original's IntroEntr decremented the pinned 159 once more (see above). */
        if (p->x >= 162.0f) {
            p->x = 162.0f; p->vx = 0.0f;
            g->pipe_scene = 3; g->pipe_timer = 158;
        }
    } else if (g->pipe_scene == 3) {
        if (--g->pipe_timer <= 0) {
            int nw = g->world, nl = g->level;
            g->pipe_scene = 0;
            game_advance_level(g, nw, nl); /* keeps Super/Fire: Mario stays Fiery in 1-2 */
            if (nw == 1 && nl == 2) {
                /* 1-2 start (header PlayerEntranceCtrl = 1, PlayerStarting_Y_Pos = $20):
                 * Mario drops in from the opening in the ceiling at the top-left corner. */
                p = &g->p;
                p->x = 40.0f;
                p->y = 64.0f - (float)player_h(g);
                p->on_ground = 0; p->vy = 0.0f;
                g->cam_x = 0.0f;
            }
        }
    } else if (g->pipe_scene == 5 || g->pipe_scene == 6) {
        /* SideExitPipeEntry (bonus coin rooms): EnterSidePipe walks right behind the pipe
         * until the sprite's left edge is on the next 16-pixel boundary (original
         * Player_X_Position & $0f == 0: X = 208 -> port hit box 210 in room 0, columns 13..15;
         * X = 720 -> port hit box 722 in room 1, columns 45..47 = local columns 13..15).
         * ChangeAreaTimerData[ScreenLeft_PageLoc == 0 ? 0 : 1]: $a0 = 160 frames in room 0
         * (page 0), $34 = 52 frames in room 1 (page 2, the 1-2 coin room — same as the
         * sideways exit pipe of 1-2); it counts from the PipeDwnS collision, so it runs down
         * while Mario is still walking in. */
        int room = g->bonus_room;
        int water = (g->lvl == &WATER_BONUS_LEVEL);
        int tunnel = (g->lvl == &WATER_TUNNEL_LEVEL);
        if (room < 0 || room > 4) room = 0;
        float stop = tunnel ? (float)(68 * 16 + 2)
                   : water ? (float)(62 * 16 + 2)
                   : (float)((room * 32 + 13) * 16 + 2);
        if (g->pipe_scene == 5 && p->x >= stop) {
            p->x = stop; p->vx = 0.0f;
            g->pipe_scene = 6;
        }
        if (--g->pipe_timer <= 0) {
            g->pipe_scene = 0;
            if (tunnel) game_enter_84(g, 16); /* water tunnel exit pipe -> 8-4 at page 16 */
            else game_leave_bonus(g);
        }
    } else if (g->pipe_scene == 7 || g->pipe_scene == 9 || g->pipe_scene == 11) {
        /* SideExitPipeEntry (1-2 and the water pipe of 2-2/7-2): EnterSidePipe walks to
         * Player_X_Position = 2656 for 1-2's exit pipe (port hit box 2658, flush with the
         * pipe at column 166) or to water_pipe_stop_x = pipe column * 16 + 2 for the water
         * pipe (column 189 in 2-2/7-2); ChangeAreaTimerData[1] = $34 (52 frames counted from
         * the PipeDwnS collision) then the flagpole ending area loads at entrance page 11. */
        if (g->pipe_scene == 7 && p->x >= 2658.0f) {
            p->x = 2658.0f; p->vx = 0.0f;
            g->pipe_scene = 9;
        } else if (g->pipe_scene == 11 && p->x >= g->water_pipe_stop_x - 0.001f) {
            p->x = g->water_pipe_stop_x; p->vx = 0.0f; p->xs_speed = 0; p->xs_force = 0;
        }
        if (--g->pipe_timer <= 0) {
            g->pipe_scene = 0;
            if (g->lvl && g->lvl->area_type == 0) g->exit_pipe_page = 11;
            enter_ending_area(g);
        }
    }
}

/* ------------------------------------------------------------------ player */

static void move_player_x(Game *g, float dx) {
    Player *p = &g->p;
    p->x += dx;
    if (g->cloud_override) {
        /* ScrollHandler (KeepOnscr) once the camera is locked in a cloud area: a player pushed
         * past the right edge is held at ScreenRight_X_Pos - 16 (original X = cam + 239,
         * hit box = cam + 241); the moving cloud platform then leaves him behind. */
        float lim = g->cam_x + 241.0f;
        if (p->x > lim) { p->x = lim; p->vx = 0; }
    }
    if (p->x < g->cam_x) { p->x = g->cam_x; p->vx = 0; }
    if (p->x < 0) p->x = 0;
    if (p->x + PLAYER_W_SMALL > g->level_w) p->x = g->level_w - PLAYER_W_SMALL;
}

/* PlayerBGCollision -> DoPlayerSideCheck / SideCheckLoop / BlockBufferColli_Side (12027-12061)
 * in the land physics.  The original probes both sides every frame after the horizontal and
 * vertical move:
 *   big standing:  (X+2, Y+8), (X+2, Y+24), (X+13, Y+8), (X+13, Y+24)
 *   small/crouch:  (X+2, Y+24), (X+2, Y+24), (X+13, Y+24), (X+13, Y+24)
 * The upper probe runs only while $20 <= Y < $e4 and the lower one only while $08 <= Y < $d0;
 * outside those ranges the side check stops (for both sides), exactly as in SideCheckLoop.  The
 * upper probe ignores the sideways pipe tops $1c/$6b; climbable metatiles are handled by the
 * vine / flagpole code, and hidden metatiles are ignored (ChkInvisibleMTiles).
 * A hit goes through CheckSideMTiles -> StopPlayerMove -> ImpedePlayerMove: the side facing the
 * obstacle is pushed out and the horizontal speed is zeroed unless it already points away from
 * the obstacle.  The original shifts X by 1 px per frame until the probe clears the column;
 * the port's 12-px box (p.x = X+2) has the same equilibrium (right edge flush with the column:
 * p.x = c*16-12, left edge at (c+1)*16), reached in one step.  Because the probes cover the
 * whole 32-px height around the player regardless of the horizontal speed, a jump that only
 * clips the corner of a block with its edge is pushed aside while the ascent continues - the
 * original behaviour of sliding around the obstacle instead of bonking the head. */
static bool land_side_blocked(const Game *g, float x, int screen_y, bool upper, int *hit_col,
                              uint8_t *hit_m) {
    int c = (int)floorf(x / (float)TS);
    *hit_col = c;
    *hit_m = 0;
    if (c < 0 || c >= g->width) return true;
    int r = (int)floorf(((float)screen_y - (float)HUD_H) / (float)TS);
    int ci = cell_index(g, c, r);
    if (ci < 0) return false;
    uint8_t m = g->grid[ci];
    if (m == 0) return false;
    if (upper && (m == 0x1c || m == 0x6b)) return false; /* sideways / water pipe tops */
    if (g->cell[ci] == CT_CLIMB || g->cell[ci] == CT_HIDDEN) return false;
    if (is_spring_metatile(m)) {
        if (!spring_block_px(g, x, (float)screen_y)) return false;
        *hit_m = m;
        return true;
    }
    if (!ct_solid(g->cell[ci])) return false;
    *hit_m = m;
    return true;
}

/* ChkPBtm / PipeDwnS (12076-12108): on the ground, state normal, facing right, touching the
 * bottom-left metatile of a sideways pipe ($1f ground pipe, $6c water pipe) starts the scripted
 * side pipe entry instead of stopping the player.  The 1-2 / 4-2 exit pipe (has_exit_pipe) goes
 * to the flagpole ending area (pipe_scene 7); the coin-room exit pipe goes behind the pipe
 * (pipe_scene 5) with ChangeAreaTimerData $a0 on page 0 (room 0) or $34 elsewhere. */
static bool land_pipe_dwns(Game *g, uint8_t m, const Player *p) {
    if (g->pipe_scene != 0 || !p->on_ground || p->state != 0 || p->facing <= 0) return false;
    if (m != 0x1f && m != 0x6c) return false;
    if (g->lvl == &BONUS_LEVEL) {
        if (!p->behind_bg) sfx(g, SND_PIPE);
        g->p.behind_bg = 1;
        g->p.vx = 0.0f; g->p.vy = 0.0f;
        g->pipe_scene = 5;
        g->pipe_timer = (g->bonus_room == 0) ? 160 : 52;
        return true;
    }
    if (g->has_exit_pipe && g->flag_phase == 0) {
        if (!p->behind_bg) sfx(g, SND_PIPE);
        g->p.behind_bg = 1;
        g->p.vx = 0.0f; g->p.vy = 0.0f;
        g->pipe_scene = 7;
        g->pipe_timer = 52; /* AreaChangeTimerData[1] = $34 */
        return true;
    }
    return false;
}

/* ---- land PlayerBGCollision coin pickups (CheckForCoinMTiles at 11951/11981/11991/12069)
 * The original checks the block buffer with several probes every frame:
 *   head  X+8, Y+4 (big standing) / Y+18 (small or crouching), only when Y >= PlayerBGUpperExtent
 *   feet  X+3 and X+12 at Y+32 (right foot only when the left probe is empty)
 *   sides X+2 (left) / X+13 (right) at Y+8 and Y+24 for big standing, Y+24 twice for small/crouching
 * The port's p.x = original X + 2 and p.y = visual box top; the original Player_Y_Position is
 * Y = p.y + player_h - 32 (top of the 32-px box, so big standing on the ground has Y = 176 and
 * probes its head at 180 = row 9, one tile above a small Mario's head at 194 = row 10).
 * Collecting a coin (HandleCoinMetatile -> ErACM) erases its metatile/cell and awards 200
 * points; PlayerBGCollision returns at once, so at most one coin is collected per frame. */
static bool land_coin_at(Game *g, int x, int screen_y) {
    int c = (int)floorf((float)x / (float)TS);
    int r = (int)floorf((float)(screen_y - HUD_H) / (float)TS);
    int ci = cell_index(g, c, r);
    if (ci < 0 || g->cell[ci] != CT_COIN) return false; /* CheckForCoinMTiles: $c2 / $c3 */
    g->cell[ci] = CT_EMPTY;
    g->grid[ci] = 0;
    collect_coin(g, c, r, false);
    return true;
}

/* Value of the block buffer cell the original would see at column c, row r: the block buffer
 * is filled from the metatile layout with every metatile below BlockBuffLowBounds[palette]
 * ($10/$51/$88/$c0) replaced by $00 (RendBBuf / ChkMTLow, 3270-3282). */
static bool land_block_nonempty(const Game *g, int c, int r) {
    static const uint8_t low[4] = { 0x10, 0x51, 0x88, 0xc0 };
    int ci = cell_index(g, c, r);
    if (ci < 0) return false;
    uint8_t m = g->grid[ci];
    if (m == 0) return false;
    return m >= low[m >> 6];
}

/* HeadChk + DoFootCheck coin probes.  Returns true when a coin was collected (the original
 * then returns from PlayerBGCollision, skipping the side probes for this frame). */
static bool player_bg_coin_head_feet(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    bool big_stand = (h == PLAYER_H_BIG);
    int Y = player_y_pos(g);
    if (player_y_high(g) != 1 || Y >= 0xcf) return false;
    int X = (int)floorf(p->x) - 2;
    /* HeadChk: skipped while the player's box top is still in the status-bar area */
    if (Y >= (big_stand ? 0x20 : 0x10)) {
        int hy = Y + (big_stand ? 4 : 18);
        if (land_coin_at(g, X + 8, hy)) return true;
    }
    /* DoFootCheck: left foot probe first; if the left metatile is non-empty the original goes
     * to ChkFootMTile and never checks the right foot for a coin. */
    int fy = Y + 32;
    int lx = X + 3, rx = X + 12;
    if (land_coin_at(g, lx, fy)) return true;
    int lc = (int)floorf((float)lx / (float)TS);
    int lr = (int)floorf((float)(fy - HUD_H) / (float)TS);
    if (!land_block_nonempty(g, lc, lr) && land_coin_at(g, rx, fy)) return true;
    return false;
}

static void player_side_collision_land(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    bool big = (h == PLAYER_H_BIG);
    int Y = player_y_pos(g);
    bool coins_on = (g->pipe_scene == 0 && player_y_high(g) == 1 && Y < 0xcf);
    int X = (int)floorf(p->x) - 2; /* original Player_X_Position */
    for (int side = 0; side < 2; side++) {
        /* side 0 = left probes X+2 (p.x), side 1 = right probes X+13 (port box edge p.x+12;
         * both give the same resting place as the original: p.x = c*16 .. c*16 + 16) */
        float xs = (side == 0) ? p->x : p->x + (float)PLAYER_W_SMALL;
        int cx = X + (side == 0 ? 2 : 13); /* CheckForCoinMTiles probes X+2 / X+13 */
        int hit_col = -1;
        uint8_t hit_m = 0;
        bool hit = false;
        if (Y >= 0x20) {
            if (Y >= 0xe4) return;
            int sy = Y + (big ? 8 : 24);
            if (coins_on && land_coin_at(g, cx, sy)) return;
            hit = land_side_blocked(g, xs, sy, true, &hit_col, &hit_m);
        }
        if (!hit) {
            if (Y < 0x08 || Y >= 0xd0) return;
            int sy = Y + 24;
            if (coins_on && land_coin_at(g, cx, sy)) return;
            hit = land_side_blocked(g, xs, sy, false, &hit_col, &hit_m);
        }
        if (!hit) continue;
        if (land_pipe_dwns(g, hit_m, p)) return; /* PipeDwnS rts: no push, no speed change */
        if (side == 0) {
            if (p->vx <= 0.0f) { p->x = (float)((hit_col + 1) * TS); p->vx = 0.0f; }
        } else {
            if (p->vx >= 0.0f) { p->x = (float)(hit_col * TS - PLAYER_W_SMALL); p->vx = 0.0f; }
        }
        return; /* StopPlayerMove leaves PlayerBGCollision */
    }
}

/* ChkForLandJumpSpring (12248): landing on a jumpspring metatile $67/$68 (feet low nibble
 * < 5) sets VerticalForce = $70 (port gravity), JumpspringForce = $f9 (port SPRING_VEL_LO),
 * JumpspringTimer = 3 and JumpspringAnimCtrl = 1; LandPlyr then snaps the feet to the top of
 * the cell and zeroes vertical speed and the stomp counter. */
static void land_on_spring(Game *g, int si, float cell_top) {
    Player *p = &g->p;
    int h = player_h(g);
    p->y = cell_top - (float)h;
    p->vy = 0.0f;
    p->on_ground = 1; p->ride = 0;
    p->jump_hold = 0;
    p->land_jump = 0;
    p->ys_speed = 0; p->ys_force = 0; p->ys_dummy = 0;
    g->stomp_chain = 0;
    g->js_anim = 1;
    g->js_timer = 3;
    g->js_force_hi = 0;
    g->js_spring = si + 1; /* 0 when no Spring entity exists: the bounce still works */
    int fixed_y = SPRING_FIXED_Y;
    if (si >= 0) { g->springs[si].active = true; fixed_y = g->springs[si].fixed_y; }
    /* JumpspringHandler runs later in the same frame and draws anim 1 at FixedYPos + 8 */
    g->js_draw_anim = 1;
    g->js_draw_y = fixed_y + 8;
}

/* LandPlyr: landing snaps the player to the ground, zeroes Y_Speed/Y_MoveForce and ends
 * the original land jump mode (the float fall/spring/stomp paths just clear the mode). */
static void land_jump_landed(Player *p) {
    if (p->land_jump) p->jump_hold = 0;
    p->land_jump = 0;
    p->ys_speed = 0; p->ys_force = 0; p->ys_dummy = 0;
}
/* Head / platform collisions write Player_Y_Speed directly (1 / 0 / -2); keep the fixed-point
 * Y_Speed register of an active land jump in sync, leaving its fraction untouched as the
 * original does. */
static void land_jump_set_collision_speed(Player *p, float v) {
    p->vy = v;
    if (p->land_jump) p->ys_speed = (int)v;
}

static void move_player_y(Game *g, float dy) {
    Player *p = &g->p;
    int h = player_h(g);
    float prev_feet = p->y + (float)h;
    p->y += dy;
    float lx = p->x + 2.0f, rx = p->x + PLAYER_W_SMALL - 2.0f;
    if (dy > 0) { /* falling / landing */
        float feet = p->y + (float)h;
        bool l = solid_px(g, lx, feet), r = solid_px(g, rx, feet);
        if (l || r) {
            int rr = (int)floorf((feet - HUD_H) / TS);
            p->y = (float)(HUD_H + rr * TS - h);
            p->vy = 0; p->on_ground = 1; release_ride(g);
            land_jump_landed(p);
            g->stomp_chain = 0; /* LandPlyr: landing resets StompChainCounter ($0484) */
            return;
        }
        /* Jumpspring landing: bottom-left then bottom-right foot metatile ($67/$68) while
         * JumpspringAnimCtrl == 0; feet's low nibble < 5 (ChkFootMTile -> LandPlyr), which
         * with the port's max fall speed (4.8) always holds when falling onto the spring. */
        if (g->js_anim == 0) {
            float px[2] = { lx, rx };
            for (int k = 0; k < 2; k++) {
                int si = spring_at_px(g, px[k], feet);
                if (si < 0 && !spring_px(g, px[k], feet)) continue;
                int sr = (int)floorf((feet - HUD_H) / TS);
                float cell_top = (float)(HUD_H + sr * TS);
                if (feet - cell_top < 5.0f) {
                    land_on_spring(g, si, cell_top);
                    return;
                }
            }
        }
        int pli = platform_landing(g, p->x, feet, prev_feet);
        if (pli >= 0) {
            Platform *pl = &g->platforms[pli];
            float top = platform_top_y(pl);
            p->y = top - (float)h;
            p->vy = 0; p->on_ground = 1; p->ride = pli + 1;
            land_jump_landed(p);
            g->stomp_chain = 0; /* landing resets the stomp counter here too */
            return;
        }
        p->on_ground = 0; release_ride(g);
    } else if (dy < 0) { /* jumping up: head collision */
        /* PlayerBGCollision HeadChk (11946-11973) / BlockBufferColli_Head: one centre probe
         * (X+8) at Y+4 for big standing, Y+2 big swimming, Y+18 for small / crouching.  The
         * port stores the box top in p.y, so all land sizes probe p.x+6, p.y+2.  Nothing is
         * snapped: solid metatiles set Y_Speed = 1, a bumped block sets Y_Speed = 0 (BumpBlock)
         * or -2 for a shattered brick (BrickShatter), and the player stays where he hit until
         * gravity pulls him down. */
        int Y = player_y_pos(g);
        bool big_stand = (h == PLAYER_H_BIG);
        int upper_ext = big_stand ? 0x20 : 0x10; /* PlayerBGUpperExtent */
        if (Y >= upper_ext && (Y & 0x0f) >= 4) {
            float hx = p->x + 6.0f, hy = p->y + 2.0f;
            int hc = (int)floorf(hx / (float)TS);
            int hr = (int)floorf((hy - (float)HUD_H) / (float)TS);
            int ci = cell_index(g, hc, hr);
            if (ci >= 0) {
                uint8_t ct = g->cell[ci];
                bool solid = game_cell_solid(g, hc, hr);
                if (solid || ct == CT_HIDDEN) {
                    if (ct == CT_HIDDEN) {
                        hit_block_from_below(g, hc, hr);
                        land_jump_set_collision_speed(p, 0.0f);
                    } else if (ct == CT_BRICK && p->power > 0) {
                        hit_block_from_below(g, hc, hr);
                        land_jump_set_collision_speed(p, -2.0f); /* BrickShatter: Player_Y_Speed = $fe */
                    } else if (ct == CT_SOLID || ct == CT_USED || ct == CT_PIPE ||
                               ct == CT_BRIDGE) {
                        hit_block_from_below(g, hc, hr);
                        land_jump_set_collision_speed(p, 1.0f); /* SolidOrClimb: Player_Y_Speed = 1 */
                    } else {
                        hit_block_from_below(g, hc, hr);
                        land_jump_set_collision_speed(p, 0.0f); /* BumpBlock: Player_Y_Speed = 0 */
                    }
                }
            }
        }
        /* Rising into the underside of a large platform (ProcLPlatCollisions: the platform
         * box bottom minus the player's box top is 0..3 px while Y_Speed < 0 -> Y_Speed = 1).
         * The original jump speed is at most 5 px/frame (running jump); the sweep accepts the
         * whole crossing so a fast jump cannot pass through the platform underside. */
        {
            bool big = p->power > 0;
            float top_h = (big && !p->crouch) ? 24.0f : 12.0f;
            float pleft = p->x + (big ? 0.0f : 1.0f);
            float pright = p->x + (big ? 12.0f : 11.0f);
            float prev_top = (p->y - dy) + (float)h - top_h;
            float new_top = p->y + (float)h - top_h;
            for (int i = 0; i < 8; i++) {
                Platform *pl = &g->platforms[i];
                if (!pl->active || pl->small || pl->mode > 4) continue;
                float bot = pl->y + 13.0f;
                if (prev_top < bot - 0.001f || new_top >= bot) continue;
                if (pright < pl->x || pleft > pl->x + (float)pl->w) continue;
                p->y = bot - (float)h + top_h;
                land_jump_set_collision_speed(p, 1.0f);
                p->on_ground = 0;
                break;
            }
        }
    }
}

/* HandlePipeEntry (12270): a vertical pipe can only be entered while standing centred on it.
 * The original checks the two foot metatiles: the left probe (Player_X_Position + 3) must be
 * the pipe-top metatile $10 (left column) and the right probe (+ 12) the metatile $11 (right
 * column).  For a pipe spanning columns col and col+1 (x0 = col*16) that means original
 * Player_X_Position in [x0+4, x0+12]; the port's hit box is inset 2 px (p.x = X + 2), so the
 * valid range is p.x in [x0+6, x0+14].  Standing off-centre (even with both feet on the pipe
 * top) must not enter.  Verified against the original ROM: X offsets 4..12 enter, 3 and 13
 * do not. */
static bool pipe_entry_centered(const Player *p, int col) {
    int lc = (int)floorf((p->x + 1.0f) / TS);   /* original X_Position + 3  (p.x = X + 2) */
    int rc = (int)floorf((p->x + 10.0f) / TS);  /* original X_Position + 12 */
    return lc == col && rc == col + 1;
}

/* Second half of PlayerCtrlRoutine, shared by normal play and climbing: scroll, coin/axe
 * pickups, pipe entries, flagpole grab, power-up pickup, pit/cloud exit and the game timer. */
static void update_player_tail(Game *g, GameInput in) {
    Player *p = &g->p;
    /* camera scroll */
    float old_cam = g->cam_x;
    float target = p->x - 112.0f;
    float maxcam = g->cam_max_x;
    if (maxcam < 0) maxcam = 0;
    if (target > g->cam_x) g->cam_x = clampf(target, 0.0f, maxcam);
    /* ScrollAmount ($0775): whole pixels the screen scrolled this frame (0, 1 or 2); used by
     * PlayerLakituDiff to decide whether Lakitu may use the faster moving/running rows. */
    float dcam = g->cam_x - old_cam;
    int sa = (int)floorf(dcam + 0.001f);
    if (sa < 0) sa = 0;
    if (sa > 2) sa = 2;
    g->scroll_amount = sa;
    if (p->x < g->cam_x) p->x = g->cam_x;
    /* 1-2 secret warp zone: the camera scrolling onto column 176 (x = 2816) means the renderer
     * has passed column 198, where ScrollLockObject_Warp arms the warp room (banner, numbers,
     * piranhas killed, scroll locked on the room).  Only 1-2's own area data triggers this —
     * the flagpole ending area also uses LEVELS[0] at page 11 and must not be mistaken for it. */
    if (g->lvl == &LEVELS[1] && g->warp_zone == 0 && !g->warp_room && g->cam_x >= 2816.0f - 0.01f)
        arm_warp_zone(g);

    /* 4-2 warp to World 5 along the top of the brick ceiling (ScrollLockObject_Warp at column
     * 196, WarpZoneObject enemy $34 at page 11 x = 128, second ScrollLockObject_Warp at
     * column 230):
     *  - the tall pipe at columns 180-181 (top row 4, y = 96) leaves 16 px between a Super
     *    Mario's head and the two breakable bricks of row 0 above it (metatiles $52): he
     *    breaks them, jumps through the hole and lands on top of the ceiling (feet y = 32);
     *  - when the camera reaches (196 - 22) * 16 = 2784 the warp text "WELCOME TO WARP ZONE!"
     *    with the single number 5 is written (WarpZoneControl = 5, World 2+ underground ->
     *    WarpZoneNumbers row [$, 5, $]) and the scroll lock holds the camera there.  That is
     *    the normal route's ending screen: the sideways pipe of the tower at column 187
     *    (destination area 37, page 11) is entered at the tower top (feet y = 160);
     *  - WarpZoneObject (6476) runs when ScrollLock is set and (Player_Y_Position &
     *    Player_Y_HighPos) == 0 — the player on top of the ceiling has Player_Y_Position = 0
     *    (and on the ground it is an even value, so the lock is released on the normal route
     *    too): it clears the scroll lock and increments WarpZoneControl.  The second
     *    ScrollLockObject_Warp at column 230 then writes control 5 again (banner + number 5)
     *    and locks the camera at (230 - 22) * 16 = 3328, which shows the hidden warp room:
     *    the open shaft of columns 209..221 behind the full-height wall at columns 199..208,
     *    the hole in the row-0 ceiling at columns 219..221 and the pipe at columns 214-215
     *    (top row 8, y = 160).  The player drops through the hole, lands on the row-11 floor
     *    and enters that pipe; with WarpZoneControl = 5 its page X position (0x68) selects
     *    the middle warp number = 5 -> World 5-1 (see the enterable pipe loop below). */
    if (g->world == 4 && g->level == 2 && g->warp_zone == 0 && g->cam_x >= 2784.0f - 0.01f &&
        p->y + (float)player_h(g) <= (float)HUD_H + 0.01f) {
        g->warp_zone = 5;
        g->cam_max_x = 3328.0f;
        warp_kill_piranhas(g);
    }

    /* Coins on land are collected by the original PlayerBGCollision probes (head, feet and
     * sides) in player_bg_coin_head_feet / player_side_collision_land; water areas use
     * water_bg_collision (water_collect_coin).  The old single centre-box probe missed coins
     * that a standing big Mario touches with his head one tile above small Mario's height. */

    /* Axe (HandleAxeMetatile, 12127): checked by PlayerBGCollision's foot probes: two points
     * at Player_X + 3 and Player_X + 12, Player_Y + 32 (the feet line), only while not moving
     * upwards (Y_Speed >= 0).  In the port the original Player_X is p.x - 2 and the feet line
     * is p.y + h, so the probes are p.x + 1 and p.x + 10 at feet height.  Jumping into the
     * axe metatile of column 141 row 6 (the top of the pillar after Bowser's bridge) erases it
     * and starts the VictoryMode sequence. */
    if (g->has_axe && !g->axe_taken && p->vy >= 0.0f) {
        float feet = p->y + (float)player_h(g);
        float xs[2] = { p->x + 1.0f, p->x + 10.0f };
        for (int k = 0; k < 2; k++) {
            int c = (int)floorf(xs[k] / TS);
            int r = (int)floorf((feet - HUD_H) / TS);
            int ai = cell_index(g, c, r);
            if (ai >= 0 && g->cell[ai] == CT_AXE) {
                g->cell[ai] = CT_EMPTY; g->grid[ai] = 0;
                trigger_axe(g);
                return;
            }
        }
    }

    /* Sideways green pipes (1-2 / 4-2 exit pipe, bonus coin rooms) are entered through
     * PlayerBGCollision's side probes: ChkPBtm -> PipeDwnS in player_side_collision_land hits
     * the bottom-left pipe metatile $1f while on the ground facing right and sets pipe_scene
     * 7 (exit pipe -> flagpole ending area) or 5 (bonus room -> behind the pipe, timers
     * $a0 / $34).  Their pipe cells stay solid CT_PIPE, so the pipe top can be stood on and
     * jumped onto like in the original.  Underwater pipes ($6b/$6c) are handled the same way
     * by water_side_metatile. */

    /* Enterable vertical pipes (World 1-1's fourth pipe at col 57 and 1-2's first pipe at
     * col 103 -> the underground bonus coin rooms): HandlePipeEntry — stand on top of the
     * pipe and press Down. */
    if (in.down && p->on_ground && g->n_enter_pipes > 0) {
        float feet = p->y + (float)player_h(g);
        for (int i = 0; i < g->n_enter_pipes; i++) {
            const EnterPipe *ep = &g->enter_pipes[i];
            float top = (float)(HUD_H + ep->row * TS);
            if (fabsf(feet - top) <= 1.0f && pipe_entry_centered(p, ep->col)) {
                /* PipeDwnS: background priority bit ($20), pipe-down sound, ChangeAreaTimer $30;
                 * VerticalPipeEntry then sinks the player at 1 px/frame (see game_tick).
                 * HandlePipeEntry runs in PlayerBGCollision before the crouch flag is evaluated,
                 * so a big Mario standing on the pipe does not crouch while sliding in. */
                if (p->crouch) { p->y -= (float)(PLAYER_H_BIG - PLAYER_H_SMALL); p->crouch = 0; }
                p->vx = 0.0f; p->vy = 0.0f;
                p->behind_bg = 1;
                /* HandlePipeEntry (12288-12306): with WarpZoneControl set, a down pipe does not
                 * load the area link destination — the player's X_Position on the page picks
                 * the warp number (left < $60, middle < $a0, otherwise right) and the level
                 * counter is reset so the pipe loads World n-1 (4-2's ceiling route: the pipe
                 * at columns 214-215 has X_Position $68 -> middle -> World 5). */
                if (g->warp_zone) {
                    int ox = ((int)floorf(p->x) - 2) & 0xFF;
                    int wi = (ox < 0x60) ? 0 : (ox < 0xA0 ? 1 : 2);
                    if (game_warp_number(g, wi) >= 1) {
                        g->warp_pipe_idx = wi;
                        g->pipe_scene = 4; g->pipe_timer = 48;
                        sfx(g, SND_PIPE); /* Sfx_PipeDown_Injury */
                        return;
                    }
                }
                if (ep->area) {
                    /* 8-4 pipe route: area 101 at another entrance page (castle) or area 2
                     * (the underwater tunnel); VerticalPipeEntry sinks 48 frames and then
                     * game_enter_84 / game_enter_84_water reloads the destination. */
                    g->pipe_area = ep->area; g->pipe_page = ep->page;
                    g->pipe_scene = 4; g->pipe_timer = 48;
                    sfx(g, SND_PIPE); /* Sfx_PipeDown_Injury */
                    return;
                }
                g->pipe_area = 0; g->pipe_page = 0;
                g->bonus_room = ep->room; /* which coin room the area change loads */
                g->bonus_water = ep->water;
                g->pipe_scene = 4; g->pipe_timer = 48;
                sfx(g, SND_PIPE); /* Sfx_PipeDown_Injury */
                return;
            }
        }
    }

    /* Warp room pipes (1-2 warp zone and the 4-2 ceiling room): HandlePipeEntry checks the foot
     * metatiles $10/$11 (the $10/$11 pipe tops on row 8, y = 160) and the Down button.  The
     * pipe under the player picks the warp world (warp_pipe_idx); VerticalPipeEntry then sinks
     * him 1 px/frame for ChangeAreaTimer $30 (48) frames before warp_to_world loads the target
     * level.  In 4-2's hidden warp room (columns 208..223) the only pipe is at columns 214-215
     * and its page X position (Player_X_Position $68 = middle) selects the middle warp number
     * of WarpZoneControl 5 = 5 (World 5-1); left/right would be the unused $24 entries, which
     * the port ignores instead of loading the Minus World. */
    if (g->warp_zone && in.down && p->on_ground && g->pipe_scene == 0) {
        static const int WARP_PIPE_COL[3] = { 178, 182, 186 };     /* 1-2 warp room */
        static const int WARP47_PIPE_COL[3] = { 50, 54, 58 };      /* 4-2 surface warp room */
        static const int WARP42_PIPE_COL[3] = { 214, 214, 214 };   /* 4-2 ceiling warp room pipe */
        int is42 = (g->world == 4 && g->level == 2 && g->lvl != &VINE_LEVEL_47);
        const int *wpc = (g->lvl == &VINE_LEVEL_47) ? WARP47_PIPE_COL
                       : is42 ? WARP42_PIPE_COL : WARP_PIPE_COL;
        float feet = p->y + (float)player_h(g);
        float top = (float)(HUD_H + 8 * TS); /* pipe tops of the warp rooms: row 8 = y 160 */
        for (int i = 0; i < 3; i++) {
            if (fabsf(feet - top) <= 1.0f && pipe_entry_centered(p, wpc[i])) {
                int wi = i;
                if (is42) {
                    int ox = ((int)floorf(p->x) - 2) & 0xFF;
                    wi = (ox < 0x60) ? 0 : (ox < 0xA0 ? 1 : 2);
                }
                if (game_warp_number(g, wi) < 1) return; /* $24 = Minus World: not implemented */
                if (p->crouch) { p->y -= (float)(PLAYER_H_BIG - PLAYER_H_SMALL); p->crouch = 0; }
                p->vx = 0.0f; p->vy = 0.0f;
                p->behind_bg = 1;
                g->warp_pipe_idx = wi;
                g->pipe_scene = 4; g->pipe_timer = 48;
                sfx(g, SND_PIPE); /* Sfx_PipeDown_Injury */
                return;
            }
        }
    }

    /* flagpole reach: the original PlayerBGCollision side probes must hit the climbable pole
     * metatiles $24/$25 (the solid base block $61 stops both sizes on the ground, so Mario has
     * to jump onto the pole). */
    if (g->has_flag && g->flag_phase == 0 && flagpole_side_hit(g)) {
        start_flagpole(g);
        return;
    }

    /* items pickup (PowerUp collisions run in PlayerEnemyCollision, which the original only
     * calls in subroutine 8 - not during the PlayerInjuryBlink shrink sequence) */
    if (p->state != 1) for (int i = 0; i < MAX_ITEMS; i++) {
        Item *it = &g->items[i];
        /* ChkPUSte: a power-up is neither drawn nor collected while Enemy_State < 6, i.e.
         * until ITEM_EMERGE_HIDDEN (5) one-pixel steps of the rise are done. */
        if (!it->active || it->emerge > ITEM_EMERGE_STEPS - ITEM_EMERGE_HIDDEN) continue;
        if (p->x + PLAYER_W_SMALL > it->x && p->x < it->x + (float)it->w &&
            p->y + (float)player_h(g) > it->y && p->y < it->y + (float)it->h) {
            collect_item(g, it);
        }
    }

    /* pit / timer death.  In the cloud bonus areas falling off the screen does not kill the
     * player: PlayerCtrlRoutine waits until Player_Y_HighPos reaches 4 (the 32-px box top is
     * 768 px down) and then CloudExit drops him back into the main area (CloudTypeOverride). */
    if (g->cloud_override) {
        if (player_box_top(g) >= 768.0f) { cloud_exit(g); return; }
    } else if (p->y > (float)SCREEN_H + 8.0f) {
#if ENABLE_DEV_MENU
        if (devmenu_god_mode()) {
            /* God mode: instead of dying Mario pops back up at the bottom of the screen with
             * a jump that carries him all the way to the top of the screen (sprite top near
             * y = 2), so he has enough height and air time to steer over the ledge and climb
             * out of any pit.  jump_hold is cleared so holding A does not stretch the ascent
             * with the weaker held-jump gravity; the initial speed compensates the discrete
             * gravity step (position += vy after vy += GRAVITY) so the apex lands at rise. */
            float y0 = (float)SCREEN_H - (float)player_h(g) - 4.0f;
            float rise = y0 - 2.0f;
            p->y = y0;
            p->vy = -(sqrtf(2.0f * GRAVITY * rise) + GRAVITY * 0.5f);
            p->jump_hold = 0;
            p->on_ground = 0;
            sfx(g, (p->power > 0) ? SND_JUMP_BIG : SND_JUMP);
            return;
        }
#endif
        start_death(g);
        return;
    }
    /* The game timer does not run during the pipe-intro scene, and in the original TimerControl
     * also halts all timers during the change-size routines (grow: subroutine $09, shrink:
     * PlayerInjuryBlink $0a, frames 16..54 included), i.e. while state == 1. */
    if (g->pipe_scene == 0 && p->state != 1 && g->victory_phase == 0) {
        g->timer_ticks++;
        if (g->timer_ticks >= MAX_TIME_TICKS) {
            g->timer_ticks = 0;
            if (g->time_left > 0) g->time_left--;
            if (g->time_left == 0) {
#if ENABLE_DEV_MENU
                if (devmenu_god_mode()) { g->time_left = 400; return; }
#endif
                start_death(g); return;
            }
            /* RunGameTimer: the display was 100 (first digit 1, the other two 0) and has just
             * been decremented to 099 -> queue TimeRunningOutMusic: the 168-frame hurry-up
             * jingle plays and the area music then resumes at the fast tempo. */
            if (g->time_left == 99 && !g->hurry_up) {
                g->hurry_up = true;
                g->hurry_timer = HURRY_JINGLE_TICKS;
            }
        }
    }
}

/* ------------------------------------------------------------------ underwater player (2-2, 7-2)
 * Original routines (smbdis.asm): PlayerCtrlRoutine (5558), PlayerMovementSubs (5874),
 * PlayerPhysicsSub / CheckForJumping / ProcJumping / InitJS (6042-6138), X_Physics (6139),
 * GetPlayerAnimSpeed (6195), ImposeFriction (6227), JumpSwimSub / ProcSwim (5922-5957),
 * MovePlayerHorizontally (7536), MovePlayerVertically / ImposeGravity (7586, 7704),
 * PlayerBGCollision (11902-12120), ProcessPlayerAction / AnimationControl (14585-14678).
 *
 * The vertical and horizontal speeds are the original 8-bit fixed-point values:
 *   - ImposeGravity: ys_dummy += ys_force (carry), Y += ys_speed + carry, ys_force += v_force,
 *     ys_speed += carry, clamp positive ys_speed to 4 when ys_force >= $80.
 *   - Swim stroke (InitJS, on a fresh A press): JumpSwimTimer = $20, dummy/force cleared,
 *     JumpOrigin = Y, state = 1, then the table index y = 5 normally or 6 inside a whirlpool:
 *     v_force = JumpMForceData[y] ($0d / $04), v_force_down = FallMForceData[y] ($0a / $09),
 *     ys_force = InitMForceData[y] ($80 / $00), ys_speed = PlayerYSpdData[y] (-2 / -1),
 *     Sfx_EnemyStomp.  Above Y < $14 the initial speed is zeroed (cannot swim out of the top).
 *     A stroke is allowed from the floor, or while JumpSwimTimer != 0, or once Y_Speed >= 0;
 *     while timer == 0 and still rising a press does nothing.
 *   - JumpSwimSub (swimming): when ys_speed >= 0, or (rising, A not held both frames, and
 *     JumpOrigin - Y >= 1) the gravity force is dumped to v_force_down (falling gravity);
 *     with A held the weak upward force stays.  ProcSwim: Y < $14 -> VerticalForce = $18,
 *     left/right set the facing, friction only while a direction is held, then
 *     MovePlayerHorizontally + MovePlayerVertically.
 *   - X_Physics (water): on the floor max +/-1.0, friction $98; swimming with |vx| < $19:
 *     max +/-1.5, friction $98; with |vx| >= $19: max +/-2.5, friction $e4; the friction
 *     accumulator is doubled when facing != moving direction.
 *   - ImposeFriction: Left/Right accelerate (x_force += low, x_speed += high + carry, clamped
 *     to the max); without a direction the same code decelerates the speed towards 0.
 *   - MovePlayerHorizontally: x_mforce += (x_speed & 0x0f) << 4, X += floor(x_speed / 16) +
 *     carry (8.8 fixed point: x_speed 16 = 1 px/frame; the swim speed is 24 = 1.5 px/frame).
 *   - PlayerBGCollision: state defaults to 1 (swimming) every frame; head probe (big standing:
 *     X+8, Y+2; small / crouching: X+8, Y+18) bumps: coins are collected, a solid or any
 *     non-solid metatile stops an ascent (Y_Speed = 1; Sfx_Bump only on solids other than $26);
 *     feet probes (X+3 / X+12, Y+32) collect coins, and on solid ground while Y_Speed >= 0 land
 *     the player (Y &= $f0, speeds cleared, state = 0).  Side probes (X+2 / X+13, Y+8 and
 *     Y+24 for big, Y+24 for small): $1c / $6b (pipe top) are ignored by the upper probe;
 *     any other metatile goes to CheckSideMTiles: coins are collected, our water pipe bottom
 *     ($6c) with state == 0 and facing right triggers PipeDwnS (pipe_scene 11), everything
 *     else impedes the movement (push back 1 px, X_Speed = 0, clear the side's collision bit).
 * -------------------------------------------------------------------------------------------------- */

/* GetPlayerAnimSpeed (6195) for water: animation timer set from |X_Speed| (2 / 4 / 7) and the
 * skid handling (ProcSkid: when a direction is held that differs from the moving direction and
 * the speed is below $0b, the moving direction is reset to the facing direction and the
 * horizontal speed + friction accumulator are cleared).  RunningSpeed is not reachable in water. */
static void water_get_anim_speed(Game *g, int joy) {
    Player *p = &g->p;
    int y = 0;
    int A = p->xs_abs;
    bool skid_check = true;
    if (A >= 0x1c) {
        y = 0; skid_check = false; /* SetRunSpd */
    } else {
        y = 1;
        if (A < 0x0e) y = 2;
    }
    if (skid_check && (joy & 0x7f) != 0 && (joy & 0x03) != p->moving_dir) {
        if (p->xs_abs < 0x0b) {
            p->moving_dir = (p->facing > 0) ? 1 : 2;
            p->xs_speed = 0; p->xs_force = 0; p->vx = 0.0f;
        }
    }
    static const int TMR[3] = { 2, 4, 7 }; /* PlayerAnimTmrData */
    p->anim_set = TMR[y];
}

/* ImposeFriction (6227) with the water physics tables: lr = Left_Right_Buttons bits
 * (1 right, 2 left), flo/fhi = FrictionAdderLow/High (already doubled when facing != moving),
 * maxl/maxr = MaximumLeftSpeed / MaximumRightSpeed (signed). */
static void water_impose_friction(Player *p, int lr, int flo, int fhi, int maxl, int maxr) {
    int a = lr & p->collision_bits;
    bool right_acc;
    if (a != 0) {
        right_acc = (a & 1) != 0;
    } else {
        if (p->xs_speed == 0) { p->xs_abs = 0; return; }
        right_acc = (p->xs_speed < 0);
    }
    if (right_acc) {
        /* LeftFrict: accelerate to the right / slow a leftward speed */
        int s = p->xs_force + flo;
        p->xs_force = s & 0xff;
        int carry = (s >> 8) & 1;
        int ns = (p->xs_speed + fhi + carry) & 0xff;
        int sgn = (ns >= 0x80) ? ns - 256 : ns;
        if (sgn > maxr) ns = maxr & 0xff;
        p->xs_speed = (ns >= 0x80) ? ns - 256 : ns;
    } else {
        /* RghtFrict: accelerate to the left / slow a rightward speed */
        int s = p->xs_force - flo;
        p->xs_force = s & 0xff;
        int borrow = (s < 0) ? 1 : 0;
        int ns = (p->xs_speed - fhi - borrow) & 0xff;
        int sgn = (ns >= 0x80) ? ns - 256 : ns;
        if (sgn < maxl) ns = maxl & 0xff;
        p->xs_speed = (ns >= 0x80) ? ns - 256 : ns;
    }
    int v = p->xs_speed;
    p->xs_abs = (v < 0) ? ((-v) & 0xff) : (v & 0xff);
}

/* MovePlayerHorizontally (7536): 8.8 fixed point, x_speed's low nibble feeds x_mforce and its
 * sign-extended high nibble (floor(x_speed / 16)) moves the player by whole pixels. */
static void water_move_horiz(Game *g) {
    Player *p = &g->p;
    int sp = p->xs_speed & 0xff;
    int low = (sp & 0x0f) << 4;
    int hi = sp >> 4;
    if (hi >= 8) hi -= 16;
    int s = p->xs_mforce + low;
    p->xs_mforce = s & 0xff;
    int carry = (s >> 8) & 1;
    p->x += (float)(hi + carry);
}

/* CheckForCoinMTiles -> AwardTouchedCoin: erase the coin metatile ($c2 / $c3) from the block
 * buffer and award the coin. */
static void water_collect_coin(Game *g, int x, int screen_y) {
    int c = (int)floorf((float)x / TS);
    int r = (int)floorf((float)(screen_y - HUD_H) / TS);
    int ci = cell_index(g, c, r);
    if (ci < 0) return;
    uint8_t m = g->grid[ci];
    if (m != 0xc2 && m != 0xc3) return;
    /* HandleCoinMetatile -> ErACM -> RemoveCoin_Axe (2016-2025): the erased cell gets the
     * blank metatile for the current area type.  Outside water that is BlockGfxData offset 3
     * (four transparent $24 tiles), but in a water area (AreaType 0) it is offset 4: four
     * solid $26 tiles, i.e. the blue water fill (the same metatile as the surrounding water
     * background $87).  Leaving the cell empty would expose the light backdrop $22 as a
     * 16x16 square after collecting an underwater coin. */
    g->grid[ci] = 0x87;
    g->cell[ci] = CT_EMPTY;
    collect_coin(g, c, r, false);
}

/* CheckSideMTiles (12063) for one hit metatile: xs / py are the probe's pixel coordinates,
 * side_code = 2 for the left probes (X+2) and 1 for the right probes (X+13) as in
 * ImpedePlayerMove ($00). */
static void water_side_metatile(Game *g, uint8_t m, int xs, int py, int side_code) {
    Player *p = &g->p;
    if (m == 0xc2 || m == 0xc3) { water_collect_coin(g, xs, py); return; }
    /* ChkPBtm: on the floor, facing right, touching the bottom of a sideways / water pipe
     * ($6c / $1f) is PipeDwnS. */
    if (p->pstate == 0 && p->facing > 0 && (m == 0x6c || m == 0x1f)) {
        if (!p->behind_bg) sfx(g, SND_PIPE); /* Sfx_PipeDown_Injury */
        p->behind_bg = 1;
        if (g->lvl == &WATER_BONUS_LEVEL || g->lvl == &WATER_TUNNEL_LEVEL) {
            /* 5-2 / 6-2 underwater bonus room (mouth col 62) and the 8-4 underwater tunnel
             * (mouth col 68): the sideways water pipe is entered by swimming right into it
             * (SideExitPipeEntry, 52 frames), not the ending area.  Do not reload the timer
             * on every frame spent inside the mouth. */
            if (g->pipe_scene == 0) {
                g->pipe_scene = 5; g->pipe_timer = 52;
                p->vx = 0.0f; p->vy = 0.0f; p->xs_speed = 0; p->ys_speed = 0;
            }
            return;
        }
        int ox = (int)floorf(p->x) - 2;
        if ((ox & 0x0f) != 0) {
            int cam_page = (int)floorf(g->cam_x) >> 8;
            g->pipe_timer = (cam_page == 0) ? 160 : 52; /* AreaChangeTimerData */
        }
        int col = (int)floorf((float)xs / TS);
        g->water_pipe_col = col;
        g->water_pipe_stop_x = (float)(col * TS + 2); /* EnterSidePipe stops on X & $0f == 0 */
        g->pipe_scene = 11;                           /* GameEngineSubroutine = 2 */
        return;
    }
    /* StopPlayerMove -> ImpedePlayerMove */
    if (side_code == 1) {
        /* right side probes hit: a rightward speed is stopped and the player pushed back */
        if (p->xs_speed >= 0) { p->xs_speed = 0; p->x -= 1.0f; p->vx = 0.0f; }
        p->collision_bits &= ~1;
    } else {
        if (p->xs_speed < 0) { p->xs_speed = 0; p->x += 1.0f; p->vx = 0.0f; }
        p->collision_bits &= ~2;
    }
}

/* PlayerBGCollision (11902) in a water area. */
static void water_bg_collision(Game *g) {
    Player *p = &g->p;
    int h = player_h(g);
    bool big_stand = (h == PLAYER_H_BIG); /* big and not crouching */
    p->pstate = 1; /* default state for swimming */
    int Y = player_y_pos(g);
    int yh = player_y_high(g);
    if (yh != 1 || Y >= 0xcf) return;
    p->collision_bits = 0xff;

    /* --- head (ChkCollSize / HeadChk / BlockBufferColli_Head) --- */
    int upper_ext = big_stand ? 0x20 : 0x10; /* PlayerBGUpperExtent: big $20, small/crouch $10 */
    if (Y >= upper_ext) {
        int hx = (int)floorf(p->x) + 6; /* original X + 8 */
        int hy = Y + (big_stand ? 2 : 18);
        uint8_t m = water_mtile_at(g, hx, hy);
        if (m != 0) {
            if (m == 0xc2 || m == 0xc3) {
                water_collect_coin(g, hx, hy);
            } else if (p->ys_speed < 0 && (Y & 0x0f) >= 4) {
                if (water_solid_mtile(m)) {
                    if (m != 0x26) sfx(g, SND_BUMP); /* SolidOrClimb: no bump for $26 */
                }
                /* SolidOrClimb / NYSpd (water: non-solid metatiles also stop the ascent): */
                p->ys_speed = 1;
                p->vy = 1.0f;
            }
        }
    }

    /* --- feet (DoFootCheck / ChkFootMTile / LandPlyr) --- */
    if (Y < 0xcf) {
        int fx1 = (int)floorf(p->x) + 1;  /* original X + 3 */
        int fx2 = (int)floorf(p->x) + 10; /* original X + 12 */
        int fy = Y + 32;
        uint8_t m1 = water_mtile_at(g, fx1, fy);
        if (m1 == 0xc2 || m1 == 0xc3) { water_collect_coin(g, fx1, fy); return; }
        uint8_t m2 = water_mtile_at(g, fx2, fy);
        if (m1 == 0) {
            if (m2 == 0) m1 = 0;
            else if (m2 == 0xc2 || m2 == 0xc3) { water_collect_coin(g, fx2, fy); return; }
            else m1 = m2;
        }
        if (m1 != 0 && p->ys_speed >= 0) {
            /* In water the fall speed is capped at 4 px/frame, so whenever a foot probe
             * reaches a solid tile the feet's low nibble (Y & $0f) is below 5: LandPlyr. */
            if ((Y & 0x0f) < 5) {
                int ny = Y & ~0x0f;
                p->y = (float)(ny - h + 32);
                p->ys_speed = 0; p->ys_force = 0; p->vy = 0.0f;
                g->stomp_chain = 0; /* StompChainCounter */
                p->pstate = 0;      /* InitSteP */
            }
        }
    }

    /* --- sides (DoPlayerSideCheck / SideCheckLoop) --- */
    for (int pass = 0; pass < 2; pass++) {
        int side_code = (pass == 0) ? 2 : 1; /* $00: 2 = left probes, 1 = right probes */
        int xs = (int)floorf(p->x) + (pass == 0 ? 0 : 11); /* original X+2 / X+13 */
        bool bhalf = false;
        if (Y >= 0x20) {
            if (Y >= 0xe4) return;
            int py1 = Y + (big_stand ? 8 : 24);
            uint8_t m = water_mtile_at(g, xs, py1);
            if (m != 0) {
                if (m == 0x1c || m == 0x6b) bhalf = true; /* pipe tops are skipped */
                else { water_side_metatile(g, m, xs, py1, side_code); return; }
            }
        }
        (void)bhalf;
        /* BHalf */
        if (Y < 0x08 || Y >= 0xd0) return;
        int py2 = Y + 24;
        uint8_t m = water_mtile_at(g, xs, py2);
        if (m != 0) { water_side_metatile(g, m, xs, py2, side_code); return; }
    }
}

static int game_joy_bits(GameInput c) {
    return (c.right ? 1 : 0) | (c.left ? 2 : 0) | (c.down ? 4 : 0) | (c.up ? 8 : 0) |
           (c.start ? 0x10 : 0) | (c.select ? 0x20 : 0) | (c.b ? 0x40 : 0) | (c.a ? 0x80 : 0);
}

/* One frame of the original PlayerCtrlRoutine + GameEngine parts that belong to the player in
 * a water area (movement, block collision, animation, fireball).  */
static void update_player_water(Game *g, GameInput in) {
    Player *p = &g->p;
    int Y = player_y_pos(g);
    int yh = player_y_high(g);

    /* --- PlayerCtrlRoutine: controller bits --- */
    GameInput ctl = in;
    if (yh != 1 || Y >= 0xd0) memset(&ctl, 0, sizeof(ctl)); /* DisJoyp: near top/bottom edge */
    int joy = game_joy_bits(ctl);
    int lr = (ctl.right ? 1 : 0) | (ctl.left ? 2 : 0);
    /* Down on the floor cancels the direction bits. */
    if (ctl.down && p->pstate == 0 && lr != 0) { ctl.left = ctl.right = ctl.up = ctl.down = false; lr = 0; }
    /* CrouchingFlag: Super/Fire Mario standing on the floor with Down held. */
    if (p->power > 0) {
        bool want_crouch = (p->pstate == 0) && ctl.down;
        if (want_crouch && !p->crouch) {
            p->y += (float)(PLAYER_H_BIG - PLAYER_H_SMALL);
            p->crouch = 1;
        } else if (!want_crouch && p->crouch) {
            if (!solid_px(g, p->x + 2.0f, p->y - 14.0f) && !solid_px(g, p->x + 10.0f, p->y - 14.0f)) {
                p->y -= (float)(PLAYER_H_BIG - PLAYER_H_SMALL);
                p->crouch = 0;
            }
        }
    }
    Y = player_y_pos(g);
    bool a_now = ctl.a;
    bool b_now = ctl.b;
    bool shrink = (p->state == 1); /* PlayerChangeSizeFlag: PlayerPhysicsSub still runs, movement subs are skipped */
    if (p->anim_timer > 0) p->anim_timer--; /* DecTimers: PlayerAnimTimer */

    /* --- PlayerPhysicsSub: CheckForJumping / ProcJumping / InitJS --- */
    if (p->swim_timer > 0) p->swim_timer--; /* DecTimers: JumpSwimTimer ($0782) */
    bool a_edge = a_now && !p->prev_a;
    if (a_edge) {
        bool init = false;
        if (p->pstate == 0) init = true;
        else if (p->swim_timer != 0) init = true;
        else if (p->ys_speed >= 0) init = true;
        if (init) {
            p->swim_timer = 0x20;
            p->ys_dummy = 0; p->ys_force = 0;
            p->swim_origin = Y;
            p->pstate = 1;
            int yi = p->whirlpool_flag ? 6 : 5;
            p->v_force = JMF_DATA[yi]; p->v_force_down = FMF_DATA[yi];
            p->ys_force = IMF_DATA[yi]; p->ys_speed = YSP_DATA[yi];
            sfx(g, SND_STOMP); /* Sfx_EnemyStomp = swim / stomp sound */
            if (Y < 0x14) p->ys_speed = 0; /* cannot swim above the water level */
        }
    }

    /* --- X_Physics (6139) with AreaType 0 --- */
    int yidx, z;
    if (p->pstate == 0) { yidx = 2; z = 1; }         /* ProcPRun -> ChkRFast: +/-1.0, friction $98 */
    else if (p->xs_abs >= 0x19) { yidx = 0; z = 0; } /* GetXPhy: +/-2.5, friction $e4 */
    else { yidx = 1; z = 1; }                        /* ChkRFast: +/-1.5, friction $98 */
    static const int W_MAXL[4] = { -0x28, -0x18, -0x10, -0x0c }; /* MaxLeftXSpdData */
    static const int W_MAXR[4] = {  0x28,  0x18,  0x10,  0x0c }; /* MaxRightXSpdData */
    static const int W_FRIC[3] = { 0xe4, 0x98, 0xd0 };           /* FrictionData */
    int maxl = W_MAXL[yidx], maxr = W_MAXR[yidx];
    int flo = W_FRIC[z], fhi = 0;
    int fdir = (p->facing > 0) ? 1 : 2;
    if (fdir != p->moving_dir) { fhi = flo >> 7; flo = (flo << 1) & 0xff; }

    /* --- PlayerMovementSubs: OnGroundStateSub / JumpSwimSub --- */
    if (!shrink) {
        if (p->pstate == 0) {
            /* OnGroundStateSub */
            water_get_anim_speed(g, joy);
            if (lr != 0) p->facing = (lr & 1) ? 1 : -1;
            water_impose_friction(p, lr, flo, fhi, maxl, maxr);
            water_move_horiz(g);
        } else {
            /* JumpSwimSub: DumpFall (falling gravity) unless A is held since the previous frame
             * or the stroke has not risen yet (JumpOrigin - Y < 1); while rising with A held
             * the weak upward force stays. */
            bool dump = false;
            if (p->ys_speed >= 0) dump = true;
            else if (a_now && p->prev_a) dump = false;
            else {
                int diff = (p->swim_origin - (Y & 0xff)) & 0xff;
                dump = (diff >= 1);
            }
            if (dump) p->v_force = p->v_force_down;
            /* ProcSwim (SwimmingFlag set) */
            water_get_anim_speed(g, joy);
            if (Y < 0x14) p->v_force = 0x18;
            if (lr != 0) p->facing = (lr & 1) ? 1 : -1;
            if (lr != 0) water_impose_friction(p, lr, flo, fhi, maxl, maxr);
            water_move_horiz(g);
            water_impose_gravity(g, p->v_force, 4);
        }
        /* Player_MovingDir update after PlayerMovementSubs */
        if (p->xs_speed > 0) p->moving_dir = 1;
        else if (p->xs_speed < 0) p->moving_dir = 2;
    }

    /* --- PlayerBGCollision (skipped while the sideways pipe entry routine runs:
     * GameEngineSubroutine 2 < 4 -> ExPBGCol) --- */
    if (g->pipe_scene != 11) {
        water_bg_collision(g);
        p->on_ground = (p->pstate == 0) ? 1 : 0;
    }

    /* --- PlayerGfxHandler -> ProcessPlayerAction + AnimationControl --- */
    if (p->pstate == 1) {
        /* ActionSwimming: 3 frames, animated while JumpSwimTimer or PlayerAnimCtrl is set or
         * A is held; otherwise the current frame stays. */
        if (p->swim_timer != 0 || p->anim != 0 || a_now) {
            if (p->anim_timer == 0) {
                p->anim_timer = p->anim_set;
                p->anim = (p->anim + 1) % 3;
            }
        }
    } else {
        /* ProcOnGroundActs: standing, crouching and skidding reset the frame control. */
        bool none = (p->crouch != 0) || (p->xs_speed == 0 && lr == 0);
        bool skid = false;
        if (!none && p->xs_abs >= 0x09) {
            int md = p->moving_dir, fd = (p->facing > 0) ? 1 : 2;
            if ((md & fd) == 0) skid = true;
        }
        if (none || skid) { p->anim = 0; p->anim_timer = 0; }
        else if (p->anim_timer == 0) {
            p->anim_timer = p->anim_set;
            p->anim = (p->anim + 1) % 3;
        }
    }

    p->vx = (float)p->xs_speed / 16.0f;
    p->vy = (float)p->ys_speed;

    /* --- ProcFireball_Bubble: the fireball part (B edge; status 2 = Fiery, not crouching,
     * on screen; SlotCheck: the original alternates two slots by FireballCounter, spawn_fireball
     * handles the two-slot limit). --- */
    bool b_edge = b_now && !p->prev_b;
    if (b_edge && p->power == 2 && !p->crouch && yh == 1) spawn_fireball(g);

    p->prev_a = a_now;
    p->prev_b = b_now;

    update_player_tail(g, in);
}

/* JumpspringHandler (6628), run in the enemy loop after the player's control routine and
 * before rendering.  TimerControl is always 0 here.  While JumpspringAnimCtrl (js_anim) is
 * 1..4 (four frames each, JumpspringTimer reloaded with 4 when it expires):
 *   y = anim - 1 indexes Jumpspring_Y_PosData {$08,$10,$08,$00} and the frame table
 *   JumpspringFrameOffsets {$18,$19,$1a,$19,$18}.  With bit 1 of y clear the player is
 *   pushed DOWN 2 px (anim 1 and 2), with bit 1 set UP 2 px (anim 3 and 4).  From y >= 1 on
 *   a fresh A press sets JumpspringForce = $f4 (js_force_hi); on y == 3 (last frame of
 *   anim 4) the stored force becomes the player's vertical speed and the animation stops
 *   (BounceJS clears the anim control BEFORE drawing, so the idle frame $18 is drawn at
 *   the fixed Y).  a_edge is A pressed now and not pressed last frame (SaveAB). */
static void update_springs(Game *g, bool a_edge) {
    Player *p = &g->p;
    if (p->dead) {
        g->js_anim = 0; g->js_timer = 0; g->js_spring = 0; g->js_draw_anim = 0;
        return;
    }
    Spring *sp = (g->js_spring > 0 && g->js_spring <= g->nsprings) ? &g->springs[g->js_spring - 1] : NULL;
    int base_y = sp ? sp->fixed_y : SPRING_FIXED_Y;
    if (g->js_anim != 0) {
        static const int POS_DATA[4] = { 8, 16, 8, 0 }; /* Jumpspring_Y_PosData */
        int y = g->js_anim - 1;
        if (y < 0) y = 0;
        if (y > 3) y = 3;
        if (y & 2) p->y -= 2.0f; else p->y += 2.0f;
        int spr_y = base_y + POS_DATA[y];
        int draw_anim = g->js_anim;
        if (y >= 1 && a_edge) g->js_force_hi = 1;
        if (y == 3) {
            p->vy = g->js_force_hi ? SPRING_VEL_HI : SPRING_VEL_LO;
            p->on_ground = 0; p->ride = 0; p->jump_hold = 0;
            g->js_anim = 0;
            draw_anim = 0; /* BounceJS stops the animation before DrawJSpr */
            spr_y = base_y;
        }
        g->js_draw_anim = draw_anim;
        g->js_draw_y = spr_y;
        if (g->js_anim != 0 && g->js_timer == 0) {
            g->js_timer = 4;
            g->js_anim++;
        }
    } else {
        g->js_draw_y = base_y;
    }
}

#if ENABLE_DEV_MENU
/* HIGH JUMP dev cheat: initial upward speed for a jump with the sprite top at p->y so that
 * holding A for the whole ascent (held-jump gravity GRAVITY_HOLD every tick) brings the
 * sprite top exactly to the top edge of the screen (y = 0).  The discrete rise is
 * sum_{k=1..N} (v - k * GRAVITY_HOLD), which equals v^2 / (2g) - v/2 + O(g), so
 * v = sqrt(2 * g * rise) + g / 2.  Releasing A early switches to the normal gravity GRAVITY
 * and lowers the apex, so the longer the button is held, the higher the jump. */
static float high_jump_vel(const Player *p) {
    float rise = p->y;
    if (rise < 1.0f) rise = 1.0f;
    return -(sqrtf(2.0f * GRAVITY_HOLD * rise) + GRAVITY_HOLD * 0.5f);
}
#endif

static void update_player_play(Game *g, GameInput in) {
    Player *p = &g->p;

    /* flagpole slide / walk to the castle (state 2/3 only once the flag pole has been grabbed) */
    if (g->flag_phase > 0 && (p->state == 2 || p->state == 3)) { update_flag_sequence(g); return; }

    if (p->invuln > 0) p->invuln--;
    if (p->fire_cd > 0) p->fire_cd--;
    if (p->star_timer > 0) {
        p->star_timer--;
        g->star_music_timer = p->star_timer;
    }

    if (p->state == 1) {
        if (p->power > 0) {
            /* growing (PlayerChangeSize, subroutine $09): the player is frozen for the whole
             * change-size animation (position was already adjusted) */
            p->state_timer--;
            if (p->state_timer <= 0) p->state = 0;
            return;
        }
        /* shrinking after damage (PlayerInjuryBlink): state_timer runs 55 -> 1.  While it is
         * >= 40 (the first 15 frames, TimerControl $ff..$f1) the player is frozen; from frame
         * 16 on PlayerCtrlRoutine runs again, so he falls through to the normal control and
         * physics below while the shrink frames keep playing in the renderer. */
        p->state_timer--;
        if (p->state_timer <= 0) p->state = 0;
        if (p->state_timer >= 40) return;
    }

    if (p->climb) {
        /* on a vine (original Player_State 3): ClimbingSub + grip check; Vine_AutoClimb may
         * start the cloud area change (pipe_scene 10) */
        update_climb(g, in);
        if (g->pipe_scene == 0) {
            player_bg_coin_head_feet(g); /* PlayerBGCollision still runs while climbing */
            update_player_tail(g, in);
        }
        return;
    }
    if (in_water(g)) {
        /* Water area (2-2, 7-2): the original swimming physics replaces the land model. */
        update_player_water(g, in);
        return;
    }
    /* A land jump mode left over while the player is grounded or was placed/cancelled by
     * external logic (jump_hold cleared) must not leak into a later airborne state. */
    if (p->land_jump && (p->on_ground || !p->jump_hold)) {
        p->land_jump = 0;
        p->jump_hold = 0;
    }
    if (p->swim_timer > 0) p->swim_timer--; /* DecTimers: JumpSwimTimer ($0782) on land */

    /* Moving lifts (World 1-3, cloud areas, 1-2, small lifts of 2-4/5-4): carry the player with
     * the platform he stands on. */
    if (p->ride > 0) {
        Platform *pl = &g->platforms[p->ride - 1];
        if (!pl->active) {
            release_ride(g); p->on_ground = 0;
        } else if (pl->small) {
            /* PositionPlayerOnS_Plat (11839) + PositionPlayerOnVPlat (11846): the box selected
             * by PlatformCollisionFlag is at Y (flag 2) or (Y + $80) & $ff (flag 1), and the
             * carry stops when that box is not on screen (CheckPlayerVertical: box top
             * below $20, or player box top >= $d0 = 208 -> by not in $20..$ef). */
            int by = (int)platform_top_y(pl);
            if (pl->col_flag == 0 || by < 32 || by >= 240) {
                release_ride(g); p->on_ground = 0;
            } else {
                float ldx = pl->x - pl->prev_x;
                if (ldx != 0.0f) {
                    p->x += ldx;
                    if (p->x < 0.0f) p->x = 0.0f;
                    if (p->x + PLAYER_W_SMALL > g->level_w) p->x = g->level_w - PLAYER_W_SMALL;
                }
                p->y = (float)by - (float)player_h(g);
                p->on_ground = 1;
            }
        } else if (pl->mode == 5 || pl->mode == 6) {
            /* Balance / drop platform (PositionPlayerOnVPlat 11846 + CheckPlayerVertical): only
             * a platform with Y_HighPos == 1 and a top on screen carries the player.  Once the
             * box top is at $f0 (240) the player's 32-px box top reaches $d0 (208), the collision
             * check stops and he falls off (the drop platform stops there, the balance pair
             * keeps falling). */
            if (pl->y_high != 1 || pl->y < 32.0f || pl->y >= 240.0f) {
                release_ride(g); p->on_ground = 0;
            } else {
                p->y = pl->y - (float)player_h(g);
                p->on_ground = 1;
            }
        } else if ((pl->mode == 3 || pl->mode == 4) && pl->y >= 240.0f) {
            /* 1-2 large lifts: CheckPlayerVertical / PositionPlayerOnVPlat stop carrying the
             * player once his box top (lift Y - 32) reaches $d0 = 208 at the bottom of the
             * screen; he then falls off the lift (down-lift going off the bottom, or an
             * up-lift that has wrapped around to the bottom) and drops to his death. */
            release_ride(g); p->on_ground = 0;
        } else {
            float ldx = pl->x - pl->prev_x;
            if (ldx != 0.0f) {
                p->x += ldx;
                if (g->cloud_override && p->x > g->cam_x + 241.0f) p->x = g->cam_x + 241.0f;
                if (p->x < 0.0f) p->x = 0.0f;
                if (p->x + PLAYER_W_SMALL > g->level_w) p->x = g->level_w - PLAYER_W_SMALL;
            }
            p->y = pl->y - (float)player_h(g);
            p->on_ground = 1;
        }
    }

    bool spring_anim = (g->js_anim != 0);
    if (spring_anim) {
        /* JumpspringAnimCtrl != 0: JumpSwimSub / OnGroundStateSub skip MovePlayerVertically
         * and CheckForJumping -> NoJump, MovePlayerHorizontally returns at once, while the
         * on-ground horizontal physics (speed, facing) and PlayerBGCollision -> InitSteP
         * (Player_State = 0) keep running.  Only JumpspringHandler moves the player, by 2 px
         * per frame; the launch speed is written by update_springs when the animation ends. */
        p->on_ground = 1;
        p->ride = 0;
        p->vy = 0.0f;
    }

    bool big = p->power > 0;
    if (big && in.down && p->on_ground) {
        if (!p->crouch) { p->y += (PLAYER_H_BIG - PLAYER_H_SMALL); p->crouch = 1; }
    } else if (p->crouch && (!in.down || !p->on_ground)) {
        if (!solid_px(g, p->x + 2.0f, p->y - (PLAYER_H_BIG - PLAYER_H_SMALL)) &&
            !solid_px(g, p->x + PLAYER_W_SMALL - 2.0f, p->y - (PLAYER_H_BIG - PLAYER_H_SMALL))) {
            p->y -= (PLAYER_H_BIG - PLAYER_H_SMALL);
            p->crouch = 0;
        }
    }

    /* InitJS chooses the jump class from the speed before this frame's horizontal update
     * (PlayerPhysicsSub runs before OnGroundStateSub in the original). */
    int jump_yi = jump_class_from_vx(p->vx);
    int dir = 0;
    if (!p->crouch) {
        if (in.left && !in.right) dir = -1;
        else if (in.right && !in.left) dir = 1;
    }
    float maxspd = (in.b && dir != 0) ? RUN_MAX : WALK_MAX;
    float acc = p->on_ground ? ACCEL : AIR_ACCEL;
    if (dir != 0) {
        p->facing = dir;
        p->vx += (float)dir * acc;
        if (p->vx > maxspd) p->vx = maxspd;
        if (p->vx < -maxspd) p->vx = -maxspd;
    } else if (p->on_ground) {
        if (p->vx > FRICTION) p->vx -= FRICTION;
        else if (p->vx < -FRICTION) p->vx += FRICTION;
        else p->vx = 0;
    }
    if (g->pipe_scene > 0) {
        /* pipe-intro scene pacing: calm walk to the pipe, then EnterSidePipe's 0.5 px/frame */
        float cap = (g->pipe_scene == 1) ? 0.9f : 0.5f;
        if (p->vx > cap) p->vx = cap;
        if (p->vx < -cap) p->vx = -cap;
    }

    /* Jump (A edge) and vertical movement: InitJS / JumpSwimSub / ImposeGravity (5922-6123,
     * 7704).  A normal land jump runs on the original 8-bit fixed-point registers through
     * land_jump (JumpMForceData / FallMForceData and the 1/16-px horizontal speed classes);
     * the special airborne paths (dev HIGH JUMP, GOD MODE rescue, jumpspring launches,
     * float falls/stomp bounces) keep the calibrated float model. */
    bool a_now = in.a;
    bool a_prev_frame = (p->prev_a != 0);
    bool jump_pressed = a_now && !a_prev_frame;
    p->prev_a = in.a;
    if (jump_pressed && p->on_ground && !p->crouch && !spring_anim) {
        p->on_ground = 0;
        release_ride(g);
        p->jump_hold = 1;
        sfx(g, (p->power > 0) ? SND_JUMP_BIG : SND_JUMP);
#if ENABLE_DEV_MENU
        if (devmenu_high_jump()) {
            p->land_jump = 0;
            p->vy = high_jump_vel(p);
        } else
#endif
        {
            land_jump_begin(g, jump_yi);
        }
    }
    float move_dy = p->vy;
    if (spring_anim) {
        p->jump_hold = 0; p->land_jump = 0; p->vy = 0.0f; move_dy = 0.0f;
    } else if (p->land_jump) {
        /* JumpSwimSub + MovePlayerVertically: A held on this and the previous frame keeps
         * the weak JumpMForceData gravity; releasing A (or starting to fall) dumps it to
         * FallMForceData for the rest of the jump. */
        move_dy = land_jump_step(g, a_now, a_prev_frame);
    } else {
        if (!in.a) p->jump_hold = 0;
        if (p->vy < 0 && p->jump_hold) p->jump_hold = 1;
        float grav = (p->vy < 0 && p->jump_hold && in.a) ? GRAVITY_HOLD : GRAVITY;
        if (!p->on_ground) {
            p->vy += grav;
            if (p->vy > MAX_FALL) p->vy = MAX_FALL;
        }
        move_dy = p->vy;
#if ENABLE_DEV_MENU
        /* HIGH JUMP: the ascent never passes the top edge of the screen (sprite top y = 0) */
        if (devmenu_high_jump() && p->vy < 0.0f && p->y + p->vy < 0.0f) {
            p->y = 0.0f;
            p->vy = 0.0f;
            move_dy = 0.0f;
        }
#endif
    }

    /* fireball */
    bool b_pressed = in.b && !p->prev_b;
    p->prev_b = in.b;
    if (b_pressed && p->power == 2) spawn_fireball(g);

    if (!spring_anim) {
        move_player_x(g, p->vx);
        move_player_y(g, move_dy);
        /* PlayerBGCollision order: head probe, feet probes, then the side probes; a coin taken
         * by the head or feet returns from the original routine before the side check. */
        bool got_coin = (g->pipe_scene == 0 && player_bg_coin_head_feet(g));
        /* SideExitPipeEntry (GameEngineSubroutine 2): PlayerBGCollision is skipped, so the
         * scripted walk behind the pipe ignores its solid cells. */
        if (!got_coin && g->pipe_scene != 5 && g->pipe_scene != 7) player_side_collision_land(g);
        small_lift_collisions(g);
        large_platform_collisions(g);
        balance_drop_collisions(g);
    } else if (g->pipe_scene == 0) {
        /* JumpspringAnimCtrl != 0: PlayerBGCollision (and its coin probes) still runs */
        player_bg_coin_head_feet(g);
    }
    /* PlayerBGCollision side check -> HandleClimbing: touching a climbable vine cell (with the
     * player's own X low nibble in 6..9) puts the player on the vine (PutPlayerOnVine) */
    if (!spring_anim && p->state == 0 && climb_x_ok(p)) {
        int vci = climb_side_cell(g, p);
        if (vci >= 0) {
            grab_vine(g, vci / MAX_ROWS);
            update_player_tail(g, in);
            return;
        }
    }
    /* walked off the lift? */
    if (!spring_anim && p->ride > 0 && p->on_ground) {
        Platform *pl = &g->platforms[p->ride - 1];
        if (p->x + PLAYER_W_SMALL <= pl->x || p->x >= pl->x + (float)pl->w) {
            release_ride(g); p->on_ground = 0;
        }
    }
    /* walked off a ledge? Without this check on_ground stays set over a pit and the
     * player keeps walking on thin air.  (Not while the jumpspring is animating: the
     * $67/$68 metatiles under the player are not solid and PlayerBGCollision -> InitSteP
     * keeps Player_State = 0 there.) */
    if (!spring_anim && g->js_anim == 0 && p->on_ground && p->ride == 0) {
        float feet = p->y + (float)player_h(g) + 0.5f;
        if (!solid_px(g, p->x + 2.0f, feet) && !solid_px(g, p->x + PLAYER_W_SMALL - 2.0f, feet)) {
            p->on_ground = 0;
        }
    }
    /* Walk / run animation, following GetPlayerAnimSpeed + AnimationControl from the original:
     * the timer counts down every tick; when it expires the frame advances (walk1 -> walk2 ->
     * walk3 -> walk1) and the timer is reloaded with 2 (running), 4 (moderate) or 7 (slow)
     * ticks depending on the absolute horizontal speed. Standing, skidding, crouching and
     * being airborne reset the frame control to 0. */
    {
        float sp = fabsf(p->vx);
        int skid = p->on_ground && !p->crouch && sp >= 0.5625f && ((p->vx > 0.0f) != (p->facing > 0));
        int walking = p->on_ground && !p->crouch && !skid && (sp > 0.001f || dir != 0);
        if (p->anim_timer > 0) p->anim_timer--;
        if (!walking) {
            p->anim = 0; p->anim_timer = 0;
        } else if (p->anim_timer == 0) {
            p->anim_timer = sp >= 1.75f ? 2 : (sp >= 0.875f ? 4 : 7);
            p->anim = (p->anim + 1) % 3;
        }
    }

    update_player_tail(g, in);
}

/* Bounce off a stomped enemy (EnemyStomped / SBnce: Player_Y_Speed = $fc = -4).  The
 * horizontal speed is left untouched, so Mario keeps moving forward past the enemy.
 * During an original land jump (land_jump) only Y_Speed is set, exactly like SBnce: the
 * running JumpSwimSub keeps the current VerticalForce (weak while A is still held on the
 * ascent -> high bounce; already dumped to FallMForceData once A was released or Mario was
 * falling -> low bounce).  A float-mode fall (seeded tests / ordinary ledge falls) uses the
 * calibrated STOMP_VEL with the held-A float gravity as before. */
static void stomp_bounce(Player *p) {
#if ENABLE_DEV_MENU
    if (devmenu_high_jump()) {
        p->land_jump = 0;
        p->vy = high_jump_vel(p);
        p->on_ground = 0;
        p->jump_hold = 1;
        return;
    }
#endif
    if (p->land_jump) {
        p->ys_speed = -4;
        p->vy = -4.0f;
        p->on_ground = 0;
        p->jump_hold = 1;
        return;
    }
    p->vy = STOMP_VEL;
    p->on_ground = 0;
    p->jump_hold = 1;
}

/* HandlePECollisions kick: a resting shell (port state 3 = original Enemy_State 4 without the
 * d7 "moving" bit) touched by the player - from the side, from below or landed on from above -
 * is set in motion away from the player at once (EnemyFacePlayer + KickedShellXSpdData) with
 * Sfx_EnemySmack and 400 points.  The player is NOT bounced and keeps his own speed: jumping
 * on a resting shell kicks it away instead of bouncing on it again. */
static void kick_shell(Game *g, Enemy *e) {
    e->state = 4;
    if (g->p.x + 6.0f < e->x + (float)e->w * 0.5f) {
        e->vx = 3.2f; e->dir = 1;
    } else {
        e->vx = -3.2f; e->dir = -1;
    }
    /* HandlePECollisions (11358-11373): kicking a resting shell sets up a floatey number with
     * control 3 + StompChainCounter while the shell's EnemyIntervalTimer is >= 3 (so 400 with
     * no chain, 500 right after a stomp, ...); in the last three 21-frame ticks before the
     * shell revives KickedShellPtsData = { $0a, $06, $04 } gives 8000/1000/500.  A kick does
     * not increment StompChainCounter, and the points pay out five frames later. */
    int ticks = (e->timer + 20) / 21; /* port frame timer -> original interval ticks (21 frames each) */
    int control;
    if (ticks >= 3) {
        control = 3 + g->stomp_chain;
    } else {
        static const int KICKED_PTS[3] = { 10, 6, 4 }; /* KickedShellPtsData, EnemyIntervalTimer 0..2 */
        control = KICKED_PTS[ticks < 0 ? 0 : ticks];
    }
    add_floatey(g, e->x, e->y, control);
    sfx(g, SND_KICK);
}

static void player_enemy_collisions(Game *g) {
    Player *p = &g->p;
    if (p->dead || p->state != 0) return;
    int ph = player_h(g);
    float px1 = p->x, px2 = p->x + PLAYER_W_SMALL;
    float py1 = p->y, py2 = p->y + (float)ph;
    for (int i = 0; i < MAX_ENEMIES; i++) {
        Enemy *e = &g->enemies[i];
        if (!e->active || e->state == 2) continue;
        /* a Bullet Bill that was just fired (state 0) is not handled until its activation frame
         * (BulletBillHandler sets the direction/speed and state 1 before PlayerEnemyCollision) */
        if (e->type == EN_BULLET && e->state == 0) continue;
        if (game_is_firebar(e->type)) {
            /* FirebarCollision (9797): every drawn fireball sprite (centre + balls) is tested
             * against the player: skip while offscreen right (ProcFirebar SkipFBar), while
             * star power is active or while the player is off screen vertically.
             *   Y: probe Player_Y_Position+24 for small/crouching big Mario, or +0, +12 and +24
             *      for standing big Mario (FirebarYPos = $0c/$18, the first probe is +0);
             *      hit when |probe - ball Y| < 8.
             *   X: hit when |(player sprite X + 4) - ball X| < 8, where the original
             *      Sprite_X_Position+4 is Player_Rel_XPos (= Player_X_Position) and the port's
             *      p.x is original X + 2, so the probe is p.x + 2; balls with screen X >= 240
             *      are skipped (cmp #$f0). */
            float fsx = e->x - g->cam_x;
            if (fsx > 255.0f) continue;
            if (p->star_timer > 0) continue;
            int box_top = (int)floorf(p->y) + (ph - 32);
            bool low_only = (ph == PLAYER_H_SMALL) || p->crouch;
            int nballs = game_firebar_balls(e);
            bool hit = false;
            for (int k = -1; k < nballs && !hit; k++) {
                int dx = 0, dy = 0;
                if (k >= 0) game_firebar_ball(e, k, &dx, &dy);
                int bx_scr = game_world_sx(g, e->x) + dx;
                if (bx_scr >= 240) continue; /* cmp #$f0 -> Chk2Ofs */
                int by = (int)floorf(e->y) + dy;
                float xdiff = (p->x + 2.0f) - ((float)floorf(e->x) + (float)dx);
                if (xdiff < 0.0f) xdiff = -xdiff;
                if (xdiff >= 8.0f) continue;
                int nprobe = low_only ? 1 : 3;
                static const int big_off[3] = { 0, 12, 24 };
                for (int t = 0; t < nprobe; t++) {
                    int probe = box_top + (low_only ? 24 : big_off[t]);
                    int ydiff = probe - by;
                    if (ydiff < 0) ydiff = -ydiff;
                    if (ydiff < 8) { hit = true; break; }
                }
            }
            if (hit) {
                hurt_player(g);
                if (p->dead) return;
            }
            continue;
        }
        if (e->type == EN_PIRANHA && e->state < 8) continue;
        float ex = e->x, ey = e->y, ew = (float)e->w, eh = (float)e->h;
        bool overlap;
        if (e->type == EN_PODOBOO || e->type == EN_BLOOBER || e->type == EN_CHEEP ||
            e->type == EN_FLY_CHEEP || e->type == EN_SPINY || e->type == EN_BULLET) {
            /* SmallBBox $09 (BoundBoxCtrlData+$24: 3, $0e, $0d, $14): [X+3, X+13] x [Y+14, Y+20]
             * relative to the object's X and Enemy_Y_Position (e->y = top of the 24-px sprite).
             * Podoboo, Bloober, the swimming / flying Cheep Cheep, the Spiny (egg and walker)
             * and Bullet Bill (FireCannon Enemy_BoundBoxCtrl = $09) all use this small box. */
            overlap = px2 > ex + 3.0f && px1 < ex + 13.0f && py2 > ey + 14.0f && py1 < ey + 20.0f;
        } else if (e->type == EN_LAKITU) {
            /* TallBBox $03 (BoundBoxCtrlData+$0c: 2, 9, 14, 21): [X+2, X+14] x [Y+9, Y+21]. */
            overlap = px2 > ex + 2.0f && px1 < ex + 14.0f && py2 > ey + 9.0f && py1 < ey + 21.0f;
        } else if (e->type == EN_BOWSER) {
            /* BoundBoxCtrl $0a for both halves: front [X, X+16] x [Y+2, Y+21], rear
             * [rearX, rearX+16] x [Y+8+2, Y+8+21]. */
            float rx = bowser_rear_x(e);
            overlap = (px2 > ex && px1 < ex + 16.0f && py2 > ey + 2.0f && py1 < ey + 21.0f) ||
                      (px2 > rx && px1 < rx + 16.0f && py2 > ey + 10.0f && py1 < ey + 29.0f);
        } else if (e->type == EN_HAMMER) {
            /* BoundBoxCtrl $0b (BoundBoxCtrlData+$16: 4, 4, $0c, $1c): [X+4, X+12] x [Y+4, Y+28]
             * -- 4 px taller than the 24-px sprite box on both sides. */
            overlap = px2 > ex + 4.0f && px1 < ex + 12.0f && py2 > ey + 4.0f && py1 < ey + 28.0f;
        } else {
            overlap = px2 > ex && px1 < ex + ew && py2 > ey && py1 < ey + eh;
        }
        if (!overlap) { e->touch = 0; continue; } /* PlayerEnemyCollision clears d0 when apart */
        if (p->star_timer > 0) {
            /* star Mario knocks enemies out like a sliding shell (ShellOrBlockDefeat + smack) */
            if (e->type == EN_BOWSER) {
                /* star contact runs ShellOrBlockDefeat: state bit 5 is set, Bowser stays
                 * upright and falls (RunBowser -> MoveD_Bowser), 200 points + smack (the
                 * default ShellOrBlockDefeat value). */
                if (e->state == 0) {
                    e->state = 2; e->upside = 0; e->vx = 0; e->vy = 0;
                    e->bow_force = 0; e->bow_dummy = 0; e->bow_speed = 0;
                    add_score(g, 200); g->stat_enemies_killed++; sfx(g, SND_KICK);
                }
                continue;
            }
            defeat_enemy(g, e, false);
            continue;
        }
        /* Enemy_CollisionBits d0: the first frame of a contact is handled once and latched
         * until the two bodies separate (so a shell that was just kicked cannot be re-hit
         * on the very next frame while it is still sliding out from under the player) */
        if (e->touch) continue;
        e->touch = 1;
        if (e->type == EN_PODOBOO || e->type == EN_BOWSER_FIRE || game_is_firebar(e->type) ||
            e->type == EN_PIRANHA || e->type == EN_SPINY) {
            /* Spiny ($12) and its egg (state 5) always injure: HandlePECollisions branches to
             * ChkForPlayerInjury and EnemyStomped sends Spiny to InjurePlayer, so even a falling
             * Mario is hurt on contact. */
            hurt_player(g);
            if (p->dead) return;
            continue;
        }
        /* HandlePECollisions (11346): in a water area (AreaType 0) every contact with a normal
         * enemy (identifier < $15, anything but spiny / bullet bill / objects >= $15) hurts the
         * player -- there is no stomping underwater. */
        if (in_water(g)) {
            hurt_player(g);
            if (p->dead) return;
            continue;
        }
        bool stomp;
        if (e->type == EN_FLY_CHEEP || e->type == EN_LAKITU || e->type == EN_BULLET) {
            /* HandlePECollisions -> ChkForPlayerInjury for FlyingCheepCheep ($14), Lakitu ($11)
             * and BulletBill_CannonVar ($33), all >= Bloober: a falling player (Player_Y_Speed
             * > 0) stomps on any contact; when not falling the enemy is only stomped if
             * Player_Y_Position + 12 is above Enemy_Y_Position (the top of the 24-px sprite);
             * otherwise it hurts. */
            stomp = (p->vy > 0.0f) || ((float)player_y_pos(g) + 12.0f < e->y);
        } else {
            stomp = (p->vy > 0.0f) && (p->y + (float)ph - e->y < 12.0f) && (p->y + (float)ph - p->vy <= e->y + 6.0f);
            if (e->type == EN_BOWSER) stomp = false;
        }
        /* ChkETmrs (11380-11389): in the frame a stomp happened (StompTimer != 0) a side or
         * upward contact with a chain-capable enemy (original ID below Bloober $07: koopas,
         * buzzy beetle, goomba) counts as a stomp as well. */
        if (!stomp && g->stomp_timer != 0 &&
            (e->type == EN_GOOMBA || e->type == EN_KOOPA_GREEN || e->type == EN_KOOPA_RED ||
             e->type == EN_BUZZY || e->type == EN_HAMMER))
            stomp = true;
        if (stomp) {
            if (e->type == EN_GOOMBA) {
                kill_enemy(g, e, false, false);
                stomp_bounce(p);
            } else if (e->type == EN_KOOPA_GREEN || e->type == EN_KOOPA_RED || e->type == EN_BUZZY) {
                if (e->state == 4) {
                    /* stomping a sliding shell stops it in place (HandleStompedShellE: state 4
                     * with the d7 moving bit cleared), restarts its revival timer and counts
                     * in the stomp chain like any other koopa stomp */
                    e->state = 3; e->vx = 0; e->vy = 0; e->timer = SHELL_REVIVE_TICKS;
                    stomp_chain_register(g, e);
                    g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
                } else if (e->state == 3) {
                    /* landing on a RESTING shell does not bounce: in the original
                     * HandlePECollisions sees a koopa in state 4 without the d7 moving bit and
                     * kicks the shell away from the player at once (Sfx_EnemySmack + points);
                     * the player simply keeps falling to the ground */
                    kick_shell(g, e);
                } else {
                    /* walking koopa / buzzy beetle: withdraws into its shell right-side-up
                     * (EnemyStomped -> HandleStompedShellE: state 4 + RevivalRate timer, chain
                     * floatey number + bounce).  The type is kept so that a red koopa's shell
                     * stays red like in the original.  The shell stays exactly where the koopa
                     * was stomped (no teleporting back to the spawn point). */
                    stomp_chain_register(g, e);
                    e->y += (float)(e->h - 14); e->w = 14; e->h = 14;
                    e->state = 3; e->upside = 0; e->stun = 0; e->vx = 0; e->vy = 0; e->timer = SHELL_REVIVE_TICKS;
                    g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
                }
            } else if (e->type == EN_PARATROOPA || e->type == EN_PARATROOPA_JUMP) {
                /* ChkForDemoteKoopa: stomping a paratroopa (flying or GreenParatroopaJump)
                 * knocks its wings off and turns it into an ordinary walking koopa (400 points
                 * through SetupFloateyNumber, control 3 - NOT part of the chain) that walks
                 * away from the player. */
                add_floatey(g, e->x, e->y, 3);
                float away = ((e->x + (float)e->w * 0.5f) >= (p->x + 6.0f)) ? 1.0f : -1.0f;
                e->type = EN_KOOPA_GREEN; e->flying = false;
                e->state = 0; e->upside = 0; e->w = 14; e->h = 24;
                e->vx = 0.5f * away; e->dir = (away > 0.0f) ? 1 : -1;
                e->vy = 0.0f; e->timer = 0; e->pal = 1;
                sfx(g, SND_STOMP);
                stomp_bounce(p);
            } else if (e->type == EN_FLY_CHEEP) {
                /* EnemyStomped -> EnemyStompedPts: FlyingCheepCheep uses StompedEnemyPtsData[0]
                 * = 2 (200 points through SetupFloateyNumber; special enemies below $11 are not
                 * part of the stomp chain), Sfx_EnemyStomp, SetStun (Y_Position -= 2), state =
                 * $20 (defeated, flipped), InitVStf (Y_Speed = Y_MoveForce = 0), X_Speed = 0 and
                 * the stomp bounce.  The fish then falls straight down (MoveJ_EnemyVertically,
                 * see the state 2 branch of update_enemies). */
                add_floatey(g, e->x, e->y, 2);
                e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
                e->y_pos = (e->y_pos - 2) & 0xff;
                e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
                e->y_speed = 0; e->y_force = 0; e->vy = 0.0f; e->vx = 0.0f;
                g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
            } else if (e->type == EN_HAMMER) {
                /* EnemyStomped -> EnemyStompedPts: Hammer Bro uses StompedEnemyPtsData[1] = $06
                 * (1000 points through SetupFloateyNumber, not part of the stomp chain),
                 * Sfx_EnemyStomp, then SetStun + state $20: Y -= 2, InitVStf clears Y_Speed /
                 * Y_MoveForce / X_Speed, MovingDir restored (kept), stomp bounce.  The defeated
                 * Hammer Bro falls upside-down straight down (state 2 branch, MoveDefeatedEnemy
                 * with X_Speed 0). */
                add_floatey(g, e->x, e->y, 6);
                e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
                e->y -= 2.0f; e->vy = 0.0f; e->vx = 0.0f;
                e->y_speed = 0; e->y_force = 0;
                e->hb_flags = 0; e->hb_jump_timer = 0; e->hb_throw_timer = 0; e->hb_jump_len = 0;
                g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
            } else if (e->type == EN_BULLET) {
                /* EnemyStomped -> EnemyStompedPts: both bullet bill identifiers use
                 * StompedEnemyPtsData[0] = 2 (200 points through SetupFloateyNumber, not in
                 * the stomp chain), Sfx_EnemyStomp, SetStun + state $20: Y_Position -= 2,
                 * InitVStf clears Y_Speed / Y_MoveForce / X_Speed, MovingDir restored (kept),
                 * stomp bounce.  The defeated bill falls straight down (state 2 branch,
                 * MoveD_EnemyVertically + MoveEnemyHorizontally) and vanishes at Y_HighPos 2. */
                add_floatey(g, e->x, e->y, 2);
                e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
                e->y_pos = (e->y_pos - 2) & 0xff;
                e->y = (float)((e->y_high - 1) * 256 + e->y_pos);
                e->vy = 0.0f; e->vx = 0.0f;
                g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
            } else if (e->type == EN_LAKITU) {
                /* EnemyStomped -> EnemyStompedPts: Lakitu uses StompedEnemyPtsData[2] = 5
                 * (800 points through SetupFloateyNumber, not in the stomp chain), Sfx_EnemyStomp,
                 * then SetStun + state $20: Y_Position -= 2, InitVStf (Y_Speed/Y_MoveForce = 0),
                 * X_Speed = 0, MovingDir restored (kept), stomp bounce.  The defeated cloud falls
                 * straight down (state 2 branch) and is erased below the screen; the Spiny handler
                 * then counts its reappear ticks. */
                add_floatey(g, e->x, e->y, 5);
                e->state = 2; e->upside = 1; e->stun = 0; e->timer = 0;
                e->y -= 2.0f; e->vy = 0.0f; e->vx = 0.0f; e->fly_xs = 0; e->y_speed = 0;
                g->stat_enemies_killed++; sfx(g, SND_STOMP); stomp_bounce(p);
            }
        } else if (e->state == 3 && e->vx == 0) {
            /* touching an idle shell without the stomp test (pushed from the side or bumped from
             * below): it slides away (HandlePECollisions kick) */
            kick_shell(g, e);
        } else {
            /* sliding shell from the side (or an enemy we cannot stomp) hurts */
            hurt_player(g);
        }
        if (p->dead) return;
    }
    /* player fireballs vs enemies */
    for (int fi = 0; fi < MAX_FIREBALLS; fi++) {
        Fireball *f = &g->fireballs[fi];
        if (!f->active || f->explode > 0) continue;
        for (int i = 0; i < MAX_ENEMIES; i++) {
            Enemy *e = &g->enemies[i];
            if (!e->active || e->state == 2) continue;
            bool hit;
            if (e->type == EN_BOWSER) {
                float rx = bowser_rear_x(e);
                hit = (f->x + 8 > e->x && f->x < e->x + 16.0f && f->y + 8 > e->y + 2.0f && f->y < e->y + 21.0f) ||
                      (f->x + 8 > rx && f->x < rx + 16.0f && f->y + 8 > e->y + 10.0f && f->y < e->y + 29.0f);
            } else if (e->type == EN_BOWSER_FIRE) {
                /* RunBowserFlame computes the enemy box with BoundBoxCtrl $08
                 * (BoundBoxCtrlData+$20: 6, 4, 10, 8): [X+6, X+10] x [Y+4, Y+8] -- the front
                 * (left) edge of the 24x8 flame that the fireball meets. */
                hit = f->x + 8 > e->x + 6.0f && f->x < e->x + 10.0f &&
                      f->y + 8 > e->y + 4.0f && f->y < e->y + 8.0f;
            } else if (e->type == EN_PODOBOO || e->type == EN_BLOOBER || e->type == EN_CHEEP ||
                       e->type == EN_FLY_CHEEP || e->type == EN_SPINY || e->type == EN_BULLET) {
                /* RunNormalEnemies / ProcessCannons compute the Podoboo / Bloober / Cheep Cheep /
                 * Spiny / Bullet Bill box with SmallBBox $09 (BoundBoxCtrlData+$24: 3, $0e, $0d,
                 * $14): [X+3, X+13] x [Y+14, Y+20]. */
                hit = f->x + 8 > e->x + 3.0f && f->x < e->x + 13.0f &&
                      f->y + 8 > e->y + 14.0f && f->y < e->y + 20.0f;
            } else if (e->type == EN_HAMMER) {
                /* RunNormalEnemies computes the Hammer Bro box with BBox $0b
                 * (BoundBoxCtrlData+$16: 4, 4, $0c, $1c): [X+4, X+12] x [Y+4, Y+28]. */
                hit = f->x + 8 > e->x + 4.0f && f->x < e->x + 12.0f &&
                      f->y + 8 > e->y + 4.0f && f->y < e->y + 28.0f;
            } else if (e->type == EN_LAKITU) {
                /* TallBBox $03 (BoundBoxCtrlData+$0c: 2, 9, 14, 21):
                 * [X+2, X+14] x [Y+9, Y+21]. */
                hit = f->x + 8 > e->x + 2.0f && f->x < e->x + 14.0f &&
                      f->y + 8 > e->y + 9.0f && f->y < e->y + 21.0f;
            } else {
                hit = f->x + 8 > e->x && f->x < e->x + e->w && f->y + 8 > e->y && f->y < e->y + e->h;
            }
            if (hit) {
                if (e->type == EN_BOWSER) {
                    /* HurtBowser (11142): five fireballs defeat him.  Worlds 1-7: the fake
                     * Bowser turns into a world-specific enemy (BowserIdentities) and falls;
                     * world 8: the real Bowser dies (stays Bowser, falls, KillAllEnemies). */
                    if (e->state == 0 && e->hit_points > 0) e->hit_points--;
                    if (e->hit_points == 0) bowser_fire_defeat(g, e);
                    explode_fireball(g, f, false);
                } else if (e->type == EN_PIRANHA) {
                    kill_enemy(g, e, true, false); /* plays the smack sound */
                    explode_fireball(g, f, false);
                } else if (e->type == EN_BOWSER_FIRE || e->type == EN_PODOBOO) {
                    /* FireballEnemyCollision (11106-11109) marks the fireball as exploding
                     * (d7 of Fireball_State) *before* HandleEnemyFBallCol runs, and that
                     * routine leaves Podoboo and every identifier >= $15 (BowserFlame $15)
                     * untouched: the flame / Podoboo flies on while the fireball blows up
                     * silently (no smack sound). */
                    explode_fireball(g, f, false);
                } else if (game_is_firebar(e->type)) {
                    /* firebar centre object: fireproof, keep flying (RunFirebarObj never
                     * refreshes a bounding box for the centre, so nothing collides there) */
                } else if (e->fireproof) {
                    /* buzzy beetle: the fireball just fizzles out, no smack sound (HandleEnemyFBallCol) */
                    explode_fireball(g, f, false);
                } else {
                    /* ShellOrBlockDefeat: enemy flips over, Sfx_EnemySmack, fireball explodes */
                    defeat_enemy(g, e, true);
                    explode_fireball(g, f, false);
                    sfx(g, SND_KICK);
                }
                break;
            }
        }
    }
}

/* ProcessWhirlpools (6494) / WhirlpoolActivate (6525).  Runs after the enemies each frame in a
 * water area: Whirlpool_Flag is cleared first; for every whirlpool [left, left+len] containing
 * the player (original Player_X_Position = p.x - 2): on odd FrameCounter frames the player is
 * pulled 1 px towards the whirlpool centre (left when right of the centre; right only when
 * collision bit 0 is set, i.e. the right side is free), then the flag is set and an extra
 * ImposeGravity step with downward force $10 and max vertical speed 1 is applied. */
static void process_whirlpools(Game *g) {
    Player *p = &g->p;
    if (!in_water(g)) return;
    p->whirlpool_flag = 0;
    float px = p->x - 2.0f; /* original Player_X_Position (whole pixels) */
    for (int i = g->nwhirl - 1; i >= 0; i--) {
        float left = g->whirlpools[i].left;
        int len = g->whirlpools[i].len;
        if (px < left || px > left + (float)len) continue;
        /* WhirlpoolActivate */
        float center = left + (float)(len / 2);
        if (g->tick & 1) {
            if (px > center) p->x -= 1.0f;
            else if (p->collision_bits & 1) p->x += 1.0f;
        }
        p->whirlpool_flag = 1;
        water_impose_gravity(g, 0x10, 1);
        p->vy = (float)p->ys_speed;
        break; /* WhirlpoolActivate ends with ImposeGravity: only the first whirlpool acts */
    }
}

/* ProcAirBubbles (6311-6432), water only: three air bubbles ($74, palette 2) spawned from the
 * player's mouth (Player_X_Position + (facing right ? 8 : 0), Player_Y_Position + 8).  Each
 * frame one LFSR bit per bubble decides its speed: bit 0 rises 1 px/frame (dummy -= $ff),
 * bit 1 about 1 px per 3 frames (dummy -= $50); AirBubbleTimer ($0792, frame timer) delays the
 * next spawn ($40 or $20 frames); a bubble reaching Y < $20 becomes inactive (Y = $f8). */
static void update_water_bubbles(Game *g) {
    if (!in_water(g)) return;
    Player *p = &g->p;
    if (g->air_bubble_timer > 0) g->air_bubble_timer--;
    for (int i = 2; i >= 0; i--) {
        unsigned r = (unsigned)rnd(g) & 1u;
        if (!g->bubbles[i].on) {
            if (g->air_bubble_timer != 0) continue;
            int X = (int)floorf(p->x) - 2;
            if (p->facing > 0) X += 8;
            int Y = player_y_pos(g) + 8;
            g->bubbles[i].on = 1;
            g->bubbles[i].x = (float)X;
            g->bubbles[i].y = Y & 0xff;
            g->air_bubble_timer = r ? 0x20 : 0x40; /* BubbleTimerData */
        }
        int mf = r ? 0x50 : 0xff; /* Bubble_MForceData */
        int d = g->bubbles[i].dummy - mf;
        int borrow = (d < 0) ? 1 : 0;
        g->bubbles[i].dummy = d & 0xff;
        int ny = g->bubbles[i].y - borrow;
        if (ny < 0x20) { ny = 0xf8; g->bubbles[i].on = 0; }
        g->bubbles[i].y = ny & 0xff;
    }
}

/* ------------------------------------------------------------------ area palette
 *
 * The original builds the 32-byte NES palette (4 BG + 4 sprite palettes) per area:
 *   1. GetAreaPalette (1411) loads Water / Ground / Underground / CastlePaletteData by AreaType.
 *   2. GetBackgroundColor (1435) + GetPlayerColors (1442): a level's BackgroundColorCtrl
 *      selects a different look ("time of day"):
 *        ctrl 4: only the backdrop changes to $0f (BackgroundColors[4]) — black sky;
 *        ctrl 5: DaySnowPaletteData    writes BG palette 0 = 22,30,00,10 (blue sky, white/grey
 *                background scenery);
 *        ctrl 6: NightSnowPaletteData  writes BG palette 0 = 0f,30,00,10 (black sky, white/grey);
 *        ctrl 7: CastlePaletteData replaces the whole palette (6-3);
 *      the area type otherwise supplies the backdrop (BackgroundColors[0..3] = 22,22,0f,0f).
 *      The level header value is kept in LevelDef.bgctrl, already including the
 *      AlterAreaAttributes object ($6e) that 3-1, 6-1 and 7-1 carry at column 6 (see
 *      tools/gen_assets.py).  4-3's AreaStyle 1 selects MushroomPaletteData: BG palette 0 =
 *      22,27,16,0f.
 *   3. ColorRotation (1958) rewrites BG palette 3 every eighth frame as Palette3Data[AreaType]
 *      with its second colour cycling through ColorRotatePalette (27,27,27,17,07,17): the
 *      shimmering of '?' blocks / coins and the animated lava and water colours.
 */
void game_area_palette(const Game *g, uint8_t pal[32]) {
    int at = g->lvl ? (int)g->lvl->area_type : 1;
    int ctrl = g->lvl ? (int)g->lvl->bgctrl : 0;
    int style = g->lvl ? (int)g->lvl->style : 0;
    const uint8_t *base = PAL_GROUND;
    if (at == 0) base = PAL_WATER;
    else if (at == 2) base = PAL_UNDERGROUND;
    else if (at == 3) base = PAL_CASTLE;
    memcpy(pal, base, 32);
    switch (ctrl) {
    case 4: /* black backdrop only */ pal[0] = 0x0F; break;
    case 5: /* DaySnowPaletteData */ pal[0] = 0x22; pal[1] = 0x30; pal[2] = 0x00; pal[3] = 0x10; break;
    case 6: /* NightSnowPaletteData */ pal[0] = 0x0F; pal[1] = 0x30; pal[2] = 0x00; pal[3] = 0x10; break;
    case 7: /* CastlePaletteData */ memcpy(pal, PAL_CASTLE, 32); break;
    default: break;
    }
    if (style == 1) { /* MushroomPaletteData (4-3) */
        pal[0] = 0x22; pal[1] = 0x27; pal[2] = 0x16; pal[3] = 0x0F;
    }
    /* ColorRotation (1958): Palette3Data[AreaType] with the cycling second colour */
    static const uint8_t P3[4][4] = {
        { 0x0F, 0x07, 0x12, 0x0F }, /* water */
        { 0x0F, 0x07, 0x17, 0x0F }, /* ground */
        { 0x0F, 0x07, 0x17, 0x1C }, /* underground */
        { 0x0F, 0x07, 0x17, 0x00 }, /* castle */
    };
    static const uint8_t ROT[6] = { 0x27, 0x27, 0x27, 0x17, 0x07, 0x17 };
    memcpy(pal + 12, P3[at & 3], 4);
    pal[13] = ROT[(g->tick / 8) % 6];
}

/* ------------------------------------------------------------------ music selection */

/* The original queues area music in AreaMusicQueue ($fb) and event music in EventMusicQueue
 * ($fc); MusicHandler -> LoadAreaMusic / LoadEventMusic pick the header (HandleAreaMusicLoopB
 * for area music, FindEventMusicHeader for event music):
 *   - pipe-intro scene before 1-2 (pipe_scene 1..3): PipeIntroMusic ($20); the bonus room pipe
 *     transitions (scenes 4..8) keep the area music of the area being entered/left;
 *   - star power: StarPowerMusic ($40) while the star lasts; when it ends the area theme
 *     restarts from its top (GetAreaMusic -> LoadAreaMusic);
 *   - TimeRunningOutMusic ($40 event): the jingle plays once; once hurry_timer reaches 0 the
 *     area music resumes through MusicLoopBack with NoteLengthTblAdder = 8 still set, i.e. the
 *     fast variant of the area theme for the rest of the level. */
int game_music_track(const Game *g) {
    if (g->mode != GM_PLAY) return MUSIC_NONE;
    if (g->victory_phase > 0) return MUSIC_NONE; /* VictoryMode: area music stops at the axe */
    bool hurry = g->hurry_up;
    if (g->pipe_scene >= 1 && g->pipe_scene <= 3) return MUSIC_PIPE_INTRO;
    if (g->p.star_timer > 0) return hurry ? MUSIC_STAR_FAST : MUSIC_STAR;
    if (g->hurry_timer > 0) return MUSIC_TIME_RUNNING_OUT;
    /* cloud bonus areas: GetAreaMusic -> CloudMusic ($10) picks MusicSelectData[4] ->
     * Star_CloudHdr, the very same header and data as StarPowerMusic: the port's MUSIC_STAR
     * (and its fast-tempo variant after the time-up jingle). */
    if (g->cloud_override) return hurry ? MUSIC_STAR_FAST : MUSIC_STAR;
    int area = g->lvl ? (int)g->lvl->area_type : 1; /* 0 = water, 2 = underground, 3 = castle, else ground */
    if (area == 0) return hurry ? MUSIC_WATER_FAST : MUSIC_WATER;
    if (area == 2) return hurry ? MUSIC_UNDERGROUND_FAST : MUSIC_UNDERGROUND;
    if (area == 3) return hurry ? MUSIC_CASTLE_FAST : MUSIC_CASTLE;
    return hurry ? MUSIC_GROUND_FAST : MUSIC_GROUND;
}

/* ------------------------------------------------------------------ title / modes */

#if ENABLE_DEV_MENU
void game_dev_warp(Game *g, int target_kind, int world, int level) {
    if (!g) return;
    if (g->num_players < 1) g->num_players = 1;
    int pl = g->cur_player & 1;
    if (g->lives[pl] <= 0) g->lives[pl] = 3;
    if (g->time_left <= 0) { g->time_left = 400; g->timer_ticks = 0; }
    g->paused = 0; g->pause_timer = 0; g->pause_snd = 0;
    g->hurry_up = false; g->hurry_timer = 0;
    g->pipe_scene = 0; g->pipe_timer = 0;
    g->mode = GM_PLAY; g->mode_timer = 0;

    switch (target_kind) {
    case DEV_WARP_MAIN:
        game_begin_level(g, world, level);
        break;
    case DEV_WARP_BONUS:
        g->world = 1; g->level = 1; g->level_index = 0;
        g->bonus_room = 0;
        game_enter_bonus(g);
        break;
    case DEV_WARP_PIPE_INTRO:
        game_start_pipe_intro(g, world);
        break;
    case DEV_WARP_CLOUD_DAY:
        g->world = world; g->level = level;
        g->level_index = (world - 1) * 4 + (level - 1);
        g->vine_dest_area = 43;
        game_enter_cloud(g);
        break;
    case DEV_WARP_CLOUD_NIGHT:
        g->world = world; g->level = level;
        g->level_index = (world - 1) * 4 + (level - 1);
        g->vine_dest_area = 52;
        game_enter_cloud(g);
        break;
    case DEV_WARP_EXIT_AREA:
        g->world = 1; g->level = 2; g->level_index = 1;
        g->exit_pipe_page = 11;
        enter_ending_area(g);
        break;
    default:
        break;
    }

    g->mode = GM_PLAY; g->mode_timer = 0;
    g->p.prev_a = 0; g->p.prev_b = 0;
    g->pad_prev_a = false; g->pad_prev_b = false;
    g->pad_prev_start = false; g->pad_prev_select = false;
}
#endif

static void update_title(Game *g, GameInput in, bool start_pressed, bool select_pressed) {
    (void)in;
    if (select_pressed) {
        g->title_sel ^= 1;
        sfx(g, SND_COIN);
    }
    if (start_pressed) {
        g->num_players = g->title_sel ? 2 : 1;
        game_start(g, g->title_sel, 1, 1);
    }
}

/* KillAllEnemies (10142): erase all enemy slots and clear EnemyFrenzyBuffer.  Enemy stream
 * objects (including the drop platforms of 7-4) are parsed again from the rewound page by
 * loop_tape_rewind below, which rebuilds the spawn list for the new tail. */
static void loop44_kill_all(Game *g) {
    for (int i = 0; i < MAX_ENEMIES; i++) g->enemies[i].active = false;
    for (int i = 0; i < 9; i++) g->hammers[i].active = false;
    for (int i = 0; i < MAX_FIREBALLS; i++) g->fireballs[i].active = false;
    for (int i = 0; i < MAX_ITEMS; i++) g->items[i].active = false;
    for (int i = 0; i < 8; i++) {
        if (g->platforms[i].active && g->p.ride == i + 1) {
            g->p.ride = 0;
            g->p.on_ground = 0; /* the platform under the player is erased by KillAllEnemies */
        }
        g->platforms[i].active = false;
    }
    g->bal_align = -1;
    for (int i = 0; i < g->nfrenzy; i++) g->frenzy_trig[i].done = 0;
    g->frenzy_buf = 0;
}

/* Physical column at the original area-parser front (CurrentPageLoc * 16 + CurrentColumnPos):
 * the parser reaches page P column 0 (front column 16*P) when the camera has scrolled to
 * page*256 - 366 px; the original ProcLoopCommand runs at exactly that point. */
static int loop_front_col(const Game *g) {
    int fc = (int)floorf((g->cam_x + 366.0f) / (float)TS);
    return fc < 0 ? 0 : fc;
}

/* Rebuild the enemy stream for a tail starting at logical column r_col re-rendered with the
 * given column shift.  ExecGameLoopback resets EnemyDataOffset/EnemyObjectPageLoc so
 * ProcessEnemyData scans the stream from the beginning against the rewound screen (the
 * ScreenRight_PageLoc was reduced by four too); records before r_col are behind that screen
 * and skipped, records from r_col on are shifted along with the re-rendered columns.  Piranha
 * plants come from the pipe area objects and follow the same rule. */
static void loop_tape_spawns(Game *g, int r_col, int shift) {
    g->nspawns = 0;
    g->spawn_next = 0;
    memset(g->spawn_done, 0, sizeof(g->spawn_done));
    int r_x = r_col * TS;
    int dx = shift * TS;
    int piranha_count = 0;
    for (int k = 0; k < g->lvl->ent_count; k++) {
        const EntDef *e = &LEVEL_ENTS[g->lvl->ent_start + k];
        if (e->type != ENT_PIRANHA) continue;
        int px = (int)e->height | ((int)e->enterable << 8);
        int py = (int)e->dest_area;
        if (px < r_x || py <= 0) continue;
        if (piranha_count < 8 && add_spawn(g, px + dx, py, EN_PIRANHA)) piranha_count++;
    }
    bool secondary_hard = secondary_hard_mode(g);
    for (int k = 0; k < g->lvl->en_count; k++) {
        const EnemyDef *e = &LEVEL_ENEMIES[g->lvl->en_start + k];
        if (e->hard && !secondary_hard) continue;
        int x = (int)e->xlo | ((int)e->xhi << 8);
        if (x < r_x || e->type == EN_TOAD) continue;
        add_spawn(g, x + dx, e->y, e->type);
    }
}

/* Rebase the whole world drop_cols columns (4 pages = 64 columns) to the left.  Called by
 * loop_tape_rewind before a second and every later loopback: the physical tape would
 * otherwise grow forever (the camera only moves right), so the already rendered world,
 * the camera, the player and every world-anchored object are shifted together by the same
 * amount.  Nothing visibly moves: a point at (x - D) is rendered relative to (cam - D) at
 * the same screen position, and the block columns keep their pixel alignment.  Every live
 * enemy / item / platform was just erased by KillAllEnemies (loop44_kill_all), so only
 * passive world anchors and short-lived effects (score popups, bumps, brick chunks) remain
 * to shift.  The pristine loop_base_* arrays are logical data and stay untouched. */
static void loop_tape_rebase(Game *g, int drop_cols) {
    if (drop_cols <= 0 || g->width <= drop_cols) return;
    int keep = g->width - drop_cols;
    size_t keep_n = (size_t)keep * MAX_ROWS;
    size_t drop_n = (size_t)drop_cols * MAX_ROWS;
    memmove(g->grid, g->grid + drop_n, keep_n);
    memmove(g->cell, g->cell + drop_n, keep_n);
    memmove(g->content, g->content + drop_n, keep_n);
    memmove(g->bump, g->bump + drop_n, keep_n);
    memset(g->grid + keep_n, 0, drop_n);
    memset(g->cell + keep_n, 0, drop_n);
    memset(g->content + keep_n, 0, drop_n);
    memset(g->bump + keep_n, 0, drop_n);
    g->width = keep;
    g->level_w = (float)(keep * TS);
    float px = (float)(drop_cols * TS);
    g->cam_x -= px;
    g->p.x -= px;
    g->end_col -= drop_cols;
    g->loop_shift -= drop_cols;
    if (g->bridge_col >= drop_cols) g->bridge_col -= drop_cols;
    if (g->axe_col >= drop_cols) g->axe_col -= drop_cols;
    if (g->castle_col >= drop_cols) g->castle_col -= drop_cols;
    if (g->flag_col >= drop_cols) g->flag_col -= drop_cols;
    g->flag_x -= px;
    if (g->exit_pipe_col >= drop_cols) g->exit_pipe_col -= drop_cols;
    g->star_flag_x -= px;
    g->toad_x -= px;
    if (g->victory_dest_x > 0.0f) g->victory_dest_x -= px;
    g->water_pipe_stop_x -= px;
    for (int i = 0; i < g->nsprings && i < MAX_SPRINGS; i++) {
        if (g->springs[i].col >= drop_cols) g->springs[i].col -= drop_cols;
        g->springs[i].x -= px;
    }
    for (int i = 0; i < g->nropes && i < 8; i++)
        if (g->ropes[i].col >= drop_cols) g->ropes[i].col -= drop_cols;
    for (int i = 0; i < g->nwhirl && i < 5; i++) g->whirlpools[i].left -= px;
    for (int i = 0; i < g->nfrenzy && i < 8; i++)
        if (g->frenzy_trig[i].trigger_x > 0.0f) g->frenzy_trig[i].trigger_x -= px;
    for (int i = 0; i < MAX_CANNONS && i < g->ncannons; i++) {
        if (g->cannon_defs[i].col >= drop_cols) g->cannon_defs[i].col -= (uint8_t)drop_cols;
        g->cannon_defs[i].x -= (int)px;
    }
    for (int i = 0; i < 6; i++) {
        if (!g->cannons[i].active && g->cannons[i].x <= 0) continue;
        g->cannons[i].x -= (int)px;
        if (g->cannons[i].x < 0) g->cannons[i].x = 0;
        g->cannons[i].page = g->cannons[i].x >> 8;
    }
    for (int i = 0; i < g->n_enter_pipes && i < 8; i++)
        if (g->enter_pipes[i].col >= drop_cols) g->enter_pipes[i].col -= (uint16_t)drop_cols;
    for (int i = 0; i < MAX_POPUPS; i++)
        if (g->popups[i].active) g->popups[i].x -= px;
    if (g->brick_chunks.active) {
        g->brick_chunks.orig_x -= (int)px;
        g->brick_chunks.x -= (int)px;
    }
    for (int i = 0; i < MAX_BUMPS; i++) {
        if (g->bumps[i].timer <= 0) continue;
        if (g->bumps[i].col >= drop_cols) g->bumps[i].col = (uint8_t)(g->bumps[i].col - drop_cols);
        else g->bumps[i].timer = 0;
    }
    g->coin_brick_pages >>= 4;
    if (g->coin_brick_page_cur >= 4) g->coin_brick_page_cur -= 4;
    else g->coin_brick_page_cur = -1;
    if (g->stat_max_x >= (int)px) g->stat_max_x -= (int)px;
}

/* ExecGameLoopback (7796): the original subtracts four pages from Player_PageLoc,
 * CurrentPageLoc, ScreenLeft/Right_PageLoc and AreaObjectPageLoc, resets the enemy stream and
 * points AreaDataOffset at the rewound data page.  The pixel coordinates (camera, player X/Y)
 * and the already rendered nametables are NOT moved: the screen keeps scrolling right without
 * any jump while the parser renders the rewound pages at its front.  The port mirrors this by
 * leaving cam_x / p.x untouched, preserving every column before the front and copying the
 * pristine logical columns from target page r_page to the physical columns starting at
 * front_col.  The new tail has physical column = logical column + shift (shift = front_col -
 * r_page*16 = 64 columns), so all end objects and the enemy stream move forward by the same
 * shift and cam_max_x follows the shifted scroll lock; later loopbacks rebase the world four
 * pages left (loop_tape_rebase) so the physical tape stays bounded. */
static void loop_tape_rewind(Game *g, int front_col, int r_page) {
    if (!g->loop_ready || !g->lvl) return;
    int r_col = r_page * 16;
    int shift = front_col - r_col;
    int base_w = (int)g->lvl->width;
    if (shift < 0 || base_w > LOOP_BASE_W) return;
    /* The first loopback puts the tail 64 columns (4 pages) ahead of its logical data.
     * A later loopback would move it to +128 columns; rebase the whole world by 4 pages
     * first, so the tape always stays at +64 columns (width <= LOOP_BASE_W + 64 <= 320). */
    if (shift >= 128) {
        loop_tape_rebase(g, 64);
        front_col -= 64;
        shift -= 64;
        if (shift < 0) return;
    }
    int new_width = base_w + shift;
    if (new_width > MAX_W) new_width = MAX_W;
    int max_copy = new_width - front_col;
    int avail_src = base_w - r_col;
    if (max_copy > avail_src) max_copy = avail_src;
    if (max_copy > 0) {
        size_t n = (size_t)max_copy * MAX_ROWS;
        size_t src = (size_t)r_col * MAX_ROWS;
        size_t dst = (size_t)front_col * MAX_ROWS;
        memcpy(&g->grid[dst], &g->loop_base_grid[src], n);
        memcpy(&g->cell[dst], &g->loop_base_cell[src], n);
        memcpy(&g->content[dst], &g->loop_base_content[src], n);
        memset(&g->bump[dst], 0, n);
    }
    g->loop_shift = shift;
    g->loop_r_col = r_col;
    g->width = new_width;
    g->level_w = (float)(new_width * TS);
    int end_col = (int)g->lvl->end_col + shift;
    if (end_col >= new_width) end_col = new_width - 1;
    g->end_col = end_col;
    /* cam_max_x: the shifted scroll lock object holds the camera 22 columns before its
     * physical column (otherwise the shifted level tail ends at width*16 - 256). */
    float cam_max = g->level_w - (float)SCREEN_W;
    if (cam_max < 0.0f) cam_max = 0.0f;
    for (int k = 0; k < g->lvl->ent_count; k++) {
        const EntDef *e = &LEVEL_ENTS[g->lvl->ent_start + k];
        if (e->type == ENT_SCROLL_LOCK && g->lvl != &LEVELS[1] && e->col > 22) {
            float m = (float)((int)e->col + shift - 22) * (float)TS;
            if (m < cam_max) cam_max = m;
        }
    }
    g->cam_max_x = cam_max;
    /* Relocate the area objects of the tail.  Their tile copies are already in the baseline
     * columns that were just materialised; the axe/bridge/scroll-lock/retainer coordinates are
     * the ones the game logic and renderer use in world space. */
    for (int k = 0; k < g->lvl->ent_count; k++) {
        const EntDef *e = &LEVEL_ENTS[g->lvl->ent_start + k];
        switch (e->type) {
        case ENT_BRIDGE:
            g->has_bridge = true;
            g->bridge_col = (int)e->col + shift;
            g->bridge_row = (int)e->row;
            g->bridge_len = (int)e->height;
            break;
        case ENT_AXE:
            g->has_axe = true;
            g->axe_col = (int)e->col + shift;
            g->axe_row = (int)e->row;
            break;
        case ENT_CASTLE:
            g->has_castle = true;
            g->castle_col = (int)e->col + shift;
            g->castle_row = (int)e->row;
            break;
        case ENT_FLAGPOLE:
            g->has_flag = true;
            g->flag_col = (int)e->col + shift;
            g->flag_x = (float)(g->flag_col * TS);
            g->flag_y = (float)(e->dest_area ? e->dest_area : 48);
            g->flag_base_row = 10;
            break;
        default:
            break;
        }
    }
    /* Retainer object $35 (Toad in worlds 1-7) sits at the shifted end of the tail. */
    g->has_toad = false;
    for (int k = 0; k < g->lvl->en_count; k++) {
        const EnemyDef *e = &LEVEL_ENEMIES[g->lvl->en_start + k];
        if (e->type != EN_TOAD) continue;
        int x = (int)e->xlo | ((int)e->xhi << 8);
        if (x < r_col * TS) continue;
        g->has_toad = true;
        g->toad_x = (float)(x + shift * TS);
        g->toad_y = 184.0f;
        break;
    }
    loop_tape_spawns(g, r_col, shift);
}

/* World 4-4 maze loops (ProcLoopCommand 7826-7867 / ExecGameLoopback 7796-7824):
 *  - page 5 check (Y position $40 = 64 -> upper level, the row-4 platform top): when the
 *    renderer reaches page 5 column 0, the player must be standing on the upper path;
 *    otherwise KillAllEnemies and rewind 4 pages, restarting the area data at page 1
 *    (AreaDataOfsLoopback[0] = $12).
 *  - page 9 check (Y $b0 = 176 -> the row-11 floor, lowest path): reached while on the
 *    top/middle route, it rewinds 4 pages to page 5 (AreaDataOfsLoopback[1] = $36) and
 *    keeps the player on the same route for another try; on the bottom floor it passes
 *    and the bridge follows.
 * The original fires the check from the scrolling renderer when CurrentPageLoc reaches the
 * check page with CurrentColumnPos == 0 (the parser front is 366 px ahead of the camera left
 * edge; see loop_front_col).  A failed check never moves the camera, the player or the
 * already displayed columns: only the columns from the parser front onward are re-rendered
 * from the rewound page via loop_tape_rewind. */
static void check_world44_loops(Game *g) {
    if (g->world != 4 || g->level != 4 || !g->lvl || g->lvl->area_type != 3) return;
    if (g->victory_phase != 0 || g->mode != GM_PLAY) return;
    Player *p = &g->p;
    int front = loop_front_col(g);
    /* The check fires when the parser front column first reaches logical page 5/9 column 0
     * in the current tail (physical column = page*16 + loop_shift).  The front advances by
     * less than one column per frame, so equality identifies the frame the page is entered;
     * a debug/teleport jump far beyond it does not fire. */
    if (g->loop44 == 0 && front == 5 * 16 + g->loop_shift) {
        bool on_shape = (p->state == 0 && p->on_ground && player_y_pos(g) == 0x40);
        if (on_shape) {
            g->loop44 = 1;
        } else {
            loop44_kill_all(g);
            loop_tape_rewind(g, front, 1);
            g->loop44 = 0;
        }
        return;
    }
    if (g->loop44 == 1 && front == 9 * 16 + g->loop_shift) {
        int y = player_y_pos(g);
        bool on_shape = (p->state == 0 && p->on_ground && y == 0xb0);
        if (on_shape) {
            g->loop44 = 2;
        } else {
            loop44_kill_all(g);
            loop_tape_rewind(g, front, 5);
            g->loop44 = 1;
        }
    }
}

/* World 7-4 loop commands (ProcLoopCommand 7826; LoopCmd entries world 7: pages 4/5/6 with
 * Y $b0/$80/$40 and pages 8/9/10 with Y $40/$80/$40, in two groups of three).  Every check
 * must pass on solid ground (Y matching row 11 floor / row 8 platform / row 4 platform); a
 * failed group after its third check runs ExecGameLoopback (four pages back: to page 2 after
 * group 0, to page 6 after group 1; KillAllEnemies) and clears MultiLoopPassCntr /
 * MultiLoopCorrectCntr so the group can be retried.  The checks follow the renderer front
 * through the logical pages with the current tape shift, and a failed group re-renders the
 * columns ahead from the rewound page without moving the screen or the player. */
static void check_world74_loops(Game *g) {
    if (g->world != 7 || g->level != 4 || !g->lvl || g->lvl->area_type != 3) return;
    if (g->victory_phase != 0 || g->mode != GM_PLAY) return;
    if (g->loop74_stage >= 2) return;
    static const int P[6] = { 4, 5, 6, 8, 9, 10 };
    static const int RY[6] = { 0xb0, 0x80, 0x40, 0x40, 0x80, 0x40 };
    static const int R_PAGE[2] = { 2, 6 };
    Player *p = &g->p;
    int idx = g->loop74_stage * 3 + g->loop74_tries;
    if (idx < 0 || idx > 5) return;
    int front = loop_front_col(g);
    if (front != P[idx] * 16 + g->loop_shift) return;
    bool pass = (p->state == 0 && p->on_ground && player_y_pos(g) == RY[idx]);
    g->loop74_tries++;
    if (pass) g->loop74_ok++;
    if (g->loop74_tries >= 3) {
        if (g->loop74_ok == 3) {
            g->loop74_stage++;
            g->loop74_tries = 0; g->loop74_ok = 0;
        } else {
            loop44_kill_all(g);
            loop_tape_rewind(g, front, R_PAGE[g->loop74_stage]);
            g->loop74_tries = 0; g->loop74_ok = 0;
        }
    }
}

static void update_intro(Game *g) {
    if (g->mode_timer > 0) g->mode_timer--;
    if (g->mode_timer <= 0) g->mode = GM_PLAY;
}

static void update_dead(Game *g) {
    Player *p = &g->p;
    p->state_timer++;
    if (p->state_timer > 20) {
        p->vy += 0.32f; p->y += p->vy;
    }
    if (g->mode_timer > 0) g->mode_timer--;
    if (g->mode_timer <= 0) {
        int pl = g->cur_player & 1;
#if ENABLE_DEV_MENU
        if (!devmenu_inf_lives() && g->lives[pl] > 0) g->lives[pl]--;
        if (devmenu_inf_lives() && g->lives[pl] < 1) g->lives[pl] = 3;
#else
        if (g->lives[pl] > 0) g->lives[pl]--;
#endif
        /* Like TransposePlayers in the original: after every lost life in a 2-player
         * game the turn passes to the other player, as long as he still has lives. */
        if (g->num_players == 2 && g->lives[pl ^ 1] > 0) g->cur_player ^= 1;
        int cur = g->cur_player & 1;
        if (g->lives[cur] > 0) {
            game_begin_level(g, g->world, g->level);
            g->mode = GM_INTRO; g->mode_timer = 90;
            sounds_play(SND_INTRO);
        } else {
            g->mode = GM_GAMEOVER; g->mode_timer = 0;
            sfxp(g, SND_GAME_OVER);
        }
    }
}

void game_tick(Game *g, GameInput in) {
    bool start_pressed = in.start && !g->pad_prev_start;
    bool select_pressed = in.select && !g->pad_prev_select;
    bool a_pressed = in.a && !g->pad_prev_a;
    g->pad_prev_start = in.start; g->pad_prev_select = in.select; g->pad_prev_a = in.a;

    /* PauseRoutine (851): in game play (and during the death animation, which is still the
     * game engine task 3 in the original) a fresh Start press toggles GamePauseStatus d0.
     * GamePauseTimer is reloaded with $2b = 43 and counts down every frame; Start presses while
     * it runs are ignored (in the original the start/select bits of SavedJoypad1Bits are
     * one-shot, so a held button counts once and a press during the timer is lost).  Each
     * toggle queues the pause/resume blip (PauseSoundQueue = status + 1): the SFX voices are
     * cleared and SND_PAUSE plays for PAUSE_BLIP_TICKS frames. */
    if (g->pause_snd > 0) g->pause_snd--; /* SoundEngine runs every frame, even while paused */
    if (g->mode == GM_PLAY || g->mode == GM_DEAD) {
        if (g->pause_timer > 0) {
            g->pause_timer--;
        } else if (start_pressed) {
            g->pause_timer = PAUSE_TIMER_TICKS;
            g->paused = !g->paused;
            g->pause_snd = PAUSE_BLIP_TICKS;
            sounds_pause_begin();
        }
    } else if (g->paused) {
        g->paused = 0; /* the pause is only toggled inside the game play modes */
    }
    /* GamePauseStatus d0: the NMI handler skips DecTimers, FrameCounter and the whole
     * OperModeExecutionTree, so the game simply stops until Start is pressed again. */
    if (g->paused) return;

    g->tick++;
    /* Area data objects are decoded page by page as the area parser reaches their page
     * (ProcessAreaData -> DecodeAreaData -> BrickWithCoins), and every decoded BrickWithCoins
     * object writes 0 to BrickCoinTimerFlag ($06bc).  The port builds the whole grid up front
     * (see begin_play_area), so the flag is re-armed here when the renderer's right edge
     * scrolls onto the page (16 columns) of a coin brick.  CurrentPageLoc is the page being
     * rendered at the right edge of the screen, so the page index advances exactly when the
     * right edge passes a 256-px page boundary.  Without this, using the first coin brick in
     * 1-2 (col 29, page 1) left the flag set for good and the second brick (col 73, page 4)
     * gave only its final coin on the first bump. */
    {
        int right_col = ((int)g->cam_x + SCREEN_W - 1) / TS;
        if (right_col < 0) right_col = 0;
        int cur_page = right_col / 16;
        if (g->coin_brick_page_cur < 0) {
            g->coin_brick_page_cur = cur_page; /* objects up to the entry page are already decoded */
        } else if (cur_page > g->coin_brick_page_cur) {
            uint32_t crossed = 0;
            int hi = cur_page < 31 ? cur_page : 31;
            for (int p = g->coin_brick_page_cur + 1; p <= hi; p++) crossed |= 1u << p;
            if (crossed & g->coin_brick_pages) g->brick_coin_flag = 0;
            g->coin_brick_page_cur = cur_page;
        }
    }
    /* DecTimers (runs every frame in the NMI handler, before the game logic):
     * IntervalTimerControl ($077f) counts down from $14 (20) to -1; when it expires it is
     * reloaded with $14 and the interval timers ($0780..$07a3) are decremented, i.e. once
     * every 21 frames.  BrickCoinTimer ($079d) is an interval timer, so the multi-coin
     * brick window of $0b ticks lasts 211..231 frames (3.5-3.9 s depending on phase). */
    if (--g->interval_ctrl < 0) {
        g->interval_ctrl = 20;
        if (g->brick_coin_timer > 0) g->brick_coin_timer--;
        /* WorldEndTimer ($07a1): interval timer of the World 8 ending (PlayerEndWorld). */
        if (g->victory_end_timer > 0) g->victory_end_timer--;
        /* EnemyIntervalTimer ($0796) is one of the interval timers: Podoboos count in units of
         * 21 frames (InitPodoboo timer 1; MovePodoboo reloads (LFSR & $0f) | 6) and Bloobers use
         * it for the deflated float-down rest (SlowSwim sets 2 units = 42 frames).  A Hammer
         * Bro's EnemyIntervalTimer is its walking delay (HBroWalkingTimerData $80 / $50): while
         * it runs the Hammer Bro shimmies in place and only turns, at 0 it walks left. */
        for (int ei = 0; ei < MAX_ENEMIES; ei++) {
            Enemy *pe = &g->enemies[ei];
            if (pe->active && (pe->type == EN_PODOBOO || pe->type == EN_BLOOBER || pe->type == EN_HAMMER) && pe->timer > 0) pe->timer--;
        }
    }

    switch (g->mode) {
    case GM_TITLE:
        update_title(g, in, start_pressed, select_pressed);
        break;
    case GM_INTRO:
        update_intro(g);
        break;
    case GM_PLAY:
        g->stat_frames++;
        /* DecTimers: StompTimer ($0791) counts down by one every frame like the other frame
         * timers (set to 1 by a stomp, so it is normally gone before the next frame's
         * collisions; the original also checks it for same-frame side contacts, ChkETmrs). */
        if (g->stomp_timer > 0) g->stomp_timer--;
        /* DecTimers: EnemyFrameTimer ($078a) counts down every frame: the Hammer Bro's jump
         * length timer (HammerBroJumpLData $20 normal / $37 hard); a Hammer Bro on the ground
         * keeps state d0 (jumping) until this reaches 0 (see hammer_bro_bgcoll). */
        for (int ei = 0; ei < MAX_ENEMIES; ei++) {
            Enemy *pe = &g->enemies[ei];
            if (!pe->active) continue;
            if (pe->type == EN_HAMMER && pe->hb_jump_len > 0) pe->hb_jump_len--;
            /* Bullet Bill EnemyFrameTimer: 10 frames drawn behind the background after firing */
            if (pe->type == EN_BULLET && pe->timer > 0) pe->timer--;
        }
        if (g->frenzy_timer > 0) g->frenzy_timer--; /* DecTimers: FrenzyEnemyTimer ($078f) */
        if (g->hurry_timer > 0) g->hurry_timer--;
        if (g->js_timer > 0) g->js_timer--; /* DecTimers: JumpspringTimer ($0786) */
        update_vines(g); /* VineObjectHandler: vine growth + $26 climb cells */
        if (g->victory_phase > 0) {
            /* Castle ending (VictoryMode): bridge collapse, page scroll, retainer/princess
             * message scene and (world 8) the B-button wait.  Normal player input, timers,
             * enemies and items are suspended. */
            update_victory(g, in);
            break;
        }
        if (g->pipe_scene > 0) {
            /* Scripted pipe transitions: the player is moved automatically (no controller
             * input), enemies keep moving but cannot collide with him (PlayerEnemyCollision
             * is skipped outside subroutine 8 in the original). */
            Player *pp = &g->p;
            if (g->pipe_scene == 4) {
                /* VerticalPipeEntry: sink 1 px/frame into the pipe; ChangeAreaTimer ($30 = 48)
                 * runs out -> underground bonus coin room (1-1's room or 1-2's room, see
                 * g->bonus_room) or the warp zone world */
                pp->y += 1.0f;
                if (--g->pipe_timer <= 0) {
                    g->pipe_scene = 0;
                    if (g->warp_zone) warp_to_world(g, g->warp_pipe_idx);
                    else if (g->pipe_area == 2) game_enter_84_water(g);
                    else if (g->pipe_area == 101) game_enter_84(g, g->pipe_page);
                    else if (g->bonus_water) game_enter_water_bonus(g);
                    else game_enter_bonus(g);
                }
            } else if (g->pipe_scene == 6 || g->pipe_scene == 9) {
                /* standing inside the sideways exit pipe until the area-change timer runs out */
                update_pipe_scene(g);
            } else if (g->pipe_scene == 8) {
                /* EntrMode2: rise 1 px/frame out of the pipe (bonus room returns: column 163 of
                 * 1-1 and column 115 of 1-2; 1-2 exit pipe: column 179 of the flagpole ending
                 * area) until Player_Y_Position reaches $90 (port box bottom = emerge_stop_y) */
                int h = player_h(g);
                pp->y -= 1.0f;
                if (pp->y + (float)h <= g->emerge_stop_y) {
                    pp->y = g->emerge_stop_y - (float)h;
                    pp->vy = 0.0f; pp->on_ground = 1;
                    pp->behind_bg = 0; /* normal gameplay clears the $20 priority bit */
                    g->pipe_scene = 0; /* PlayerRdy: normal play resumes, no second WORLD card */
                }
            } else if (g->pipe_scene == 10) {
                /* cloud bonus entrance (PlayerEntrance -> EntrMode2 -> VineEntr -> PlayerRdy):
                 * wait for the cloud vine, climb it, shimmy off it to the right, then hand the
                 * control back (pipe_scene 0).  The cloud platform is processed meanwhile. */
                update_cloud_entrance(g);
            } else {
                GameInput auto_in;
                memset(&auto_in, 0, sizeof(auto_in));
                if (g->pipe_scene == 1 || g->pipe_scene == 2 || g->pipe_scene == 5 || g->pipe_scene == 7)
                    auto_in.right = true;
                /* EnterSidePipe: Player_X_Speed = $08 (0.5 px/frame) outright every frame,
                 * unlike the normal walk that builds speed up through acceleration. */
                if (g->pipe_scene == 2 || g->pipe_scene == 5 || g->pipe_scene == 7) pp->vx = 0.5f;
                if (g->pipe_scene == 11) {
                    /* Water pipe (2-2/7-2): EnterSidePipe forces Right and X_Speed = $08 until
                     * Player_X_Position & $0f == 0, where it sets X_Speed = 0 and releases Right. */
                    int ox = (int)floorf(pp->x) - 2;
                    if ((ox & 0x0f) == 0) { pp->xs_speed = 0; pp->xs_force = 0; auto_in.right = false; }
                    else { pp->xs_speed = 8; auto_in.right = true; }
                }
                update_player_play(g, auto_in);
                update_springs(g, false);
                if (g->mode == GM_PLAY) update_pipe_scene(g);
            }
            if (g->mode == GM_PLAY && g->pipe_scene != 0) {
                update_items(g);
                update_fireballs(g);
                update_enemies(g);
                update_hammers(g); /* MiscObjectsCore */
                update_cannons(g); /* ProcessCannons */
            }
            break;
        }
        update_platforms(g);
        /* SaveAB: the jumpspring A-press check uses the previous frame's button state */
        bool spring_a_edge = in.a && !g->p.prev_a;
        update_player_play(g, in);
        update_springs(g, spring_a_edge); /* ProcELoop -> JumpspringHandler, before drawing */
        if (g->mode == GM_PLAY && g->victory_phase == 0) {
            if (g->world == 4 && g->level == 4) check_world44_loops(g);
            else if (g->world == 7 && g->level == 4) check_world74_loops(g);
            update_water_bubbles(g); /* ProcAirBubbles (water areas only) */
            update_items(g);
            update_fireballs(g);
            update_enemies(g);
            update_hammers(g); /* GameEngine: MiscObjectsCore runs after the enemy loop */
            update_cannons(g); /* GameEngine: ProcessCannons (then whirlpools / flagpole) */
            player_enemy_collisions(g);
            process_whirlpools(g); /* ProcessWhirlpools runs after the enemy loop (GameEngine) */
            if (g->p.x > (float)g->stat_max_x) g->stat_max_x = (int)g->p.x;
        }
        /* bumps/popups update */
        update_brick_chunks(g); /* BlockObjectsCore: brick shatter chunks */
        for (int i = 0; i < MAX_BUMPS; i++) if (g->bumps[i].timer > 0) g->bumps[i].timer--;
        for (int i = 0; i < MAX_POPUPS; i++) if (g->popups[i].active) {
            Popup *q = &g->popups[i];
            if (q->kind == 4) {
                /* jumping coin (ProcJumpCoin): shot up from the block top at 5 px/frame,
                 * gravity force $50/256 = 0.3125, max fall 6; once it falls at 5 px/frame it
                 * turns into the floatey "200" score text (Misc_State 2). */
                q->vy += 0.3125f; if (q->vy > 6.0f) q->vy = 6.0f;
                q->y += q->vy;
                if (q->vy >= 5.0f) { q->kind = 0; q->value = 200; q->vx = 0.0f; q->vy = -0.7f; q->timer = 30; }
                if (q->timer <= 0) q->active = false;
                continue;
            }
            /* FloateyNumbersRoutine (1283-1312): dec FloateyNum_Timer; the award check uses
             * the timer value from before the decrement, so it pays out when the old value is
             * $2b (43 -> 42, the fifth frame after SetupFloateyNumber). */
            int old_timer = q->timer;
            q->timer--;
            if (q->kind == 5 && old_timer == 0x2b) award_floatey(g, q->value);
            q->x += q->vx; q->y += q->vy;
            if (q->kind == 1) q->vy += 0.22f;
            if (q->timer <= 0) q->active = false;
        }
        if (g->level_finished && g->flag_phase == 3) {
            /* PlayerEndLevel: Mario keeps walking right inside the castle (hidden behind its
             * bricks thanks to behind_bg) for a quarter of a tile, like the original does
             * until the area ends. */
            if (g->p.behind_bg && g->has_castle && g->p.x < (float)(g->castle_col * TS + 32)) {
                g->p.x += 1.3f;
                if (g->p.anim_timer > 0) g->p.anim_timer--;
                if (g->p.anim_timer == 0) { g->p.anim_timer = 4; g->p.anim = (g->p.anim + 1) % 3; }
            }
            /* AwardGameTimerPoints: the remaining time drains into 50-point bonuses, one
             * unit every four frames, with the timer tick sound (the HUD counts down to 000
             * during the ending, as in the original).  The fireworks were chosen from the
             * last timer digit before the drain started. */
            if (g->time_left > 0 && (g->tick & 3) == 0) {
                g->time_left--;
                add_score(g, 50);
                sfx(g, SND_TICK);
            }
            /* RaiseFlagSetoffFWorks: the star flag on the castle rises 1 px/frame up to
             * Y = $72 (114), which is where it becomes visible above the tower. */
            if (g->has_star_flag && g->star_flag_y_cur > 114) g->star_flag_y_cur--;
            /* Firework explosions: 3 graphics phases of 8 frames (tiles $68, $67, $66); when
             * an explosion finishes it awards 500 points and plays the Blast sound. */
            for (int i = 0; i < MAX_FIREWORKS; i++) {
                Firework *fw = &g->fireworks[i];
                if (!fw->active) continue;
                fw->timer++;
                if (fw->timer >= 24) {
                    fw->active = false;
                    add_score(g, 500);
                    sfxp(g, SND_FIREWORKS);
                }
            }
            /* InitFireworks: once the star flag is up, a new firework is launched every 32
             * frames until the counter is used up.  Positions come from the original tables,
             * relative to the star flag object: (star flag X - 48, 0) + FireworksX/YPosData
             * indexed by FireworksCounter + state of the star flag object. */
            if (g->fireworks_left > 0 && (!g->has_star_flag || g->star_flag_y_cur <= 114)) {
                if (--g->fireworks_timer <= 0) {
                    static const uint8_t FW_X[6] = { 0x00, 0x30, 0x60, 0x60, 0x00, 0x20 };
                    static const uint8_t FW_Y[6] = { 0x60, 0x40, 0x70, 0x40, 0x60, 0x30 };
                    int idx = (g->fireworks_left - 1) + g->star_flag_state;
                    if (idx < 0) idx = 0;
                    if (idx > 5) idx = 5;
                    Firework *slot = NULL;
                    for (int i = 0; i < MAX_FIREWORKS; i++) {
                        if (!g->fireworks[i].active) { slot = &g->fireworks[i]; break; }
                    }
                    if (slot) {
                        slot->active = true;
                        slot->x = g->star_flag_x - 48.0f + (float)FW_X[idx];
                        slot->y = (float)FW_Y[idx];
                        slot->timer = 0;
                        g->fireworks_left--;
                        g->fireworks_timer = 32;
                    }
                }
            }
        }
        if (g->level_finished) {
            if (g->ending_timer > 0) g->ending_timer--;
            if (g->ending_timer <= 0) {
                g->level_finished = false;
                finish_level(g);
            }
        }
        break;
    case GM_DEAD:
        update_dead(g);
        break;
    case GM_CLEAR:
        break;
    case GM_GAMEOVER:
        g->mode_timer++;
        /* Continue (original secret code): hold Jump (A, or B/fire) and press Start on the
         * GAME OVER screen -> restart at the beginning of the current world with 3 lives.
         * A plain Start press still returns to the title screen. */
        if (g->mode_timer > 30 && start_pressed && (in.a || in.b)) {
            int w = g->world;
            if (w < 1) w = 1;
            if (w > 8) w = 8;
            g->lives[0] = 3; g->lives[1] = 3;
            game_begin_level(g, w, 1);
            g->mode = GM_INTRO; g->mode_timer = 110;
            g->p.state = 0;
            sounds_play(SND_INTRO);
        }
        else if ((start_pressed || a_pressed) && g->mode_timer > 30) game_return_to_title(g);
        else if (g->mode_timer > 420) game_return_to_title(g);
        break;
    case GM_VICTORY:
        g->mode_timer++;
        /* PlayerEndWorld (1247-1255): after world 8, B sets WorldSelectEnableFlag (world select /
         * PrimaryHardMode for the next game), which persists on the title screen. */
        if (in.b && g->mode_timer > 60) {
            g->hard_mode = true;
            game_return_to_title(g);
        } else if ((start_pressed || a_pressed) && g->mode_timer > 60) game_return_to_title(g);
        break;
    default:
        break;
    }
}
