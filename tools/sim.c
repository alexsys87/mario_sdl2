#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game.h"
#define SDL_MAIN_HANDLED
#include "devmenu.h" /* only for devmenu_set_god_mode(); keep our own main() (no SDL_main) */
#include "help.h"    /* F1 controls help overlay / F9 dev menu event split */
#include "gamepad.h" /* SDL2 GameController mapping helpers (pad 1 = P1, pad 2 = P2) */
#include "sounds.h"

/* Full-height jump (A held) height profile used by the 2-4 lift bot: the jump starts at
 * vy = -5.25, gravity 0.18 while rising with A held (~29 frames) then 0.52 (max fall 4.8). */
static float bot_jump_rise(int t) {
    if (t <= 0) return 0.0f;
    if (t <= 29) return 5.25f * (float)t - 0.09f * (float)t * (float)t;
    float u = (float)(t - 29);
    return 76.5f - 0.26f * u * u;
}
/* Frames until a full jump from feet height h0 lands on a box whose top starts at h1 and
 * moves by vbox px/frame (positive = down); -1 if the feet never meet the box. */
static int bot_land_t(float h0, float h1, float vbox) {
    for (int t = 12; t <= 95; t++) {
        float prev = h0 - bot_jump_rise(t - 1), next = h0 - bot_jump_rise(t);
        float box = h1 + vbox * (float)t;
        if (prev <= box + 1.0f && next >= box && next <= 236.0f) return t;
    }
    return -1;
}

static void step(Game *g, GameInput in, int n) {
    for (int i = 0; i < n; i++) game_tick(g, in);
}
static void show(const char *tag, const Game *g) {
    printf("%-22s mode=%d %d-%d x=%.0f y=%.0f pow=%d lives=%d score=%d coins=%d blocks=%d kills=%d time=%d\n",
           tag, g->mode, g->world, g->level, g->p.x, g->p.y, g->p.power, g->lives[0], g->score[0], g->coins[0],
           g->stat_blocks_hit, g->stat_enemies_killed, g->time_left);
}
static void start_game(Game *g, int level) {
    GameInput in; memset(&in, 0, sizeof(in));
    game_init(g);
    if (level == 1) {
        in.start = true; game_tick(g, in); in.start = false;
        step(g, in, 125);
    } else {
        game_start(g, 1, 1, level);
        step(g, in, 125);
    }
}

/* Start any level directly (world 1..8) and skip its intro card; enemy spawns are cleared so
 * the test controls the scene. */
static void start_world(Game *g, int world, int level) {
    GameInput in; memset(&in, 0, sizeof(in));
    game_start(g, 1, world, level);
    step(g, in, 125);
    g->nspawns = 0; memset(g->enemies, 0, sizeof(g->enemies));
}

/* One flat-ground jump trial for the original land jump test: small Mario at x=40 on
 * 1-1's floor (p.y=192, box top 176), horizontal speed vx, A held for `hold` ticks then
 * released.  Returns the apex rise, airborne frame count (takeoff through landing tick)
 * and the early trajectory samples used to check the fixed-point cadence. */
typedef struct { int apex, air, r1, r7; } JumpTrial;
static JumpTrial jump_trial(Game *g, float vx, int hold) {
    Player *p = &g->p;
    JumpTrial r; memset(&r, 0, sizeof(r));
    p->power = 0; p->crouch = 0; p->state = 0; p->dead = 0; p->invuln = 0; p->ride = 0;
    p->climb = 0; p->land_jump = 0; p->jump_hold = 0;
    p->x = 40.0f; p->y = 192.0f; p->vx = vx; p->vy = 0.0f; p->on_ground = 1; p->facing = 1; p->prev_a = 0;
    g->cam_x = 0.0f; g->nspawns = 0; memset(g->enemies, 0, sizeof(g->enemies)); g->nfrenzy = 0;
    int took = -1, miny = 100000;
    for (int f = 1; f <= hold + 120; f++) {
        GameInput in; memset(&in, 0, sizeof(in)); in.a = (f <= hold);
        game_tick(g, in);
        int top = (int)lroundf(p->y + (float)(p->power > 0 ? 30 : 16) - 32.0f);
        if (took < 0 && (!p->on_ground || top < 176)) took = f;
        if (took > 0) {
            if (top < miny) miny = top;
            if (f == 1) r.r1 = 176 - top;
            if (f == 7) r.r7 = 176 - miny;
            if (p->on_ground && f > took) { r.air = f; break; }
        }
    }
    r.apex = 176 - miny;
    return r;
}
static int cell_ix(int c, int r) { return c * MAX_ROWS + r; }

/* Drop a player from 20 px above `top_y` at x and check that he lands on the solid pipe top
 * (feet at top_y) without starting any pipe entry. */
static int land_on_pipe_top(Game *g, float x, float top_y, int power) {
    Player *p = &g->p;
    float h = (power > 0) ? 30.0f : 16.0f;
    GameInput none; memset(&none, 0, sizeof(none));
    p->power = power; p->crouch = 0; p->state = 0; p->dead = 0; p->invuln = 0; p->ride = 0;
    p->x = x; p->y = top_y - h - 20.0f; p->vx = 0.0f; p->vy = 2.0f; p->on_ground = 0;
    p->facing = 1; p->prev_a = 0; p->jump_hold = 0;
    for (int f = 0; f < 40 && !p->on_ground; f++) game_tick(g, none);
    float feet = p->y + ((p->power > 0 && !p->crouch) ? 30.0f : 16.0f);
    return p->on_ground && fabsf(feet - top_y) < 0.01f && g->pipe_scene == 0 && !p->behind_bg;
}

/* Walk right into the flagpole base block and jump once stopped against it.  The base block
 * $61 (row 10, y 192..208) is solid and stops Mario at p.x = flag_x - 12; the side probes of
 * PlayerBGCollision only reach the climbable shaft metatile $25 (rows 1..9) after rising at
 * least 9 px (Player_Y_Position <= 167), so the pole can only be grabbed in mid-air. */
static GameInput flag_walk_jump(const Game *g, int *hold) {
    GameInput ai; memset(&ai, 0, sizeof(ai));
    ai.right = true; ai.b = true;
    if (g->flag_phase == 0) {
        if (*hold > 0) { ai.a = true; (*hold)--; }
        else if (g->p.on_ground && g->p.x >= g->flag_x - 12.5f) { *hold = 25; ai.a = true; }
    }
    return ai;
}

/* Keep the player hovering at a fixed screen spot while testing platform / Bowser behaviour. */
static void hover_cam(Game *g, float cam, float px) {
    g->cam_x = cam; g->p.x = px; g->p.y = 96.0f; g->p.vx = 0.0f; g->p.vy = 0.0f;
    g->p.on_ground = 0; g->p.star_timer = 250; g->p.dead = 0; g->p.state = 0; g->p.invuln = 0;
}
static void filter_spawns(Game *g, uint8_t keep1, uint8_t keep2) {
    for (int i = 0; i < g->nspawns; i++)
        if (g->spawns[i].type != keep1 && g->spawns[i].type != keep2) g->spawn_done[i] = 1;
    memset(g->enemies, 0, sizeof(g->enemies));
}
static Platform *plat_at(Game *g, float x) {
    for (int i = 0; i < 8; i++)
        if (g->platforms[i].active && fabsf(g->platforms[i].x - x) < 0.5f) return &g->platforms[i];
    return NULL;
}

/* ---- World 4-4 / 7-4 seamless loop-command helpers (ProcLoopCommand / ExecGameLoopback) ----
 * A loopback never moves the screen or the player: the original rewinds the area parser four
 * pages and re-renders only the columns at its front, keeping the already displayed nametable
 * untouched.  The port models this as a tape (see loop_tape_rewind in game.c): the pristine
 * logical columns are materialised from the parser front on with a +64 column shift, and a
 * later loopback rebases the whole world 64 columns left (camera, player and every world
 * anchor together) so nothing visibly jumps.  The helpers below place the player on a given
 * row (feet 96 = row 4, 160 = row 8, 208 = row 11), run right until a loop command fires and
 * check pixel continuity, the untouched rendered prefix and the re-rendered logical tail. */
static void place_loop(Game *g, float cam, float feet) {
    g->cam_x = cam;
    g->p.x = cam + 112.0f; g->p.y = feet - 16.0f;
    g->p.power = 0; g->p.crouch = 0; g->p.state = 0; g->p.dead = 0; g->p.invuln = 0;
    g->p.star_timer = 300; g->p.vx = 0.0f; g->p.vy = 0.0f; g->p.on_ground = 1; g->p.ride = 0;
    g->p.jump_hold = 0;
}
/* Every column from the parser front on must be the pristine logical column c - loop_shift. */
static int tape_tail_ok(const Game *g) {
    if (!g->loop_ready) return 0;
    int front = (int)floorf((g->cam_x + 366.0f) / TS);
    if (front < 0) front = 0;
    for (int c = front; c < g->width; c++) {
        int b = c - g->loop_shift;
        if (b < 0 || b >= (int)g->lvl->width) return 0;
        for (int r = 0; r < MAX_ROWS; r++) {
            int i = cell_ix(c, r), j = cell_ix(b, r);
            if (g->grid[i] != g->loop_base_grid[j] || g->cell[i] != g->loop_base_cell[j] ||
                g->content[i] != g->loop_base_content[j]) return 0;
        }
    }
    return 1;
}
static int spawns_are(const Game *g, const int want[][2], int n) {
    if (g->nspawns != n) return 0;
    int used[MAX_SPAWNS]; memset(used, 0, sizeof(used));
    for (int i = 0; i < n; i++) {
        int found = 0;
        for (int k = 0; k < g->nspawns; k++) {
            int x = (int)g->spawns[k].xlo | ((int)g->spawns[k].xhi << 8);
            if (!used[k] && x == want[i][0] && g->spawns[k].type == want[i][1]) {
                used[k] = 1; found = 1; break;
            }
        }
        if (!found) return 0;
    }
    return 1;
}
typedef struct {
    int hit, frames, rebased, prefix_ok, vis_ok, still_ok, tail_ok;
    int width, end_col, bridge_col, axe_col, shift, r_col, nspawns;
    float cam0, cam1, px0, px1;
} LoopEvent;
/* Hold Right+B until a loop command fires (a counter / tape field changes, or the world is
 * rebased: camera drops 1024 px because everything moved 64 columns left together).  prefix_ok:
 * every column before the parser front is unchanged, compared with the pre-tick snapshot
 * shifted by 64 on a rebase; vis_ok repeats that for the visible columns; still_ok: camera and
 * player move only by the whole-world -1024 px rebase (or not at all), player Y and ground
 * contact untouched; tail_ok: re-rendered columns equal the pristine logical area. */
static LoopEvent run_loop_event(Game *g, int maxf) {
    static uint8_t pg[MAX_CELLS], pc[MAX_CELLS], pn[MAX_CELLS];
    LoopEvent r; memset(&r, 0, sizeof(r));
    int o44 = g->loop44, os = g->loop74_stage, ot = g->loop74_tries, oo = g->loop74_ok;
    int osh = g->loop_shift, orc = g->loop_r_col;
    GameInput in; memset(&in, 0, sizeof(in)); in.right = true; in.b = true;
    for (int f = 0; f < maxf; f++) {
        int old_w = g->width;
        memcpy(pg, g->grid, (size_t)old_w * MAX_ROWS);
        memcpy(pc, g->cell, (size_t)old_w * MAX_ROWS);
        memcpy(pn, g->content, (size_t)old_w * MAX_ROWS);
        float c0 = g->cam_x, x0 = g->p.x, y0 = g->p.y;
        game_tick(g, in);
        int cam_drop = (g->cam_x < c0 - 500.0f);
        int changed = cam_drop || g->loop44 != o44 || g->loop74_stage != os ||
                      g->loop74_tries != ot || g->loop74_ok != oo ||
                      g->loop_shift != osh || g->loop_r_col != orc;
        if (!changed) continue;
        r.hit = 1; r.frames = f + 1; r.rebased = cam_drop;
        r.cam0 = c0; r.cam1 = g->cam_x; r.px0 = x0; r.px1 = g->p.x;
        int drop = cam_drop ? 64 : 0;
        int front = (int)floorf((g->cam_x + 366.0f) / TS);
        if (front < 0) front = 0;
        int prefix_ok = 1;
        for (int c = 0; c < front && prefix_ok; c++) {
            int oc = c + drop;
            if (c >= g->width || oc < 0 || oc >= old_w) { prefix_ok = 0; break; }
            for (int k = 0; k < MAX_ROWS; k++) {
                if (g->grid[cell_ix(c,k)] != pg[cell_ix(oc,k)] ||
                    g->cell[cell_ix(c,k)] != pc[cell_ix(oc,k)] ||
                    g->content[cell_ix(c,k)] != pn[cell_ix(oc,k)]) { prefix_ok = 0; break; }
            }
        }
        int c_lo = (int)floorf(g->cam_x / TS);
        int c_hi = (int)floorf((g->cam_x + SCREEN_W - 1) / TS);
        int vis_ok = 1;
        for (int c = c_lo; c <= c_hi && vis_ok; c++) {
            int oc = c + drop;
            if (c < 0 || c >= g->width || oc < 0 || oc >= old_w) { vis_ok = 0; break; }
            for (int k = 0; k < MAX_ROWS; k++) {
                if (g->grid[cell_ix(c,k)] != pg[cell_ix(oc,k)] ||
                    g->cell[cell_ix(c,k)] != pc[cell_ix(oc,k)] ||
                    g->content[cell_ix(c,k)] != pn[cell_ix(oc,k)]) { vis_ok = 0; break; }
            }
        }
        r.prefix_ok = prefix_ok; r.vis_ok = vis_ok;
        float rel_dx = (g->p.x - g->cam_x) - (x0 - c0);
        float want_dx = cam_drop ? -1024.0f : 0.0f;
        r.still_ok = (fabsf(g->cam_x - c0 - want_dx) < 8.0f &&
                      fabsf(g->p.x - x0 - want_dx) < 16.0f && fabsf(rel_dx) < 8.0f &&
                      fabsf(g->p.y - y0) < 0.01f && g->p.on_ground == 1);
        r.width = g->width; r.end_col = g->end_col; r.bridge_col = g->bridge_col;
        r.axe_col = g->axe_col; r.shift = g->loop_shift; r.r_col = g->loop_r_col;
        r.nspawns = g->nspawns;
        r.tail_ok = tape_tail_ok(g);
        break;
    }
    return r;
}
static int event_clean(const LoopEvent *r) {
    return r->hit && r->prefix_ok && r->vis_ok && r->still_ok && r->tail_ok;
}
/* Tail relocated by a 4-page loopback (tail page shifted +64 columns = +4 pages). */
static int expect_44_tail(const Game *g, int R) {
    return g->width == 272 && g->end_col == 245 && g->bridge_col == 224 && g->axe_col == 237 &&
           g->has_bridge && g->has_axe && fabsf(g->cam_max_x - 3568.0f) < 0.5f &&
           g->has_toad && fabsf(g->toad_x - 3984.0f) < 0.5f && g->loop_shift == 64 &&
           g->loop_r_col == R * 16 && fabsf(g->level_w - 272.0f * TS) < 0.01f;
}
static int expect_74_tail(const Game *g, int R) {
    return g->width == 304 && g->end_col == 277 && g->bridge_col == 256 && g->axe_col == 269 &&
           g->has_bridge && g->has_axe && fabsf(g->cam_max_x - 4080.0f) < 0.5f &&
           g->has_toad && fabsf(g->toad_x - 4496.0f) < 0.5f && g->loop_shift == 64 &&
           g->loop_r_col == R * 16 && fabsf(g->level_w - 304.0f * TS) < 0.01f;
}

/* ---- helpers for the stomp-chain tests ---- */
static Enemy *place_goomba(Game *g, float x) {
    memset(g->enemies, 0, sizeof(g->enemies));
    Enemy *e = &g->enemies[0];
    e->active = true; e->type = EN_GOOMBA; e->state = 0;
    e->x = x; e->base_x = x; e->y = 192.0f; e->w = 14; e->h = 16;
    e->vx = 0.0f; e->dir = 1; e->on_ground = 1; e->pal = 1;
    return e;
}
/* Drop small Mario from mid-air onto a fresh goomba (no ground contact between calls) and
 * return the floatey number (kind 5, timer 47 = just created) of the resulting stomp. */
static Popup *stomp_one(Game *g, GameInput *in) {
    Enemy *e = place_goomba(g, 101.0f);
    g->p.x = 100.0f; g->p.y = 160.0f; g->p.vx = 0.0f; g->p.vy = 2.0f;
    g->p.on_ground = 0; g->p.state = 0; g->p.power = 0; g->p.crouch = 0;
    for (int f = 0; f < 12; f++) {
        game_tick(g, *in);
        if (e->state == 2) {
            for (int i = 0; i < MAX_POPUPS; i++) {
                Popup *q = &g->popups[i];
                if (q->active && q->kind == 5 && q->timer == 47) return q;
            }
            return NULL;
        }
    }
    return NULL;
}

/* ---- helpers for the Bullet Bill cannon tests ---- */
static Enemy *place_bullet(Game *g, float x, float y) {
    memset(g->enemies, 0, sizeof(g->enemies));
    memset(g->hammers, 0, sizeof(g->hammers));
    g->nspawns = 0;
    g->ncannons = 0; /* no cannon fire during the collision test */
    Enemy *e = &g->enemies[1];
    e->active = true; e->type = EN_BULLET; e->state = 1;
    e->x = x; e->base_x = x; e->y = y; e->base_y = y;
    e->w = 16; e->h = 24; e->pal = 3; e->fireproof = true; e->dir = -1;
    e->y_pos = ((int)floorf(y)) & 0xff; e->y_high = 1;
    return e;
}

/* ---- helpers for the Hammer Bro tests ---- */
static Enemy *place_hb(Game *g, float x, float y) {
    memset(g->enemies, 0, sizeof(g->enemies));
    memset(g->hammers, 0, sizeof(g->hammers));
    g->nspawns = 0;
    Enemy *e = &g->enemies[0];
    e->active = true; e->type = EN_HAMMER; e->state = 0;
    e->x = x; e->base_x = x; e->y = y; e->base_y = y;
    e->w = 16; e->h = 24; e->dir = -1; e->pal = 1; e->timer = 0x80;
    e->y_pos = ((int)floorf(y)) & 0xff; e->y_high = 1;
    return e;
}

/* ---- helpers for the underwater tests (2-2 / 7-2) ---- */
/* Original Player_Y_Position: top of the 32-px player box in screen coordinates. */
static int water_y(const Game *g) {
    return (int)floorf(g->p.y) + ((g->p.power > 0 && !g->p.crouch) ? 30 : 16) - 32;
}
/* Place the player in a water area with the original fixed-point fields set up: x is the port
 * hit box X (= original X + 2) and Y the original Player_Y_Position. */
static void water_place(Game *g, float x, int Y, int pstate) {
    Player *p = &g->p;
    int h = (p->power > 0 && !p->crouch) ? 30 : 16;
    p->x = x; p->y = (float)(Y + 32 - h);
    p->vx = 0.0f; p->vy = 0.0f;
    p->pstate = pstate; p->on_ground = (pstate == 0) ? 1 : 0;
    p->ys_speed = 0; p->ys_force = 0; p->ys_dummy = 0;
    p->xs_speed = 0; p->xs_force = 0; p->xs_mforce = 0; p->xs_abs = 0;
    p->v_force = 10; p->v_force_down = 10; p->swim_timer = 0; p->swim_origin = Y;
    p->moving_dir = 0; p->facing = 1; p->collision_bits = 0xff;
    p->anim = 0; p->anim_timer = 0; p->anim_set = 7; p->whirlpool_flag = 0;
    p->crouch = 0; p->state = 0; p->dead = 0; p->invuln = 0; p->star_timer = 0;
    p->climb = 0; p->ride = 0; p->jump_hold = 0; p->prev_a = 0; p->prev_b = 0; p->behind_bg = 0;
}
/* Start World 2-2 (water area) past the intro card with the static enemy spawns removed. */
static void water_fresh(Game *g) {
    GameInput none; memset(&none, 0, sizeof(none));
    game_init(g); game_start(g, 1, 2, 2); step(g, none, 125);
    g->nspawns = 0; memset(g->enemies, 0, sizeof(g->enemies));
}

/* Bump the block at (col,row) from below on this tick (whatever size g->p.power is):
 * put the head just below the block's bottom edge with upward speed, so move_player_y
 * hits the block above the head and calls hit_block_from_below. */
static void bump_block_at(Game *g, int col, int row) {
    GameInput none; memset(&none, 0, sizeof(none));
    g->p.x = (float)(col * TS + 2);
    g->p.y = (float)(HUD_H + (row + 1) * TS) + 1.0f; /* one pixel below the block bottom */
    g->p.vx = 0.0f; g->p.vy = -4.0f; g->p.on_ground = 0; g->p.crouch = 0; g->p.state = 0;
    game_tick(g, none);
}

/* One key-down event routed exactly like the main loop: F1 controls help has priority unless
 * the dev menu is open, then the dev menu gets the event.  Returns 1 = help consumed,
 * 2 = dev menu consumed, 0 = event left for the game / main loop (Esc = quit). */
static int ui_key_event(SDL_Keycode sym, int repeat, Game *g) {
    SDL_Event ev; memset(&ev, 0, sizeof(ev));
    ev.type = SDL_KEYDOWN; ev.key.repeat = repeat; ev.key.keysym.sym = sym;
    if (!devmenu_is_open() && help_handle_event(&ev)) return 1;
    if (devmenu_handle_event(&ev, g)) return 2;
    return 0;
}

int main(void) {
    static Game g;
    GameInput in;
    int pass = 0, fail = 0;

    /* ---- bot run ---- */
    start_game(&g, 1);
    show("after intro", &g);
    int maxx = 0, jumping = 0, release_timer = 0;
    for (int f = 0; f < 12000 && (g.mode == GM_PLAY || g.mode == GM_DEAD || g.mode == GM_INTRO); f++) {
        memset(&in, 0, sizeof(in));
        in.right = true; in.b = true;
        /* A piranha plant is sticking out of (or rising from) a pipe ahead: stop and wait
         * until it has fully retreated (it stays hidden while the player is next to the pipe). */
        int piranha_ahead = 0;
        if (g.p.on_ground) {
            for (int i = 0; i < MAX_ENEMIES; i++) {
                Enemy *e = &g.enemies[i];
                if (!e->active || e->type != EN_PIRANHA) continue;
                if (e->state == 0 && e->dir == 0) continue; /* hidden and idle */
                float dist = e->x - (g.p.x + 12.0f);
                if (dist > -8.0f && dist < 170.0f) { piranha_ahead = 1; break; }
            }
        }
        if (piranha_ahead) { in.right = false; in.b = false; }
        int ph = g.p.power > 0 ? 30 : 16;
        int r_mid = (int)((g.p.y + 8 - HUD_H) / TS);
        int r_lo = (int)((g.p.y + (float)ph - 10 - HUD_H) / TS);
        int r_foot = (int)((g.p.y + (float)ph + 2 - HUD_H) / TS);
        int ahead_c = (int)((g.p.x + 22) / TS);
        int ahead_w = (int)((g.p.x + 50) / TS); /* early look-ahead so tall pipes are cleared */
        int need = 0;
        if (game_cell_solid(&g, ahead_c, r_mid) || game_cell_solid(&g, ahead_c, r_lo) ||
            game_cell_solid(&g, ahead_w, r_mid) || game_cell_solid(&g, ahead_w, r_lo)) need = 1;
        if (!game_cell_solid(&g, ahead_c, r_foot + 1) && !game_cell_solid(&g, ahead_c, r_foot + 2) &&
            !game_cell_solid(&g, ahead_c, r_foot + 3)) need = 1;
        int need_enemy = 0;
        for (int i = 0; i < MAX_ENEMIES; i++) {
            Enemy *e = &g.enemies[i];
            if (!e->active || e->state == 2) continue;
            if (e->type == EN_PIRANHA || e->type == EN_FIREBAR || e->type == EN_PODOBOO) continue;
            float dist = e->x - (g.p.x + 12.0f);
            if (dist > -4.0f && dist < 42.0f && e->y + e->h > g.p.y + 2.0f) { need = 1; need_enemy = 1; }
        }
        /* while waiting for a piranha plant only jump straight up to dodge enemies */
        if (piranha_ahead) need = need_enemy;
        if (g.p.on_ground) {
            if (jumping) { jumping = 0; release_timer = 2; }
            if (need && release_timer == 0) { jumping = 1; }
        }
        if (release_timer > 0 && !(jumping && !g.p.on_ground)) release_timer--;
        in.a = (jumping && (g.p.on_ground || (g.p.vy < 0 && release_timer == 0)));
        if (g.p.on_ground && jumping && release_timer > 0) in.a = 0;
        game_tick(&g, in);
        if (f == 120) show("bot play", &g);
        int px = (int)g.p.x;
        if (px > maxx) maxx = px;
        if (g.mode == GM_PLAY && g.world == 1 && g.level == 2) break;
    }
    show("after bot", &g);
    printf("bot max_x=%d\n", maxx);

    /* ---- block hit test ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 16 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    in.a = true; step(&g, in, 16); in.a = false; step(&g, in, 30);
    printf("TEST block_hit: blocks=%d coins=%d score=%d cell(16,7)=%d content=%d\n", g.stat_blocks_hit, g.coins[0], g.score[0], g.cell[16*13+7], g.content[16*13+7]);
    if (g.stat_blocks_hit >= 1 && g.cell[16 * 13 + 7] == CT_USED) pass++; else fail++;

    /* ---- corner sliding around a block above a pillar edge (original PlayerBGCollision):
     * 3-2 has a pillar at column 60 (rows 8..10) and a block four rows above it at (60,4).
     * Big Mario standing at the left edge of the pillar (p.x = 950, feet 160) jumps holding
     * Right+A: the single centre head probe (original X+8, Y+4) is still left of the block,
     * so the side probes (X+2 / X+13 at Y+8 and Y+24) push him left out of column 60 while
     * the ascent continues, and he lands on top of the block (feet 96) without bumping it.
     * Centred under the block (p.x = 959) the centre head probe bumps it from below and he
     * falls back to the pillar/ground instead.  Small Mario at the left edge slides around
     * with the side probe at Y+24 (taking off 4 px further left, base-14: with the original
     * 4 px initial jump rise the centre head probe reaches the block before that low side
     * probe does at base-10), and big Mario at the right edge holding Left+A does the
     * mirror slide.  The block is a used block ($c4) like in the reported scenario. ---- */
    {
        start_world(&g, 3, 2);
        int bi = 60 * MAX_ROWS + 4;
        float base = 60.0f * TS;
        GameInput hold;
        int big_ok = 0, big_stat = -1, big_cell = -1, center_hit = 0, center_land = 0;
        int small_ok = 0, left_ok = 0;
        /* big Mario, left edge of the pillar, jumping right */
        memset(&in, 0, sizeof(in));
        g.stat_blocks_hit = 0;
        g.cell[bi] = CT_USED; g.grid[bi] = 0xC4;
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.dead = 0; g.p.invuln = 0; g.p.ride = 0;
        g.p.x = base - 10.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0;
        g.p.on_ground = 1; g.p.prev_a = 0; g.p.jump_hold = 0; g.cam_x = 850.0f;
        for (int f = 0; f < 45 && !big_ok; f++) {
            memset(&hold, 0, sizeof(hold)); hold.right = true; hold.a = true;
            game_tick(&g, hold);
            if (g.p.on_ground && fabsf(g.p.y + 30.0f - 96.0f) < 0.01f &&
                g.p.x < base + 16.0f && g.p.x + 12.0f > base) big_ok = 1;
        }
        big_stat = g.stat_blocks_hit; big_cell = g.cell[bi];
        /* big Mario centred under the block: head bump instead of landing on top */
        start_world(&g, 3, 2);
        g.stat_blocks_hit = 0;
        g.cell[bi] = CT_USED; g.grid[bi] = 0xC4;
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.dead = 0; g.p.invuln = 0; g.p.ride = 0;
        g.p.x = base - 1.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0;
        g.p.on_ground = 1; g.p.prev_a = 0; g.p.jump_hold = 0; g.cam_x = 850.0f;
        for (int f = 0; f < 45; f++) {
            memset(&hold, 0, sizeof(hold)); hold.right = true; hold.a = true;
            game_tick(&g, hold);
            if (g.p.on_ground && fabsf(g.p.y + 30.0f - 96.0f) < 0.01f &&
                g.p.x < base + 16.0f && g.p.x + 12.0f > base) center_land = 1;
        }
        center_hit = (g.stat_blocks_hit >= 1 && !center_land);
        /* small Mario, left edge, jumping right */
        start_world(&g, 3, 2);
        g.stat_blocks_hit = 0;
        g.cell[bi] = CT_USED; g.grid[bi] = 0xC4;
        g.p.power = 0; g.p.crouch = 0; g.p.state = 0; g.p.dead = 0; g.p.invuln = 0; g.p.ride = 0;
        g.p.x = base - 14.0f; g.p.y = 160.0f - 16.0f; g.p.vx = 0; g.p.vy = 0;
        g.p.on_ground = 1; g.p.prev_a = 0; g.p.jump_hold = 0; g.cam_x = 850.0f;
        for (int f = 0; f < 45 && !small_ok; f++) {
            memset(&hold, 0, sizeof(hold)); hold.right = true; hold.a = true;
            game_tick(&g, hold);
            if (g.p.on_ground && fabsf(g.p.y + 16.0f - 96.0f) < 0.01f &&
                g.p.x < base + 16.0f && g.p.x + 12.0f > base) small_ok = 1;
        }
        /* big Mario, right edge of the pillar, jumping left */
        start_world(&g, 3, 2);
        g.stat_blocks_hit = 0;
        g.cell[bi] = CT_USED; g.grid[bi] = 0xC4;
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.dead = 0; g.p.invuln = 0; g.p.ride = 0;
        g.p.x = base + 13.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0;
        g.p.on_ground = 1; g.p.prev_a = 0; g.p.jump_hold = 0; g.cam_x = 850.0f;
        for (int f = 0; f < 45 && !left_ok; f++) {
            memset(&hold, 0, sizeof(hold)); hold.left = true; hold.a = true;
            game_tick(&g, hold);
            if (g.p.on_ground && fabsf(g.p.y + 30.0f - 96.0f) < 0.01f &&
                g.p.x < base + 16.0f && g.p.x + 12.0f > base) left_ok = 1;
        }
        int corner_ok = (big_ok && big_stat == 0 && big_cell == CT_USED &&
                         small_ok && left_ok && center_hit && !center_land);
        printf("TEST corner slide: big=%d(stat=%d cell=%d) small=%d left=%d center_bump=%d center_block=%d ok=%d\n",
               big_ok, big_stat, big_cell, small_ok, left_ok, center_hit, center_land, corner_ok);
        if (corner_ok) pass++; else fail++;
    }

    /* ---- land jump (PlayerPhysicsSub InitJS / JumpSwimSub / ImposeGravity 5922-6123, 7704):
     *      exact original 8-bit fixed-point arc.  FCEUX (1-1, standing small Mario, Y=176)
     *      gives apex/air frames 24/21 for a 1-frame A tap, 31/25 (4 frames), 41/30 (8),
     *      64/47 (24), 66/53 (full hold); the horizontal speed classes from Player_XSpeedAbsolute
     *      give 71/58 at 1.0 px/frame (class 2: JumpMForceData $1e / FallMForceData $60) and
     *      83/57 at 2.0 px/frame (class 3/4: initial speed -5, forces $28/$90); 1-frame
     *      taps are 27/24 at 1.0 and 29/21 at 2.0.  The first frame rises 4 px (initial
     *      Y_Speed -4, Y_MoveForce 0) and frame 7 is at rise 26 px. ---- */
    {
        start_world(&g, 1, 1);
        static const int holds[] = { 1, 4, 8, 24, 80 };
        static const int exp_apex[] = { 24, 31, 41, 64, 66 };
        static const int exp_air[] = { 21, 25, 30, 47, 53 };
        int stand_ok = 1;
        char detail[160]; detail[0] = 0;
        for (int k = 0; k < 5; k++) {
            JumpTrial t = jump_trial(&g, 0.0f, holds[k]);
            char one[40]; snprintf(one, sizeof(one), "%d:%d/%d ", holds[k], t.apex, t.air);
            strncat(detail, one, sizeof(detail) - strlen(detail) - 1);
            if (t.apex != exp_apex[k] || t.air != exp_air[k]) stand_ok = 0;
            if (holds[k] == 80 && (t.r1 != 4 || t.r7 != 26)) stand_ok = 0;
        }
        JumpTrial mid = jump_trial(&g, 1.0f, 80);
        JumpTrial fast = jump_trial(&g, 2.0f, 80);
        JumpTrial mtap = jump_trial(&g, 1.0f, 1);
        JumpTrial ftap = jump_trial(&g, 2.0f, 1);
        int speed_ok = (mid.apex == 71 && mid.air == 58 && fast.apex == 83 && fast.air == 57 &&
                        mtap.apex == 27 && mtap.air == 24 && ftap.apex == 29 && ftap.air == 21);
        int ok = stand_ok && speed_ok;
        printf("TEST land jump hold/speed: stand[%s] mid=%d/%d fast=%d/%d mtap=%d/%d ftap=%d/%d ok=%d\n",
               detail, mid.apex, mid.air, fast.apex, fast.air, mtap.apex, mtap.air,
               ftap.apex, ftap.air, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- brick shatter (SpawnBrickChunks 7416 / BlockObjectsCore 7443 / DrawBrickChunks 14162):
     * big Mario breaks the plain brick at 1-1 (col 20, row 7, metatile $51).  Two block objects
     * are spawned: the top pair at Y_Speed $fa (-6) on the block top (y=144) and the bottom pair
     * 8 px lower at Y_Speed $fc (-4); both move left 1 px/frame ($f0) and the second sprite of
     * every pair is mirrored from Block_Orig_XPos to orig_x + t + 7 (the +6 of DrawBrickChunks
     * plus the borrow/carry of its sec/sbc, always 1 here; checked against FCEUX OAM: left
     * x=118, right x=127 on the first tick), giving FOUR distinct
     * bricks (top-left, top-right, bottom-left, bottom-right).  Gravity force $50 accumulates
     * in Y_MoveForce with max fall speed 8; the animation dies once the top pair reaches $f0. */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.power = 1; g.p.crouch = 0;
    g.p.x = 20 * TS + 2.0f; g.p.y = 208.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 200.0f;
    step(&g, in, 2);
    in.a = true;
    int bf = 0;
    while (!g.brick_chunks.active && bf < 30) { game_tick(&g, in); bf++; }
    in.a = false;
    int bs_active = g.brick_chunks.active;
    int bs_cell = (g.cell[20 * MAX_ROWS + 7] == CT_EMPTY && g.grid[20 * MAX_ROWS + 7] == 0);
    int bx0 = 20 * TS;
    int bs_first = (bs_active && g.brick_chunks.orig_x == bx0 && g.brick_chunks.x == bx0 - 1 &&
                    g.brick_chunks.y[0] == 138 && g.brick_chunks.y[1] == 148 &&
                    g.brick_chunks.y_speed[0] == -6 && g.brick_chunks.y_speed[1] == -4 &&
                    g.brick_chunks.y_force[0] == 0x50 && g.brick_chunks.y_force[1] == 0x50);
    /* 6 more BlockObjectsCore ticks: left X = orig - t, mirrored right = orig + t + 6, the top
     * pair stays above the bottom pair, and both Y speeds are still climbing to the cap 8. */
    for (int k = 0; k < 6; k++) game_tick(&g, in);
    int t = 7;
    int bs_split = (g.brick_chunks.active && g.brick_chunks.x == bx0 - t &&
                    2 * g.brick_chunks.orig_x - g.brick_chunks.x + 7 == bx0 + t + 7 &&
                    g.brick_chunks.y[0] < g.brick_chunks.y[1] &&
                    g.brick_chunks.y[0] < 138 && g.brick_chunks.y[1] < 148 &&
                    g.brick_chunks.y_speed[0] >= -6 && g.brick_chunks.y_speed[0] <= 8 &&
                    g.brick_chunks.y_speed[1] >= -4 && g.brick_chunks.y_speed[1] <= 8);
    int bs_top_y = g.brick_chunks.y[0], bs_bot_y = g.brick_chunks.y[1];
    int bs_frames = 7;
    while (g.brick_chunks.active && bs_frames < 200) { game_tick(&g, in); bs_frames++; }
    int bs_end = (!g.brick_chunks.active && bs_frames > 30 && bs_frames < 150);
    printf("TEST brick shatter chunks: hit_f=%d active=%d cell=%d first=%d split=%d(y=%d/%d) end_f=%d\n",
           bf, bs_active, bs_cell, bs_first, bs_split, bs_top_y, bs_bot_y, bs_frames);
    if (bs_active && bs_cell && bs_first && bs_split && bs_end) pass++; else fail++;

    /* ---- 100 coins -> extra life (GiveOneCoin: CoinTally + 1; if it reaches 100 it is reset
     * to 0, NumberofLives is incremented and Sfx_ExtraLife plays - the 100th coin still
     * awards its 200 points).  Checked for a level coin, a coin from a bumped ? block and
     * for player 2 in 2P (the coin tally and life go to the player who collected it). ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 3 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    g.lives[0] = 3; g.coins[0] = 98; g.score[0] = 0;
    int lci = 3 * MAX_ROWS + 10;
    g.cell[lci] = CT_COIN; g.grid[lci] = 0xA5;
    step(&g, in, 1);
    int c99_ok = (g.coins[0] == 99 && g.lives[0] == 3 && g.score[0] == 200);
    g.cell[lci] = CT_COIN;
    step(&g, in, 1);
    int coin_life_ok = (g.coins[0] == 0 && g.lives[0] == 4 && g.score[0] == 400);
    /* 100th coin from a ? block (the same coin block as in the block_hit test above) */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 16 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    g.lives[0] = 3; g.coins[0] = 99; g.score[0] = 0;
    step(&g, in, 2);
    in.a = true; step(&g, in, 16); in.a = false; step(&g, in, 4);
    int block_life_ok = (g.coins[0] == 0 && g.lives[0] == 4 && g.stat_blocks_hit >= 1 && g.score[0] >= 200);
    /* 2P: player 2 collects the 100th coin */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.num_players = 2; g.cur_player = 1;
    g.p.x = 3 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    g.lives[0] = 3; g.lives[1] = 3; g.coins[0] = 99; g.coins[1] = 99; g.score[0] = 0; g.score[1] = 0;
    g.cell[lci] = CT_COIN;
    step(&g, in, 1);
    int p2_life_ok = (g.coins[1] == 0 && g.lives[1] == 4 && g.lives[0] == 3 && g.coins[0] == 99 &&
                      g.score[1] == 200 && g.score[0] == 0);
    printf("TEST 100 coins: c99=%d coin=%d block=%d p2=%d (lives=%d/%d coins=%d/%d score=%d/%d)\n",
           c99_ok, coin_life_ok, block_life_ok, p2_life_ok, g.lives[0], g.lives[1], g.coins[0], g.coins[1],
           g.score[0], g.score[1]);
    if (c99_ok && coin_life_ok && block_life_ok && p2_life_ok) pass++; else fail++;

    /* ---- land coin probes (PlayerBGCollision CheckForCoinMTiles, 11951/11981/11991/12069):
     *      the original probes the block buffer with head (X+8; Y+4 big standing / Y+18 small
     *      or crouching), both feet (X+3 / X+12 at Y+32; the right foot only when the left probe
     *      is empty) and sides (X+2 / X+13 at Y+8 + Y+24 for big standing, Y+24 for small).
     *      On 1-1's floor (row 11 top y=208) big Mario has Y=176 -> head probe y=180 = row 9,
     *      one tile above small Mario's head probe y=194 = row 10.  Big Mario standing under a
     *      row-9 coin must collect it without jumping (the old single centre probe only looked
     *      at row 10 and needed a jump), small Mario cannot reach it standing but gets it when
     *      he jumps; side probes also take adjacent row-9 coins, big Mario's lower side probes
     *      cover row 10, the foot probes take a coin on the feet row, and row 8 stays out of
     *      reach while standing. ---- */
    {
        GameInput none; memset(&none, 0, sizeof(none));
        const int col = 5;
        int c8 = cell_ix(col, 8), c9 = cell_ix(col, 9), c10 = cell_ix(col, 10);
        int c11 = cell_ix(col, 11), r9 = cell_ix(col + 1, 9);
        int sc0, co0;
        /* 1) big standing: head probe row 9 */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 2); g.p.y = 208.0f - 30.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c9] = CT_COIN; g.grid[c9] = 0xC2;
        sc0 = g.score[0]; co0 = g.coins[0];
        step(&g, none, 2);
        int big_head = (g.coins[0] == co0 + 1 && g.score[0] == sc0 + 200 &&
                        g.cell[c9] == CT_EMPTY && g.grid[c9] == 0 && g.p.on_ground && g.p.power == 1);
        /* 2) small standing: row 9 out of reach; a jump raises the head probe into it */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 0; g.p.crouch = 0; g.p.x = (float)(col * TS + 2); g.p.y = 192.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c9] = CT_COIN; g.grid[c9] = 0xC2;
        step(&g, none, 3);
        int small_stand = (g.coins[0] == 0 && g.cell[c9] == CT_COIN && g.p.on_ground == 1);
        GameInput jump = none; jump.a = true;
        int jf = 0;
        while (g.cell[c9] == CT_COIN && jf < 20) { game_tick(&g, jump); jf++; }
        int small_jump = (g.cell[c9] == CT_EMPTY && g.coins[0] == 1 && jf >= 1 && jf <= 4);
        /* 3) big right side probe: X+13 lands in col+1 (head/left probe stay in col) */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 7); g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[r9] = CT_COIN; g.grid[r9] = 0xC2;
        step(&g, none, 2);
        int side_r = (g.coins[0] == 1 && g.cell[r9] == CT_EMPTY);
        /* 4) big left side probe: X+2 lands in col (head/right probe stay in col+1) */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 12); g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c9] = CT_COIN; g.grid[c9] = 0xC2;
        step(&g, none, 2);
        int side_l = (g.coins[0] == 1 && g.cell[c9] == CT_EMPTY);
        /* 5) big lower side probes: row 10 (Y+24 = 200) at the aligned position */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 2); g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c10] = CT_COIN; g.grid[c10] = 0xC2;
        step(&g, none, 2);
        int lower_row = (g.coins[0] == 1 && g.cell[c10] == CT_EMPTY);
        /* 6) foot probes: the floor cell directly under the feet becomes a coin */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 2); g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c11] = CT_COIN; g.grid[c11] = 0xC2;
        step(&g, none, 1);
        int feet_coin = (g.coins[0] == 1 && g.cell[c11] == CT_EMPTY);
        /* 7) a row-8 coin is above every standing probe and stays */
        start_game(&g, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.x = (float)(col * TS + 2); g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0; g.cam_x = 0;
        g.cell[c8] = CT_COIN; g.grid[c8] = 0xC2;
        step(&g, none, 3);
        int high_miss = (g.coins[0] == 0 && g.cell[c8] == CT_COIN);
        /* 8) real 1-2 brick cluster: coins at row 3 (cols 41..44) hover one empty row (4)
         *    above the raised brick block at row 5.  Big Mario standing on top has Y=80 ->
         *    head probe row 3 and collects the coin without jumping; small Mario's head probe
         *    at row 4 misses it, so he has to jump. */
        start_world(&g, 1, 2);
        int b42 = cell_ix(42, 3);
        int pre_ok = (g.grid[b42] == 0xc2 && g.cell[b42] == CT_COIN &&
                      g.cell[cell_ix(42, 5)] == CT_BRICK);
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.x = 42.0f * TS + 2.0f;
        g.p.y = 112.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0;
        sc0 = g.score[0]; co0 = g.coins[0];
        step(&g, none, 2);
        int lvl12_big = (pre_ok && g.coins[0] == co0 + 1 && g.score[0] == sc0 + 200 &&
                         g.cell[b42] == CT_EMPTY && g.grid[b42] == 0 && g.p.on_ground &&
                         fabsf(g.p.y - 82.0f) < 0.01f && g.p.power == 1);
        start_world(&g, 1, 2);
        g.p.power = 0; g.p.crouch = 0; g.p.state = 0; g.p.x = 42.0f * TS + 2.0f;
        g.p.y = 112.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0;
        step(&g, none, 3);
        int lvl12_small_stand = (g.coins[0] == 0 && g.cell[b42] == CT_COIN && g.p.on_ground == 1);
        int jf2 = 0;
        while (g.cell[b42] == CT_COIN && jf2 < 20) { game_tick(&g, jump); jf2++; }
        int lvl12_small_jump = (g.cell[b42] == CT_EMPTY && g.coins[0] == 1 && jf2 >= 1 && jf2 <= 4);
        /* 10) big Mario walks right under the four row-3 coins with no jump input: the 1-2
         *     cluster empties without ever pressing A. */
        start_world(&g, 1, 2);
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.x = 41.0f * TS + 2.0f;
        g.p.y = 112.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.prev_a = 0;
        GameInput walk = none; walk.right = true;
        int wf = 0, all_gone = 0;
        for (; wf < 70; wf++) {
            all_gone = 1;
            for (int cc = 41; cc <= 44; cc++) if (g.cell[cell_ix(cc, 3)] == CT_COIN) all_gone = 0;
            if (all_gone) break;
            game_tick(&g, walk);
        }
        int walk_ok = 1;
        for (int cc = 41; cc <= 44; cc++) if (g.cell[cell_ix(cc, 3)] != CT_EMPTY) walk_ok = 0;
        walk_ok = walk_ok && g.coins[0] >= 4 && g.p.power == 1 && g.p.prev_a == 0 && wf < 70;
        int ok = big_head && small_stand && small_jump && side_r && side_l && lower_row &&
                 feet_coin && high_miss && lvl12_big && lvl12_small_stand && lvl12_small_jump &&
                 walk_ok;
        printf("TEST land coin probes: head=%d small_stand=%d small_jump=%d(jf=%d) side_r=%d side_l=%d lower=%d feet=%d high=%d lvl12=%d/%d/%d(jf=%d) walk=%d(wf=%d) ok=%d\n",
               big_head, small_stand, small_jump, jf, side_r, side_l, lower_row, feet_coin, high_miss,
               lvl12_big, lvl12_small_stand, lvl12_small_jump, jf2, walk_ok, wf, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- multi-coin bricks (original BrickWithCoins: item 7 / metatiles $58 in ground areas,
     *      $5d elsewhere).  The first bump with BrickCoinTimerFlag clear loads BrickCoinTimer
     *      ($079d) with $0b and sets the flag; while it has not run out each bump yields a coin
     *      and leaves the brick intact, and the first bump after it reached 0 yields the final
     *      coin and turns the brick into the used block $c4.  BrickCoinTimer is an interval
     *      timer: DecTimers decrements it only when IntervalTimerControl ($077f, reloaded with
     *      $14) expires, i.e. once every 21 frames (11 ticks = 231 frames max).  Frequent bumps
     *      therefore yield more coins; big Mario cannot break a coin brick.  1-1 has one such
     *      brick (col 94, row 7, $58); 1-2 has two (col 29 and col 73, row 6, $5d) sharing the
     *      same timer. ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    int cb1 = 94 * MAX_ROWS + 7;
    int cb_load = (g.cell[cb1] == CT_COIN_BRICK && g.grid[cb1] == 0x58 &&
                   g.brick_coin_flag == 0 && g.brick_coin_timer == 0);
    int s0 = g.score[0];
    bump_block_at(&g, 94, 7); /* first bump: sets flag and timer = $0b */
    int cb_first = (g.coins[0] == 1 && g.score[0] - s0 == 200 && g.cell[cb1] == CT_COIN_BRICK &&
                    g.grid[cb1] == 0x58 && g.brick_coin_flag == 1 && g.brick_coin_timer == 11);
    int t_after_first = g.brick_coin_timer;
    int cb_quick = 1;
    for (int k = 0; k < 3; k++) { /* three more bumps in quick succession */
        step(&g, in, 4);
        bump_block_at(&g, 94, 7);
        if (g.cell[cb1] != CT_COIN_BRICK || g.grid[cb1] != 0x58 || g.brick_coin_timer <= 0) cb_quick = 0;
    }
    int cb_quick_coins = g.coins[0];
    int t_after_quick = g.brick_coin_timer;
    g.p.x = 40.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 260); /* let all 11 interval ticks (11 * 21 = 231 frames) expire */
    int cb_expired = (g.brick_coin_timer == 0 && g.brick_coin_flag == 1 && g.cell[cb1] == CT_COIN_BRICK);
    bump_block_at(&g, 94, 7); /* timer is 0: last coin, brick becomes the used block */
    int cb_last = (g.coins[0] == cb_quick_coins + 1 && g.cell[cb1] == CT_USED &&
                   g.grid[cb1] == 0xC4 && g.score[0] - s0 == 5 * 200);
    bump_block_at(&g, 94, 7); /* used block: no further coin */
    int cb_empty = (g.coins[0] == cb_quick_coins + 1 && g.cell[cb1] == CT_USED && g.grid[cb1] == 0xC4);
    /* slow player: one bump, wait for the timer to expire, one more bump -> only 2 coins */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    bump_block_at(&g, 94, 7);
    g.p.x = 40.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 260);
    bump_block_at(&g, 94, 7);
    int cb_slow = (g.coins[0] == 2 && g.cell[cb1] == CT_USED && g.grid[cb1] == 0xC4 && g.brick_coin_timer == 0);
    /* 1-2: $5d bricks, big Mario cannot break them, both share BrickCoinTimer */
    start_game(&g, 2);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    int cb2a = 29 * MAX_ROWS + 6, cb2b = 73 * MAX_ROWS + 6;
    int cb12_load = (g.cell[cb2a] == CT_COIN_BRICK && g.grid[cb2a] == 0x5D &&
                     g.cell[cb2b] == CT_COIN_BRICK && g.grid[cb2b] == 0x5D &&
                     g.brick_coin_flag == 0 && g.brick_coin_timer == 0);
    g.p.power = 1; /* Super Mario */
    bump_block_at(&g, 29, 6);
    int cb12_a = (g.coins[0] == 1 && g.cell[cb2a] == CT_COIN_BRICK && g.grid[cb2a] == 0x5D &&
                  g.brick_coin_timer > 0 && g.brick_coin_flag == 1);
    step(&g, in, 3);
    bump_block_at(&g, 73, 6);
    int cb12_b = (g.coins[0] == 2 && g.cell[cb2b] == CT_COIN_BRICK && g.grid[cb2b] == 0x5D);
    g.p.x = 40.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 260);
    int cb12_exp = (g.brick_coin_timer == 0);
    bump_block_at(&g, 29, 6);
    int cb12_la = (g.coins[0] == 3 && g.cell[cb2a] == CT_USED && g.grid[cb2a] == 0xC4 && g.grid[cb2a] != 0);
    bump_block_at(&g, 73, 6);
    int cb12_lb = (g.coins[0] == 4 && g.cell[cb2b] == CT_USED && g.grid[cb2b] == 0xC4 && g.grid[cb2b] != 0);
    printf("TEST multi-coin 1-1: load=%d first=%d(t=%d) quick=%d(%d coins,t=%d) expired=%d last=%d empty=%d slow=%d\n",
           cb_load, cb_first, t_after_first, cb_quick, cb_quick_coins, t_after_quick, cb_expired, cb_last, cb_empty, cb_slow);
    printf("TEST multi-coin 1-2 big: load=%d a=%d b=%d expired=%d last_a=%d last_b=%d coins=%d\n",
           cb12_load, cb12_a, cb12_b, cb12_exp, cb12_la, cb12_lb, g.coins[0]);
    if (cb_load && cb_first && t_after_first == 11 && cb_quick && cb_quick_coins == 4 && t_after_quick > 0 &&
        cb_expired && cb_last && cb_empty && cb_slow && cb12_load && cb12_a && cb12_b && cb12_exp &&
        cb12_la && cb12_lb) pass++; else fail++;

    /* ---- multi-coin 1-2 page decode (real progression): use the first brick (col 29, page 1),
     *      let the timer expire (the flag stays set), then scroll the renderer onto page 4
     *      (cols 64..79) where the second BrickWithCoins object (col 73) is decoded.  In the
     *      original ProcessAreaData decodes objects page by page on the current page and
     *      BrickWithCoins clears BrickCoinTimerFlag, so the second brick must open a fresh
     *      $0b window (several coins, brick stays $5d) instead of turning into $c4 on bump 1. ---- */
    start_game(&g, 2);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.power = 1;
    bump_block_at(&g, 29, 6);
    g.p.x = 40.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 260);
    int cbpg_old = (g.brick_coin_timer == 0 && g.brick_coin_flag == 1 && g.cell[cb2b] == CT_COIN_BRICK);
    g.cam_x = 800.0f; /* right edge (1055) is in page 4 */
    g.p.x = 40.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    step(&g, in, 1);
    int cbpg_reset = (g.brick_coin_flag == 0 && g.coin_brick_page_cur == 4);
    int cbpg_c0 = g.coins[0];
    bump_block_at(&g, 73, 6);
    int cbpg_first = (g.coins[0] == cbpg_c0 + 1 && g.brick_coin_timer == 11 && g.brick_coin_flag == 1 &&
                      g.cell[cb2b] == CT_COIN_BRICK && g.grid[cb2b] == 0x5D);
    int cbpg_more = 1;
    for (int k = 0; k < 3; k++) {
        step(&g, in, 4);
        bump_block_at(&g, 73, 6);
        if (g.cell[cb2b] != CT_COIN_BRICK || g.grid[cb2b] != 0x5D || g.coins[0] != cbpg_c0 + 2 + k)
            cbpg_more = 0;
    }
    printf("TEST multi-coin 1-2 page reset: old=%d reset=%d first=%d(t=%d) more=%d coins=%d\n",
           cbpg_old, cbpg_reset, cbpg_first, g.brick_coin_timer, cbpg_more, g.coins[0]);
    if (cbpg_old && cbpg_reset && cbpg_first && cbpg_more) pass++; else fail++; 

    /* ---- powerup spawn + collect test (block col 21 row 7 is a power-up ? block in 1-1) ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 21 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    in.a = true; step(&g, in, 16); in.a = false; step(&g, in, 80);
    int items = 0; for (int i = 0; i < MAX_ITEMS; i++) if (g.items[i].active) items++;
    printf("TEST powerup_block: blocks=%d cell=%d items=%d first=(%d,%.0f,%.0f)\n", g.stat_blocks_hit, g.cell[21*13+7], items,
           g.items[0].kind, g.items[0].x, g.items[0].y);
    if (items >= 1) pass++; else fail++;
    /* put player onto the item to collect it */
    if (items) { g.p.x = g.items[0].x; g.p.y = g.items[0].y - 4; step(&g, in, 3); }
    printf("TEST collect: power=%d score=%d\n", g.p.power, g.score[0]);
    if (g.p.power >= 1) pass++; else fail++;

    /* ---- stomp test ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.p.x = 300; g.cam_x = 140; step(&g, in, 2);
    Enemy *en = NULL;
    for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_GOOMBA) { en = &g.enemies[i]; break; }
    if (en) {
        g.p.x = en->x + 1.0f; g.p.y = en->y - 18.0f; g.p.vy = 3.0f; g.p.on_ground = 0;
        step(&g, in, 5);
        printf("TEST stomp: enemy_state=%d active=%d kills=%d score=%d\n", en->state, en->active, g.stat_enemies_killed, g.score[0]);
        if (g.stat_enemies_killed >= 1) pass++; else fail++;
    } else { printf("TEST stomp: no goomba spawned\n"); fail++; }

    /* ---- hurt/death test ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.p.x = 300; g.cam_x = 140; step(&g, in, 2);
    en = NULL;
    for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_GOOMBA) { en = &g.enemies[i]; break; }
    if (en) {
        g.p.x = en->x - 4.0f; g.p.y = en->y + 4.0f; g.p.vy = 0; g.p.on_ground = 1; g.p.invuln = 0;
        step(&g, in, 2);
        printf("TEST hurt: mode=%d dead=%d lives=%d\n", g.mode, g.p.dead, g.lives[0]);
        if (g.mode == GM_DEAD) pass++; else fail++;
    } else fail++;

    /* ---- flagpole: the solid base block $61 stops both small and big Mario walking on the
     *      ground (their lower side probe Y+24 lies in row 10 = $61), so the flag cannot be
     *      grabbed from the ground: the player must jump.  Once Player_Y_Position <= 167 the
     *      lower probe reaches the shaft $25 in row 9, and HandleClimbing accepts it when the
     *      original X low nibble (X = p.x - 2) is 6..9: here X = 3158..3161 -> p.x 3160..3163
     *      (right probe X+13 in column 198), and PutPlayerOnVine then places him at
     *      p.x = flag_x - 5 (original X = 3161).  After the jump grab the level finishes as
     *      usual (ending -> World 1-2). ---- */
    {
        int both_ok = 1;
        for (int big = 0; big < 2; big++) {
            start_game(&g, 1);
            memset(&in, 0, sizeof(in));
            g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
            g.time_left = 300; g.timer_ticks = 0;
            g.p.power = big; g.p.crouch = 0;
            g.p.x = g.flag_x - 24.0f; g.cam_x = 2750.0f;
            g.p.y = big ? 178.0f : 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.state = 0;
            in.right = true;
            for (int f = 0; f < 240; f++) game_tick(&g, in);
            float stop_x = g.p.x; int stop_phase = g.flag_phase;
            int stop_ok = (g.flag_phase == 0 && fabsf(g.p.x - (g.flag_x - 12.0f)) < 0.01f &&
                           g.p.on_ground && g.world == 1 && g.level == 1 && g.mode == GM_PLAY);
            /* jump holding Right: grab on the way up, once the box top Y_Position <= 167 */
            int hold = 0, grab_f = -1, grab_y = 0;
            float grab_post_x = 0.0f;
            for (int f = 0; f < 120 && g.flag_phase == 0; f++) {
                GameInput ji; memset(&ji, 0, sizeof(ji));
                ji.right = true; ji.b = true;
                if (hold > 0) { ji.a = true; hold--; } else { hold = 25; ji.a = true; }
                game_tick(&g, ji);
                if (g.flag_phase > 0) {
                    grab_f = f; grab_y = (int)floorf(g.p.y); grab_post_x = g.p.x;
                }
            }
            /* PutPlayerOnVine stores original X = col*16 - 7 (port p.x = flag_x - 5, X mod 16 = 9) */
            int grab_ok = (g.flag_phase == 1 && grab_f >= 0 &&
                           fabsf(grab_post_x - (g.flag_x - 5.0f)) < 0.01f &&
                           grab_y <= (big ? 169 : 183));
            memset(&in, 0, sizeof(in));
            for (int f = 0; f < 1200 && !(g.world == 1 && g.level == 2); f++) game_tick(&g, in);
            int finish_ok = (g.world == 1 && g.level == 2);
            printf("TEST flag %s: stopped=%d (x=%.0f phase=%d) jump_grab=%d f=%d y=%d grab_x=%.0f finish=%d now=%d-%d\n",
                   big ? "big" : "small", stop_ok, stop_x, stop_phase, grab_f >= 0, grab_f, grab_y,
                   grab_post_x, finish_ok, g.world, g.level);
            if (!(stop_ok && grab_ok && finish_ok)) both_ok = 0;
        }
        /* HandleClimbing's thinner-pole rule: the original X low nibble (X = p.x - 2) must be
         * 6..9.  Hovering in mid-air with vx = 0 keeps the X nibble fixed while the side probes
         * sweep the pole column: nibble 4 never grabs, nibble 6 grabs at once. */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2750.0f; g.time_left = 300; g.timer_ticks = 0;
        g.p.x = g.flag_x - 10.0f; g.p.y = 80.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.p.state = 0;
        step(&g, in, 90);
        int bad_nib_ok = (g.flag_phase == 0 && fabsf(g.p.x - (g.flag_x - 10.0f)) < 0.01f);
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2750.0f; g.time_left = 300; g.timer_ticks = 0;
        g.p.x = g.flag_x - 8.0f; g.p.y = 80.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.p.state = 0;
        step(&g, in, 1);
        int good_nib_ok = (g.flag_phase == 1 && fabsf(g.p.x - (g.flag_x - 5.0f)) < 0.01f);
        printf("TEST flag nibble: bad(nibble 4) no_grab=%d good(nibble 6) grabbed=%d\n", bad_nib_ok, good_nib_ok);
        if (!(bad_nib_ok && good_nib_ok)) both_ok = 0;
        if (both_ok) pass++; else fail++;
    }

    /* ---- 1-4 start: PlayerStarting_Y_Pos[3] = $50 -> feet 112 on the upper-left ledge,
     *      scroll lock object col 149 -> cam_max = (149-22)*16 = 2032 ---- */
    game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
    {
        int start_ok = (fabsf(g.p.x - 40.0f) < 0.01f && fabsf(g.p.y - 96.0f) < 0.01f &&
                        g.p.on_ground && fabsf(g.p.y + 16.0f - 112.0f) < 0.01f &&
                        g.world == 1 && g.level == 4 && g.mode == GM_PLAY &&
                        fabsf(g.cam_max_x - 2032.0f) < 0.01f);
        printf("TEST 1-4 start: x=%.0f y=%.0f feet=%.0f ground=%d cam_max=%.0f ok=%d\n",
               g.p.x, g.p.y, g.p.y + 16.0f, g.p.on_ground, g.cam_max_x, start_ok);
        if (start_ok) pass++; else fail++;
    }

    /* ---- 1-4 firebars (ProcFirebar / FirebarSpin / GetFirebarPosition / FirebarCollision) ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        /* cam 200: right edge + 48 = 504 reaches the first firebar (480,160,id $1d) only */
        hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in);
        Enemy *fb = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && game_is_firebar(g.enemies[i].type)) fb = &g.enemies[i];
        int center_ok = (fb && fb->type == EN_FIREBAR && fabsf(fb->x - 484.0f) < 0.01f && fabsf(fb->y - 164.0f) < 0.01f &&
                         fb->fb_speed == 0x28 && fb->fb_dir == 0x10 && fb->fb_long == 0);
        int spin_ok = 0, geo_ok = 0, hit_ok = 0, hit_first = -1, hit_last = -1;
        if (center_ok) {
            /* on screen (cam 300 -> firebar at x=184): CCW speed $28.  After 4 frames the
               state is $1f:$60, after 8 more $1e:$20 (original FCEUX trace) */
            fb->fb_high = 0; fb->fb_low = 0;
            for (int k = 0; k < 4; k++) { hover_cam(&g, 300.0f, 360.0f); game_tick(&g, in); }
            int h4 = fb->fb_high, l4 = fb->fb_low;
            for (int k = 0; k < 8; k++) { hover_cam(&g, 300.0f, 360.0f); game_tick(&g, in); }
            spin_ok = (h4 == 31 && l4 == 96 && fb->fb_high == 30 && fb->fb_low == 32);
            /* GetFirebarPosition at spin $0b:$b0 = original OAM at FCEUX f=350 */
            fb->fb_high = 0x0b;
            static const int GX[5] = { 6, 13, 19, 26, 33 };
            static const int GY[5] = { 4, 9, 13, 18, 22 };
            geo_ok = (game_firebar_balls(fb) == 5);
            for (int k = 0; k < 5 && geo_ok; k++) {
                int dx = 0, dy = 0; game_firebar_ball(fb, k, &dx, &dy);
                if (dx != GX[k] || dy != GY[k]) geo_ok = 0;
            }
            /* collision at a fixed spin state 0 (balls straight up: ball 1 at (484,156)),
               speed 0.  Big Mario with box top 132 (p.y = 134) probes Y 144 and 156.
               FCEUX calibration: original X 473..487 hit -> port p.x 475..489. */
            fb->fb_speed = 0; fb->fb_dir = 0; fb->fb_high = 0; fb->fb_low = 0;
            for (int xi = 473; xi <= 491; xi++) {
                g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.star_timer = 0; g.p.dead = 0;
                g.p.x = (float)xi; g.p.y = 134.0f; g.p.vx = 0; g.p.vy = 0.0f; g.p.on_ground = 0;
                g.cam_x = 300.0f; fb->fb_high = 0; fb->fb_low = 0;
                game_tick(&g, in);
                if (g.p.invuln > 0 || g.p.power == 0) { if (hit_first < 0) hit_first = xi; hit_last = xi; }
            }
            hit_ok = (hit_first == 475 && hit_last == 489);
            /* big standing probes Y_Position+0/+12/+24: spin state 1, box top 134
               (p.y=136), probe x 496 (+2) -> ball 4 at (490,133) is 6 px right and 1 px
               above; probes +12/+24 (146/158) miss every ball (original FCEUX +0 rule) */
            GameInput zin; memset(&zin, 0, sizeof(zin));
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.star_timer = 0; g.p.dead = 0;
            g.p.x = 494.0f; g.p.y = 136.0f; g.p.vx = 0; g.p.vy = 0.0f; g.p.on_ground = 0;
            g.p.land_jump = 0; g.p.jump_hold = 0;
            g.cam_x = 300.0f; fb->fb_high = 1; fb->fb_low = 0; fb->fb_speed = 0; fb->fb_dir = 0;
            game_tick(&g, zin);
            hit_ok = hit_ok && (g.p.invuln > 0 || g.p.power == 0);
        }
        printf("TEST 1-4 firebars: centre=(%.0f,%.0f) spd=%02x dir=%02x center=%d spin=%d geo=%d hit=[%d..%d] ok=%d\n",
               fb ? fb->x : -1.0f, fb ? fb->y : -1.0f, fb ? fb->fb_speed : 0, fb ? fb->fb_dir : 0,
               center_ok, spin_ok, geo_ok, hit_first, hit_last, hit_ok);
        if (center_ok && spin_ok && geo_ok && hit_ok) pass++; else fail++;
    }

    /* ---- 1-4 horizontal platform (id 40 at 2208,96): stream spawn, 32 px wide castle platform,
     *      screen Y 96, same 224-frame XMovingPlatform cycle as 1-3 ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        while ((g.tick & 3) != 1) { hover_cam(&g, 1000.0f, 1060.0f); game_tick(&g, in); }
        hover_cam(&g, 1910.0f, 1970.0f); game_tick(&g, in); /* cam_r = 2214 > 2208 */
        Platform *pp = NULL;
        for (int i = 0; i < 8; i++) if (g.platforms[i].active) { pp = &g.platforms[i]; break; }
        int psp_ok = (pp && pp->mode == 1 && pp->kind == EN_PLATFORM && fabsf(pp->x - 2208.0f) < 0.01f &&
                      fabsf(pp->y - 96.0f) < 0.01f && pp->w == 32);
        int pseq_ok = psp_ok;
        if (psp_ok) {
            float x1 = 0, x57 = 0, x113 = 0, x129 = 0, x233 = 0, x249 = 0;
            for (int k = 1; k <= 249; k++) {
                hover_cam(&g, 1910.0f, 1970.0f); game_tick(&g, in);
                if (k == 1) x1 = pp->x; if (k == 57) x57 = pp->x; if (k == 113) x113 = pp->x;
                if (k == 129) x129 = pp->x; if (k == 233) x233 = pp->x; if (k == 249) x249 = pp->x;
            }
            pseq_ok = (fabsf(x1 - 2208.0f) < 0.01f && fabsf(x57 - 2181.0f) < 0.01f && fabsf(x113 - 2155.0f) < 0.01f &&
                       fabsf(x129 - 2156.0f) < 0.01f && fabsf(x233 - 2208.0f) < 0.01f && fabsf(x249 - 2207.0f) < 0.01f);
        }
        printf("TEST 1-4 platform: spawn=(%.0f,%.0f) mode=%d w=%d ok=%d/%d\n",
               pp ? pp->x : -1.0f, pp ? pp->y : -1.0f, pp ? pp->mode : -1, pp ? pp->w : -1, psp_ok, pseq_ok);
        if (psp_ok && pseq_ok) pass++; else fail++;
    }

    /* ---- 1-4 Bowser: spawn/control/flame, fireball defeat, axe with Bowser already defeated
     *      (instant page scroll), Toad + messages, GM_VICTORY ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        hover_cam(&g, 2032.0f, 2082.0f);
        for (int k = 0; k < 24; k++) { hover_cam(&g, 2032.0f, 2082.0f); game_tick(&g, in); }
        Enemy *bow = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER) bow = &g.enemies[i];
        int bow_ok = (bow && bow->state == 0 && bow->hit_points == 5 && bow->bow_speed == 2 &&
                      fabsf(bow->base_x - 2160.0f) < 0.01f && bow->y >= 88.0f && bow->y <= 140.0f);
        printf("TEST 1-4 Bowser: active=%d x=%.0f y=%.0f hp=%d fire=%d ok=%d\n",
               bow != NULL, bow ? bow->x : 0.0f, bow ? bow->y : 0.0f, bow ? bow->hit_points : 0,
               bow ? bow->bow_fire : 0, bow_ok);
        if (bow_ok) pass++; else fail++;
        int flame_ok = 0;
        if (bow_ok) {
            /* force two mouth events: open (no flame), then close -> flame from the mouth */
            hover_cam(&g, 2032.0f, 2082.0f); bow->bow_fire = 1; game_tick(&g, in); game_tick(&g, in);
            hover_cam(&g, 2032.0f, 2082.0f); bow->bow_fire = 1; game_tick(&g, in); game_tick(&g, in);
            Enemy *fl = NULL;
            for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER_FIRE) fl = &g.enemies[i];
            if (fl) {
                float f0x = fl->x, f0y = fl->y;
                int spawn_ok = (fl->w == 24 && fl->h == 8 && fabsf(f0x - (bow->x - 14.0f)) < 2.5f &&
                                fabsf(f0y - (bow->y + 8.0f)) < 2.5f &&
                                (fabsf(fl->base_y - 112.0f) < 0.01f || fabsf(fl->base_y - 128.0f) < 0.01f || fabsf(fl->base_y - 144.0f) < 0.01f));
                for (int k = 0; k < 10; k++) { hover_cam(&g, 2032.0f, 2082.0f); game_tick(&g, in); }
                float dx = f0x - fl->x;
                flame_ok = (spawn_ok && fl->active && dx >= 10.0f && dx <= 15.0f);
            }
        }
        printf("TEST 1-4 Bowser flame: spawned from mouth, 24x8, left 1+1/4 px/frame ok=%d\n", flame_ok);
        if (flame_ok) pass++; else fail++;
        int fire_defeat_ok = 0;
        if (bow_ok) {
            int score0 = g.score[0], kills0 = g.stat_enemies_killed;
            for (int n = 0; n < 5 && bow->state == 0; n++) {
                hover_cam(&g, 2032.0f, 2082.0f);
                bow->x = bow->base_x; /* keep him inside reach of the test fireball */
                memset(&g.fireballs[0], 0, sizeof(g.fireballs[0]));
                g.fireballs[0].active = true; g.fireballs[0].x = bow->x + 4.0f; g.fireballs[0].y = bow->y + 6.0f;
                g.fireballs[0].vx = 0.0f; g.fireballs[0].vy = 0.0f; g.fireballs[0].timer = 200;
                game_tick(&g, in);
            }
            fire_defeat_ok = (bow->state == 2 && bow->upside == 1 && bow->hit_points == 0 &&
                              g.score[0] == score0 + 5000 && g.stat_enemies_killed == kills0 + 1);
            /* axe with Bowser already defeated: BridgeCollapse ends at once (SetM2): next frame
               is already the page scroll (phase 2 / task 2), no bridge collapse needed */
            int score1 = g.score[0];
            g.p.power = 0; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.dead = 0; g.p.star_timer = 300;
            g.p.x = 2258.0f; g.p.y = 120.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.cam_x = 2032.0f;
            game_tick(&g, in);
            int axe1 = (g.victory_phase == 1 && g.axe_taken && g.score[0] == score1);
            game_tick(&g, in);
            int quick = (g.victory_phase == 2 && g.cam_max_x >= 2304.0f);
            int time0 = g.time_left;
            int guard = 0;
            for (; guard < 900 && g.victory_phase == 2; guard++) game_tick(&g, in);
            int p3 = (g.victory_phase == 3 && fabsf(g.cam_x - 2304.0f) < 0.01f && g.p.y + 16.0f >= 207.9f && g.p.y + 16.0f <= 208.1f);
            int scene_ok = 0;
            for (; guard < 1600 && g.victory_phase == 3; guard++) {
                if (g.has_toad && g.time_left == time0 && g.score[0] == score1 &&
                    fabsf(g.toad_x - 2448.0f) < 0.01f && fabsf(g.toad_y - 184.0f) < 0.01f)
                    scene_ok = 1;
                game_tick(&g, in);
            }
            int end_ok = (scene_ok && g.mode == GM_INTRO && g.world == 2 && g.level == 1 &&
                          g.level_index == 4 && g.lvl && g.lvl->grid_off == LEVELS[4].grid_off &&
                          g.time_left == 400 && g.score[0] == score1 && g.cam_x == 0.0f &&
                          !g.has_toad && g.victory_phase == 0 && g.p.power == 0 &&
                          fabsf(g.p.x - 40.0f) < 0.01f);
            printf("TEST 1-4 Bowser fireballs+end: defeat=%d hp=%d axe=%d quick=%d p3=%d (cam=%.0f x=%.0f) toad=%d next=%d-%d time=%d ok=%d\n",
                   fire_defeat_ok, bow->hit_points, axe1, quick, p3, g.cam_x, g.p.x, scene_ok, g.world, g.level, g.time_left,
                   fire_defeat_ok && axe1 && quick && p3 && end_ok);
            if (fire_defeat_ok && axe1 && quick && p3 && end_ok) pass++; else fail++;
        } else { printf("TEST 1-4 Bowser fireballs+end: no Bowser!\n"); fail++; }
    }

    /* ---- 1-4 axe with live Bowser: bridge collapse right-to-left, Bowser falls upright,
     *      then page scroll to Toad and victory ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        hover_cam(&g, 2032.0f, 2082.0f);
        for (int k = 0; k < 24; k++) { hover_cam(&g, 2032.0f, 2082.0f); game_tick(&g, in); }
        Enemy *bow = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER) bow = &g.enemies[i];
        int bridge_intact = (bow != NULL);
        for (int c = 128; c <= 140 && bridge_intact; c++)
            if (g.cell[cell_ix(c, 8)] != CT_BRIDGE) bridge_intact = 0;
        g.p.power = 0; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.dead = 0; g.p.star_timer = 300;
        g.p.x = 2258.0f; g.p.y = 120.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.cam_x = 2032.0f;
        game_tick(&g, in);
        int axe_ok = (g.victory_phase == 1 && g.axe_taken && g.score[0] == 0 && g.collapse_step == 0);
        int right_first = 0, mid_ok = 0, guard = 0;
        for (; guard < 200 && g.victory_phase == 1 && g.collapse_step < 15; guard++) {
            game_tick(&g, in);
            if (g.collapse_step == 3) right_first = (g.cell[cell_ix(140, 8)] != CT_BRIDGE && g.cell[cell_ix(139, 8)] == CT_BRIDGE);
            if (g.collapse_step == 9) mid_ok = (g.cell[cell_ix(134, 8)] != CT_BRIDGE && g.cell[cell_ix(133, 8)] == CT_BRIDGE);
        }
        int fall_upright = (bow && bow->state == 2 && !bow->upside);
        int phase2 = 0, all_clear = 1;
        if (fall_upright) {
            for (int k = 0; k < 160 && g.victory_phase == 1; k++) game_tick(&g, in);
            phase2 = (g.victory_phase == 2 && bow->y >= 224.0f);
            for (int c = 128; c <= 140; c++)
                if (g.cell[cell_ix(c, 8)] != CT_EMPTY || g.grid[cell_ix(c, 8)] != 0) all_clear = 0;
        }
        int enemies_cleared = 1;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active) enemies_cleared = 0;
        int time0 = g.time_left, score0 = g.score[0];
        int scene_ok = 0, end_guard = 0;
        for (; end_guard < 1600 && g.mode == GM_PLAY; end_guard++) {
            if (g.victory_phase == 3 && g.has_toad && g.time_left == time0 && g.score[0] == score0)
                scene_ok = 1;
            game_tick(&g, in);
        }
        int end_ok = (scene_ok && g.mode == GM_INTRO && g.world == 2 && g.level == 1 &&
                      g.level_index == 4 && g.lvl && g.lvl->grid_off == LEVELS[4].grid_off &&
                      fabsf(g.cam_x - 0.0f) < 0.01f && g.time_left == 400 && g.timer_ticks == 0 &&
                      g.score[0] == score0 && !g.has_toad && g.victory_phase == 0 &&
                      g.mode_timer == 110 && fabsf(g.p.x - 40.0f) < 0.01f);
        printf("TEST 1-4 axe: intact=%d axe=%d right_first=%d mid=%d all_clear=%d bow_fall_upright=%d phase2=%d cleared=%d toad=%d next=%d-%d end=%d ok=%d\n",
               bridge_intact, axe_ok, right_first, mid_ok, all_clear, fall_upright, phase2, enemies_cleared,
               scene_ok, g.world, g.level, end_ok,
               bridge_intact && axe_ok && right_first && mid_ok && all_clear && fall_upright && phase2 && enemies_cleared && end_ok);
        if (bridge_intact && axe_ok && right_first && mid_ok && all_clear && fall_upright && phase2 && enemies_cleared && end_ok) pass++; else fail++;
    }

    /* ---- 1-4 passability: scripted bot from the start screen through the Toad message scene
     *      into the World 2-1 card (runs right with B, hops over walls/gaps/obstacles; star
     *      power only prevents enemy damage, pits are still lethal) ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        int jump_t = 0, stall = 0, f = 0; float last_x = 0.0f, maxx = 0.0f;
        int phase3_seen = 0, scene_ok = 0;
        int pre_flame_seen = 0, pre_flame_sfx = 0, pre_flame_shape = 0, bow_seen = 0;
        float pre_flame_cam = 0.0f, pre_flame_x = 0.0f, pre_flame_y = 0.0f, bow_cam = 0.0f;
        int pre_flame_timer = 0, pre_flame_ctrl = 0;
        float end_x = 0.0f, end_cam = 0.0f; int end_time = 0, end_score = 0;
        for (f = 1; f <= 4500 && g.mode != GM_INTRO; f++) {
            memset(&in, 0, sizeof(in));
            int sfx_before = g.sfx_count;
            if (g.victory_phase >= 2) {
                g.p.star_timer = 250;
                if (g.victory_phase == 3) {
                    if (!phase3_seen) {
                        phase3_seen = 1; end_x = g.p.x; end_cam = g.cam_x; end_time = g.time_left; end_score = g.score[0];
                    }
                    if (g.has_toad && g.time_left == end_time && g.score[0] == end_score &&
                        fabsf(g.toad_x - 2448.0f) < 0.01f && fabsf(g.toad_y - 184.0f) < 0.01f)
                        scene_ok = 1;
                }
                game_tick(&g, in);
                continue;
            }
            if (g.victory_phase == 0) {
                float feet = g.p.y + 16.0f; /* small Mario during the whole bot run */
                bool gap = false;
                if (g.p.on_ground) {
                    float fx1 = g.p.x + 12.0f, fx2 = g.p.x + 20.0f;
                    int c1 = (int)(fx1 / TS), c2 = (int)(fx2 / TS), r = (int)((feet + 4.0f - HUD_H) / TS);
                    if (!game_cell_solid(&g, c1, r) && !game_cell_solid(&g, c2, r)) gap = true;
                    int cw = (int)((g.p.x + 18.0f) / TS), rw = (int)((g.p.y + 6.0f - HUD_H) / TS);
                    if (game_cell_solid(&g, cw, rw)) gap = true;
                }
                if ((int)g.p.x <= (int)last_x) stall++; else stall = 0;
                last_x = g.p.x;
                if (g.p.x > maxx) maxx = g.p.x;
                bool boss = (g.p.x > 2040.0f && g.p.x < 2290.0f);
                in.right = true; in.b = true;
                if (jump_t > 0) { in.a = true; jump_t--; }
                else if (gap || stall > 6 || (boss && g.p.on_ground && g.p.x > 2190.0f)) { jump_t = 22; in.a = true; }
                if (g.p.x > 2246.0f && g.p.x < 2275.0f && g.p.on_ground) { jump_t = 22; in.a = true; }
            }
            g.p.star_timer = 250;
            game_tick(&g, in);
            /* The $15 enemy-stream frenzy record of 1-4 (x=1664) runs InitEnemyFrenzy ->
             * InitBowserFlame when the loading boundary reaches it: long before Bowser
             * (x=2160) and the bridge, a flame enters 32 px beyond the right screen edge
             * with Sfx_BowserFlame, and the shared BowserFlameTimerCtrl advances to 1. */
            if (g.victory_phase == 0) {
                Enemy *bow = NULL, *flame = NULL;
                for (int i = 0; i < MAX_ENEMIES; i++) {
                    Enemy *e = &g.enemies[i];
                    if (!e->active) continue;
                    if (e->type == EN_BOWSER) bow = e;
                    if (e->type == EN_BOWSER_FIRE && !flame) flame = e;
                }
                if (bow && !bow_seen) { bow_seen = 1; bow_cam = g.cam_x; }
                if (flame && !bow && !pre_flame_seen) {
                    pre_flame_seen = 1;
                    pre_flame_cam = g.cam_x; pre_flame_x = flame->x; pre_flame_y = flame->y;
                    pre_flame_timer = g.frenzy_timer; pre_flame_ctrl = g.bowser_flame_ctrl;
                    if (g.sfx_count > sfx_before && g.last_sfx == SND_BOWSER_FIRE) pre_flame_sfx = 1;
                    float edge_x = floorf(g.cam_x) + 255.0f + 32.0f;
                    if (flame->x >= edge_x - 8.0f && flame->x <= edge_x + 1.0f &&
                        (flame->y == 112.0f || flame->y == 128.0f || flame->y == 144.0f))
                        pre_flame_shape = 1;
                }
            }
        }
        int bot_ok = (g.mode == GM_INTRO && g.world == 2 && g.level == 1 && g.level_index == 4 &&
                      g.lvl && g.lvl->grid_off == LEVELS[4].grid_off && phase3_seen && scene_ok &&
                      end_cam == 2304.0f && end_time > 0 && end_x >= 2405.0f && maxx >= 2200.0f &&
                      g.time_left == 400 && g.score[0] == end_score && g.p.power == 0 &&
                      fabsf(g.p.x - 40.0f) < 0.01f && g.cam_x == 0.0f && g.mode_timer == 110);
        int pre_ok = (pre_flame_seen && pre_flame_sfx && pre_flame_shape &&
                      pre_flame_cam >= 1355.0f && pre_flame_cam < 1400.0f &&
                      pre_flame_timer == 0xdf && pre_flame_ctrl == 1 &&
                      bow_seen && bow_cam > pre_flame_cam + 300.0f);
        printf("TEST 1-4 bot: frames=%d max_x=%.0f end_x=%.0f end_cam=%.0f end_time=%d scene=%d next=%d-%d mode=%d time=%d score=%d lives=%d\n",
               f, maxx, end_x, end_cam, end_time, scene_ok, g.world, g.level, g.mode, g.time_left, g.score[0], g.lives[0]);
        printf("  pre-Bowser flame: seen=%d cam=%.0f x=%.0f y=%.0f sfx=%d shape=%d timer=%d ctrl=%d bow_cam=%.0f ok=%d\n",
               pre_flame_seen, pre_flame_cam, pre_flame_x, pre_flame_y, pre_flame_sfx, pre_flame_shape,
               pre_flame_timer, pre_flame_ctrl, bow_cam, pre_ok);
        printf("  bot_ok=%d pre_ok=%d\n", bot_ok, pre_ok);
        if (bot_ok && pre_ok) pass++; else fail++;
    }

    /* ---- 1-4 frenzy flame in SecondaryHardMode (--hard): InitBowserFlame sets
     *      FrenzyEnemyTimer = FlameTimerData[0] + $20 - $10 = $cf, advances the shared
     *      BowserFlameTimerCtrl to 1 and ProcBowserFlame moves with force $60/256. ---- */
    {
        Enemy *fl = NULL;
        game_init(&g); g.hard_mode = 1; game_start(&g, 0, 1, 4);
        memset(&in, 0, sizeof(in)); step(&g, in, 125);
        filter_spawns(&g, EN_FRENZY_FLAME, EN_FRENZY_FLAME);
        hover_cam(&g, 1361.0f, 1420.0f);
        int sfx_before = g.sfx_count;
        game_tick(&g, in);
        for (int i = 0; i < MAX_ENEMIES; i++)
            if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER_FIRE) fl = &g.enemies[i];
        int hard_ok = (fl != NULL);
        float x1 = 0.0f, x2 = 0.0f, x3 = 0.0f; int a1 = 0, a2 = 0, a3 = 0, t0 = 0, t1 = 0, t2 = 0;
        if (hard_ok) {
            x1 = fl->x; a1 = fl->anim; t0 = g.frenzy_timer;
            hover_cam(&g, 1361.0f, 1420.0f); game_tick(&g, in); x2 = fl->x; a2 = fl->anim; t1 = g.frenzy_timer;
            hover_cam(&g, 1361.0f, 1420.0f); game_tick(&g, in); x3 = fl->x; a3 = fl->anim; t2 = g.frenzy_timer;
        }
        int hard_flame_ok = hard_ok && g.last_sfx == SND_BOWSER_FIRE && g.sfx_count == sfx_before + 1 &&
                            (fl->y == 112.0f || fl->y == 128.0f || fl->y == 144.0f) &&
                            a1 == 0xA0 && a2 == 0x40 && a3 == 0xE0 &&
                            fabsf((x1 - x2) - 1.0f) < 0.01f && fabsf((x2 - x3) - 2.0f) < 0.01f;
        int hard_timer_ok = hard_ok && t0 == 0xcf && t1 == 0xce && t2 == 0xcd && g.bowser_flame_ctrl == 1;
        printf("TEST 1-4 hard pre-flame: fl=%d x=%.0f/%.0f/%.0f anim=%02x/%02x/%02x timer=%d/%d/%d ctrl=%d sfx=%d ok=%d\n",
               fl != NULL, x1, x2, x3, a1, a2, a3, t0, t1, t2, g.bowser_flame_ctrl,
               g.sfx_count - sfx_before, hard_flame_ok && hard_timer_ok);
        if (hard_flame_ok && hard_timer_ok) pass++; else fail++;
    }

    /* ---- 1-4 -> World 2-1 regression (original PlayerEndWorld, 1231): after the Toad message
     *      scene (phase 3, 380 frames: at frame 379 the scene is still on screen) the next world
     *      loads at once with the WORLD 2-1 card (GM_INTRO, 110 frames), keeping score, coins,
     *      lives and Fiery power; 2-1 then starts playable with timer 400, x=40 and ground
     *      music.  No COURSE CLEAR screen and no Start press. ---- */
    {
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        hover_cam(&g, 2032.0f, 2082.0f);
        for (int k = 0; k < 24; k++) { hover_cam(&g, 2032.0f, 2082.0f); game_tick(&g, in); }
        g.score[0] = 12340; g.top_score = 12340;
        g.coins[0] = 17;
        g.lives[0] = 5; g.lives[1] = 3;
        g.p.power = 2; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.dead = 0; g.p.star_timer = 300;
        g.p.x = 2258.0f; g.p.y = 136.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 0;
        g.cam_x = 2032.0f;
        game_tick(&g, in);
        int axe_ok = (g.victory_phase == 1 && g.axe_taken && g.p.power == 2);
        int time0 = g.time_left;
        int guard = 0;
        for (; guard < 300 && g.victory_phase == 1; guard++) game_tick(&g, in);
        for (; guard < 1200 && g.victory_phase == 2; guard++) game_tick(&g, in);
        int p3_start = (g.victory_phase == 3 && g.victory_timer == 0 && g.mode == GM_PLAY);
        int scene_ok = (g.has_toad && fabsf(g.toad_x - 2448.0f) < 0.01f && fabsf(g.toad_y - 184.0f) < 0.01f &&
                        g.time_left == time0 && g.p.power == 2);
        for (int k = 0; k < 379 && g.victory_phase == 3; k++) game_tick(&g, in);
        int t379 = g.victory_timer;
        int at379 = (g.mode == GM_PLAY && g.victory_phase == 3 && t379 == 379 &&
                     g.world == 1 && g.level == 4 && g.time_left == time0 && g.p.power == 2);
        game_tick(&g, in); /* frame 380: PlayerEndWorld loads World 2-1 */
        int card_ok = (g.mode == GM_INTRO && g.mode_timer == 110 && g.world == 2 && g.level == 1 &&
                       g.level_index == 4 && g.time_left == 400 && g.timer_ticks == 0 &&
                       g.score[0] == 12340 && g.coins[0] == 17 && g.lives[0] == 5 && g.lives[1] == 3 &&
                       g.cur_player == 0 && g.num_players == 1 && g.p.power == 2 && !g.has_toad &&
                       g.victory_phase == 0 && g.cam_x == 0.0f &&
                       fabsf(g.p.x - 40.0f) < 0.01f && fabsf(g.p.y + 30.0f - 208.0f) < 0.01f &&
                       g.p.on_ground == 1 && g.p.facing == 1 && g.lvl && g.lvl->grid_off == LEVELS[4].grid_off);
        step(&g, in, 109);
        int card_end = (g.mode == GM_INTRO && g.mode_timer == 1 && g.world == 2 && g.level == 1);
        game_tick(&g, in);
        int play_ok = (g.mode == GM_PLAY && g.world == 2 && g.level == 1 && g.lvl &&
                       g.lvl->grid_off == LEVELS[4].grid_off && g.time_left == 400 &&
                       g.p.power == 2 && game_music_track(&g) == MUSIC_GROUND && g.score[0] == 12340);
        float x0 = g.p.x;
        in.right = true; step(&g, in, 30); in.right = false;
        int move_ok = (g.mode == GM_PLAY && g.p.x > x0 + 4.0f && g.world == 2 && g.level == 1 && g.p.power == 2);
        printf("TEST 1-4 -> 2-1: axe=%d p3=%d scene=%d at379=%d(t=%d) card=%d end=%d play=%d move=%d x=%.0f ok=%d\n",
               axe_ok, p3_start, scene_ok, at379, t379, card_ok, card_end, play_ok, move_ok, g.p.x,
               axe_ok && p3_start && scene_ok && at379 && card_ok && card_end && play_ok && move_ok);
        if (axe_ok && p3_start && scene_ok && at379 && card_ok && card_end && play_ok && move_ok) pass++; else fail++;
    }

    /* ---- 8-4 ending (VictoryMode, PrintVictoryMessages world-8 branch + PlayerEndWorld
     *      1231/1247): the object $35 is Princess Peach in world 8 instead of the mushroom
     *      retainer (EnemyGfxHandler/CheckToAnimateEnemy: row $9c and world-number check;
     *      render.c).  Messages: THANK YOU ... (frame 0), YOUR QUEST IS OVER. (192), WE
     *      PRESENT YOU A NEW QUEST. (256), PUSH BUTTON B (320), TO SELECT A WORLD (384);
     *      at frame 447 (primary counter 7) SetEndTimer loads WorldEndTimer = 6 (an interval
     *      timer, about 126 frames) and task 4 begins: B is ignored while WorldEndTimer runs,
     *      then EndChkBButton returns to the title screen with PrimaryHardMode set. ---- */
    {
        game_init(&g); game_start(&g, 0, 8, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        hover_cam(&g, 4592.0f, 4642.0f);
        for (int k = 0; k < 24; k++) { hover_cam(&g, 4592.0f, 4642.0f); game_tick(&g, in); }
        Enemy *bow = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++)
            if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER) bow = &g.enemies[i];
        int bow_ok = (bow != NULL);
        int bridge_intact = (g.cell[cell_ix(288, 8)] == CT_BRIDGE && g.cell[cell_ix(294, 8)] == CT_BRIDGE &&
                             g.cell[cell_ix(300, 8)] == CT_BRIDGE);
        g.p.power = 0; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.dead = 0; g.p.star_timer = 300;
        g.p.x = 4818.0f; g.p.y = 120.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.cam_x = 4592.0f;
        game_tick(&g, in);
        int axe_ok = (g.victory_phase == 1 && g.axe_taken && g.score[0] == 0);
        int guard = 0;
        for (; guard < 250 && g.victory_phase == 1 && g.collapse_step < 15; guard++) game_tick(&g, in);
        int fall_ok = (g.collapse_step == 15 && bow && bow->state == 2 && !bow->upside);
        int all_clear = 1;
        for (int c = 288; c <= 300; c++)
            if (g.cell[cell_ix(c, 8)] != CT_EMPTY || g.grid[cell_ix(c, 8)] != 0) all_clear = 0;
        for (; guard < 500 && g.victory_phase == 1; guard++) game_tick(&g, in);
        int phase2_ok = (g.victory_phase == 2 && bow && bow->y >= 224.0f && g.cam_max_x >= 4864.0f &&
                         fabsf(g.victory_dest_x - 4864.0f) < 0.01f);
        for (; guard < 1800 && g.victory_phase == 2; guard++) game_tick(&g, in);
        int scene_ok = (g.victory_phase == 3 && g.victory_timer == 0 && fabsf(g.cam_x - 4864.0f) < 0.01f &&
                        g.has_toad && fabsf(g.toad_x - 5008.0f) < 0.01f && fabsf(g.toad_y - 184.0f) < 0.01f &&
                        g.world == 8);
        for (int k = 0; k < 447 && g.victory_phase == 3; k++) game_tick(&g, in);
        int t447 = g.victory_timer, we447 = g.victory_end_timer;
        int p4_ok = (g.victory_phase == 4 && t447 == 447 && we447 == 6);
        /* B before WorldEndTimer expires is ignored */
        in.b = true; game_tick(&g, in); in.b = false;
        int b_early_ignored = (g.mode == GM_PLAY && g.victory_phase == 4 && g.victory_end_timer > 0);
        int wait_frames = 0;
        for (; wait_frames < 200 && g.victory_end_timer > 0; wait_frames++) game_tick(&g, in);
        int timer_ok = (g.victory_end_timer == 0 && wait_frames + 1 >= 105 && wait_frames + 1 <= 130 &&
                        g.mode == GM_PLAY && g.victory_phase == 4 && g.has_toad);
        in.b = true; game_tick(&g, in); in.b = false;
        int title_ok = (g.mode == GM_TITLE && g.hard_mode && g.world == 1 && g.level == 1 &&
                        g.victory_phase == 0 && !g.has_toad);
        int ok = bow_ok && bridge_intact && axe_ok && fall_ok && all_clear && phase2_ok && scene_ok &&
                 p4_ok && b_early_ignored && timer_ok && title_ok;
        printf("TEST 8-4 ending (Princess): bow=%d intact=%d axe=%d fall=%d clear=%d phase2=%d scene=%d p4=%d(t=%d,we=%d) "
               "b_early=%d wait=%d timer=%d title=%d ok=%d\n",
               bow_ok, bridge_intact, axe_ok, fall_ok, all_clear, phase2_ok, scene_ok, p4_ok, t447, we447,
               b_early_ignored, wait_frames + 1, timer_ok, title_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 4-4 loop commands, page 5 (ProcLoopCommand 7826 / ExecGameLoopback 7796):
     * the check fires when the renderer front reaches page 5 column 0 (camera ~914) and
     * wants the player on the row-4 platform (Player_Y_Position $40 -> feet 96).  A failure
     * is seamless: the camera/player keep moving and only the columns from the parser front
     * on are re-rendered from page 1 (tail shifted +64 columns), while all already displayed
     * columns stay identical.  A second failure 1024 px later rebases the world 64 columns
     * left (same picture, camera/player -1024 px together); the third try on the upper path
     * passes. ---- */
    {
        Game g; GameInput in0; memset(&in0, 0, sizeof(in0));
        game_init(&g); game_start(&g, 1, 4, 4); step(&g, in0, 125);
        int init_ok = (g.loop_ready == 1 && g.width == 208 && g.loop_shift == 0 && g.loop_r_col == 0 &&
                       g.loop_base_grid[cell_ix(63, 11)] == g.grid[cell_ix(63, 11)]);
        static const int S44_FIRST[9][2] = {
            { 1672, EN_PIRANHA }, { 1872, EN_FIREBAR_1B }, { 1984, EN_FIREBAR_1B },
            { 2864, EN_FIREBAR_1B }, { 2976, EN_FIREBAR_1B }, { 3616, EN_FIREBAR_1B },
            { 3136, EN_FRENZY_FLAME }, { 3664, EN_PODOBOO }, { 3696, EN_BOWSER }
        };
        /* (a) fresh failure on the bottom floor: KillAllEnemies + rewind to page 1 */
        memset(g.enemies, 0, sizeof(g.enemies));
        g.enemies[0].active = true; g.enemies[0].type = EN_GOOMBA; g.enemies[0].x = 0;
        g.enemies[0].y = 200; g.enemies[0].w = 14;
        g.items[0].active = true; g.items[0].x = 0; g.fireballs[0].active = true;
        g.hammers[0].active = true; g.platforms[0].active = true; g.platforms[0].x = 0;
        g.p.ride = 0; g.bal_align = 0; g.frenzy_buf = 23;
        place_loop(&g, 904.0f, 208.0f);
        LoopEvent a = run_loop_event(&g, 80);
        int active = 0, items = 0, plats = 0, fires = 0, hams = 0;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active) active++;
        for (int i = 0; i < MAX_ITEMS; i++) if (g.items[i].active) items++;
        for (int i = 0; i < 8; i++) if (g.platforms[i].active) plats++;
        for (int i = 0; i < MAX_FIREBALLS; i++) if (g.fireballs[i].active) fires++;
        for (int i = 0; i < 9; i++) if (g.hammers[i].active) hams++;
        int piranha_y = 0;
        for (int i = 0; i < g.nspawns; i++) {
            int x = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (x == 1672 && g.spawns[i].type == EN_PIRANHA) piranha_y = g.spawns[i].y;
        }
        int front_a = (int)floorf((g.cam_x + 366.0f) / TS);
        int a_ok = init_ok && event_clean(&a) && !a.rebased && a.shift == 64 && a.r_col == 16 &&
                   g.loop44 == 0 && front_a == 80 && expect_44_tail(&g, 1) &&
                   spawns_are(&g, S44_FIRST, 9) && piranha_y == 160 &&
                   active == 0 && items == 0 && plats == 0 && fires == 0 && hams == 0 &&
                   g.frenzy_buf == 0 && g.bal_align == -1;
        /* (b) retry failure at front column 80+64 = 144 (camera ~1938): rebase 64 + rewind */
        place_loop(&g, 1928.0f, 208.0f);
        LoopEvent b = run_loop_event(&g, 80);
        int front_b = (int)floorf((g.cam_x + 366.0f) / TS);
        int b_ok = event_clean(&b) && b.rebased && fabsf((b.cam1 - b.cam0) + 1024.0f) < 8.0f &&
                   fabsf((b.px1 - b.px0) + 1024.0f) < 16.0f && expect_44_tail(&g, 1) &&
                   spawns_are(&g, S44_FIRST, 9) && g.loop44 == 0 && front_b == 80;
        /* (c) retry success on the upper path: loop44 = 1, no rewind, tape unchanged */
        place_loop(&g, 1928.0f, 96.0f);
        LoopEvent c = run_loop_event(&g, 30);
        int c_ok = c.hit && !c.rebased && c.prefix_ok && c.vis_ok && c.still_ok && c.tail_ok &&
                   g.loop44 == 1 && g.loop_shift == 64 && g.width == 272 && expect_44_tail(&g, 1) &&
                   spawns_are(&g, S44_FIRST, 9) && g.cam_x >= 1938.0f;
        int ok = a_ok && b_ok && c_ok;
        printf("TEST 4-4 loop page 5 (seamless): fail=%d(f=%d w=%d sp=%d act=%d) "
               "retry_fail=%d(f=%d reb=%d dcam=%.0f) retry_pass=%d(f=%d loop=%d) ok=%d\n",
               a_ok, a.frames, g.width, a.nspawns, active,
               b_ok, b.frames, b.rebased, b.cam1 - b.cam0, c_ok, c.frames, g.loop44, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 4-4 loop commands, page 9 (front page 9 column 0, wants the row-11 floor $b0):
     * after a fresh page-5 pass, a page-9 failure on the middle/top route rewinds to page 5
     * (tail shifted +64 columns); the same failure 1024 px later rebases the tape first.  The
     * bottom path passes (loop44 = 2) and the shifted bridge/axe/retainer ending must work. ---- */
    {
        Game g; GameInput in0; memset(&in0, 0, sizeof(in0));
        game_init(&g); game_start(&g, 1, 4, 4); step(&g, in0, 125);
        /* fresh page-5 pass: no rewind, loop44 = 1, shift stays 0 */
        place_loop(&g, 904.0f, 96.0f);
        LoopEvent p0 = run_loop_event(&g, 30);
        int p0_ok = p0.hit && !p0.rebased && p0.prefix_ok && p0.vis_ok && p0.still_ok && p0.tail_ok &&
                    g.loop44 == 1 && g.loop_shift == 0 && g.loop_r_col == 0 && g.width == 208;
        /* page-9 failure on the middle route (feet 160): rewind to page 5 at front column 144
         * (shift +64), loop44 stays 1, spawn list rebuilt from page 5 */
        static const int S44_SECOND[6][2] = {
            { 2864, EN_FIREBAR_1B }, { 2976, EN_FIREBAR_1B }, { 3616, EN_FIREBAR_1B },
            { 3136, EN_FRENZY_FLAME }, { 3664, EN_PODOBOO }, { 3696, EN_BOWSER }
        };
        place_loop(&g, 1928.0f, 160.0f);
        LoopEvent m1 = run_loop_event(&g, 80);
        int front_m1 = (int)floorf((g.cam_x + 366.0f) / TS);
        int m1_ok = event_clean(&m1) && !m1.rebased && m1.shift == 64 && m1.r_col == 80 &&
                    g.loop44 == 1 && front_m1 == 144 && expect_44_tail(&g, 5) &&
                    spawns_are(&g, S44_SECOND, 6);
        /* repeated page-9 failures on the middle route: every retry rebases 64 columns left,
         * the tape stays bounded (272 columns) and the tail invariants are identical */
        int stress_ok = 1, stress_n = 0;
        for (int k = 0; k < 6; k++) {
            place_loop(&g, 2952.0f, 160.0f);
            LoopEvent e = run_loop_event(&g, 80);
            int fr = (int)floorf((g.cam_x + 366.0f) / TS);
            if (!(event_clean(&e) && e.rebased && e.shift == 64 && e.r_col == 80 && fr == 144 &&
                  g.loop44 == 1 && expect_44_tail(&g, 5) && spawns_are(&g, S44_SECOND, 6) &&
                  g.width <= LOOP_BASE_W + 64)) {
                stress_ok = 0;
                break;
            }
            stress_n++;
        }
        /* page-9 pass on the bottom floor after the rewinds: loop44 = 2, no rewind */
        place_loop(&g, 2952.0f, 208.0f);
        LoopEvent m2 = run_loop_event(&g, 30);
        int m2_ok = m2.hit && !m2.rebased && m2.prefix_ok && m2.vis_ok && m2.still_ok && m2.tail_ok &&
                    g.loop44 == 2 && g.loop_shift == 64 && expect_44_tail(&g, 5) &&
                    spawns_are(&g, S44_SECOND, 6);
        /* shifted ending: bridge/axe tiles at +64 columns, the axe at column 237 starts
         * VictoryMode, the one-page scroll stops with Toad on screen (3840..4096), then the
         * game advances to world 5-1 */
        int end_tiles = (g.cell[cell_ix(224, 8)] == CT_BRIDGE && g.cell[cell_ix(236, 8)] == CT_BRIDGE &&
                         g.cell[cell_ix(237, 6)] == CT_AXE);
        g.cam_x = g.cam_max_x;
        g.p.x = 237.0f * TS + 1.0f; g.p.y = 140.0f - 16.0f;
        g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 0; g.p.power = 0; g.p.state = 0;
        g.p.dead = 0; g.p.invuln = 0; g.p.star_timer = 300; g.p.ride = 0;
        game_tick(&g, in0);
        int axe_ok = (g.victory_phase >= 1 && g.axe_taken == 1 && g.cell[cell_ix(237, 6)] != CT_AXE);
        float dest_x = -1.0f;
        int saw_p2 = 0;
        for (int f = 0; f < 1500 && g.world == 4; f++) {
            game_tick(&g, in0);
            if (g.victory_phase == 2) {
                saw_p2 = 1;
                dest_x = g.victory_dest_x;
            }
            if (g.victory_phase == 3) break;
        }
        int toad_ok = (g.victory_phase == 3 && g.has_toad && fabsf(g.toad_x - 3984.0f) < 0.5f &&
                       g.toad_x >= g.cam_x && g.toad_x < g.cam_x + SCREEN_W);
        int vcam_ok = (dest_x == 3840.0f && fabsf(g.cam_x - 3840.0f) < 0.01f);
        int next_world = 0;
        if (toad_ok) {
            for (int f = 0; f < 700 && g.world == 4; f++) game_tick(&g, in0);
            next_world = (g.world == 5 && g.level == 1);
        }
        int end_ok = end_tiles && axe_ok && saw_p2 && vcam_ok && toad_ok && next_world;
        int ok = p0_ok && m1_ok && m2_ok && stress_ok && end_ok;
        printf("TEST 4-4 loop page 9 (seamless): p5pass=%d p9fail=%d(r=%d sp=%d f=%d) "
               "p9pass=%d stress=%d(%d/6) end=%d(tiles=%d axe=%d p2=%d dest=%.0f cam=%.0f "
               "toad=%d next=%d) ok=%d\n",
               p0_ok, m1_ok, m1.r_col, m1.nspawns, m1.frames, m2_ok, stress_ok, stress_n,
               end_ok, end_tiles, axe_ok, saw_p2, dest_x, g.cam_x, toad_ok, next_world, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 7-4 loop commands (ProcLoopCommand world 7, two groups of three checks):
     * group 0 pages 4/5/6 with Y $b0/$80/$40 (feet 208/160/96), group 1 pages 8/9/10 with
     * Y $40/$80/$40 (feet 96/160/96).  All checks follow the parser front (page*256-366);
     * passing all of them never rewinds (stage 0 -> 1 -> 2). ---- */
    {
        static const float T74[6] = { 658.0f, 914.0f, 1170.0f, 1682.0f, 1938.0f, 2194.0f };
        static const int FEET74[6] = { 208, 160, 96, 96, 160, 96 };
        Game g; GameInput in; memset(&in, 0, sizeof(in));
        game_init(&g); game_start(&g, 1, 7, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies)); g.nspawns = 0; g.nfrenzy = 0;
        int init_ok = (g.loop_ready == 1 && g.width == 240 && g.loop_shift == 0 && g.loop_r_col == 0);
        int pass_ok = 1, hit_n = 0;
        for (int i = 0; i < 6; i++) {
            place_loop(&g, T74[i] - 10.0f, (float)FEET74[i]);
            LoopEvent e = run_loop_event(&g, 40);
            int exp_stage = (i / 3) + (i % 3 == 2 ? 1 : 0);
            int exp_tries = (i % 3 == 2) ? 0 : (i % 3) + 1;
            int exp_ok = (i % 3 == 2) ? 0 : exp_tries;
            int good = e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                       g.loop74_stage == exp_stage && g.loop74_tries == exp_tries &&
                       g.loop74_ok == exp_ok && g.loop_shift == 0 && g.loop_r_col == 0 &&
                       g.width == 240;
            if (good) hit_n++; else pass_ok = 0;
        }
        int ok = init_ok && pass_ok && hit_n == 6 && g.loop74_stage == 2 && g.loop74_tries == 0 &&
                 g.loop74_ok == 0 && g.loop_shift == 0 && g.width == 240;
        printf("TEST 7-4 loop commands all pass: init=%d checks=%d/6 stage=%d tries=%d okcnt=%d ok=%d\n",
               init_ok, hit_n, g.loop74_stage, g.loop74_tries, g.loop74_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 7-4 loop failures (seamless tape): after the third wrong check of a group
     * ExecGameLoopback rewinds four pages and clears both counters (KillAllEnemies):
     * group 0 (pages 4/5/6, wanted Y $b0/$80/$40) restarts at page 2, group 1 (pages
     * 8/9/10, wanted Y $40/$80/$40) at page 6.  The screen and the player do not jump;
     * only the parser front onward is re-rendered from the rewound page (tail shift +64
     * columns), and a repeat failure rebases the world 64 columns left first. ---- */
    {
        static const float T74[6] = { 658.0f, 914.0f, 1170.0f, 1682.0f, 1938.0f, 2194.0f };
        static const int FEET74[6] = { 208, 160, 96, 96, 160, 96 };
        static const int WRONG0[3] = { 96, 208, 208 };
        /* group-1 checks want feet 96/160/96: the bottom floor is a valid wrong surface for
         * pages 8/9, page 10 is a solid pillar (rows 8-12) whose top row-8 surface (160) is
         * the wrong one (feet 208 would be inside the pillar) */
        static const int WRONG1[3] = { 208, 208, 160 };
        static const int S74[4][2] = {
            { 2672, EN_FIREBAR_1B }, { 3936, EN_FRENZY_FLAME },
            { 4160, EN_PODOBOO }, { 4208, EN_BOWSER }
        };
        const float sh = 64.0f * TS;
        Game g; GameInput in; memset(&in, 0, sizeof(in));
        game_init(&g); game_start(&g, 1, 7, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies)); g.nfrenzy = 0;
        int d1_ok = 1;
        /* (a) fail group 0 on the fresh tape: no rewind until the third check, then the
         * tape is re-rendered from page 2 at front column 96 (shift +64, loop74_tail) */
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[i] - 10.0f, (float)WRONG0[i]);
            LoopEvent e = run_loop_event(&g, 40);
            if (i < 2) {
                if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                      g.loop74_stage == 0 && g.loop74_tries == i + 1 && g.loop74_ok == 0 &&
                      g.loop_shift == 0 && g.loop_r_col == 0 && g.width == 240)) d1_ok = 0;
            } else {
                int fr = (int)floorf((g.cam_x + 366.0f) / TS);
                if (!(event_clean(&e) && !e.rebased && e.shift == 64 && e.r_col == 32 &&
                      g.loop74_stage == 0 && g.loop74_tries == 0 && g.loop74_ok == 0 &&
                      fr == 96 && expect_74_tail(&g, 2) && spawns_are(&g, S74, 4) &&
                      g.width <= LOOP_BASE_W + 64)) d1_ok = 0;
            }
        }
        /* (b) repeat failures on the shifted tape: checks at fronts 128/144/160; the third
         * one would need shift 128, so the tape is rebased 64 columns first */
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[i] - 10.0f + sh, (float)WRONG0[i]);
            LoopEvent e = run_loop_event(&g, 80);
            if (i < 2) {
                if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                      g.loop74_stage == 0 && g.loop74_tries == i + 1 && g.loop74_ok == 0 &&
                      expect_74_tail(&g, 2))) d1_ok = 0;
            } else {
                int fr = (int)floorf((g.cam_x + 366.0f) / TS);
                if (!(event_clean(&e) && e.rebased && fabsf((e.cam1 - e.cam0) + 1024.0f) < 8.0f &&
                      e.shift == 64 && e.r_col == 32 && g.loop74_stage == 0 && g.loop74_tries == 0 &&
                      g.loop74_ok == 0 && fr == 96 && expect_74_tail(&g, 2) &&
                      spawns_are(&g, S74, 4))) d1_ok = 0;
            }
        }
        /* (c) pass group 0 on the shifted tape (fronts 128/144/160): stage -> 1, tape unchanged */
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[i] - 10.0f + sh, (float)FEET74[i]);
            LoopEvent e = run_loop_event(&g, 40);
            int exp_tries = (i == 2) ? 0 : i + 1, exp_ok = exp_tries;
            int exp_stage = (i == 2) ? 1 : 0;
            if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                  g.loop74_stage == exp_stage && g.loop74_tries == exp_tries && g.loop74_ok == exp_ok &&
                  expect_74_tail(&g, 2) && spawns_are(&g, S74, 4))) d1_ok = 0;
        }
        /* (d) fail group 1 on the shifted tape (fronts 192/208/224, wrong surfaces): stage
         * stays 1 (group 0 passed), the third failure rebases and rewinds to page 6 */
        int d1_g1 = 1;
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[3 + i] - 10.0f + sh, (float)WRONG1[i]);
            LoopEvent e = run_loop_event(&g, 80);
            if (i < 2) {
                if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                      g.loop74_stage == 1 && g.loop74_tries == i + 1 && g.loop74_ok == 0 &&
                      g.loop_shift == 64 && g.loop_r_col == 32 && expect_74_tail(&g, 2))) d1_g1 = 0;
            } else {
                int fr = (int)floorf((g.cam_x + 366.0f) / TS);
                if (!(event_clean(&e) && e.rebased && fabsf((e.cam1 - e.cam0) + 1024.0f) < 8.0f &&
                      e.shift == 64 && e.r_col == 96 && g.loop74_stage == 1 && g.loop74_tries == 0 &&
                      g.loop74_ok == 0 && fr == 160 && expect_74_tail(&g, 6) &&
                      spawns_are(&g, S74, 4))) d1_g1 = 0;
            }
        }
        /* (e) fresh session: pass group 0, then fail group 1 on the first pass (no rebase:
         * front 160 -> page 6, shift +64), then pass group 1 on the shifted tape */
        game_init(&g); game_start(&g, 1, 7, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies)); g.nfrenzy = 0;
        int d2_g0 = 1, d2_ok = 1;
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[i] - 10.0f, (float)FEET74[i]);
            LoopEvent e = run_loop_event(&g, 40);
            int exp_tries = (i == 2) ? 0 : i + 1, exp_stage = (i == 2) ? 1 : 0;
            if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                  g.loop74_stage == exp_stage && g.loop74_tries == exp_tries &&
                  g.loop74_ok == exp_tries && g.loop_shift == 0 && g.width == 240)) d2_g0 = 0;
        }
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[3 + i] - 10.0f, (float)WRONG1[i]);
            LoopEvent e = run_loop_event(&g, 80);
            if (i < 2) {
                if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                      g.loop74_stage == 1 && g.loop74_tries == i + 1 && g.loop74_ok == 0 &&
                      g.loop_shift == 0 && g.width == 240)) d2_ok = 0;
            } else {
                int fr = (int)floorf((g.cam_x + 366.0f) / TS);
                if (!(event_clean(&e) && !e.rebased && e.shift == 64 && e.r_col == 96 &&
                      g.loop74_stage == 1 && g.loop74_tries == 0 && g.loop74_ok == 0 && fr == 160 &&
                      expect_74_tail(&g, 6) && spawns_are(&g, S74, 4) &&
                      g.width <= LOOP_BASE_W + 64)) d2_ok = 0;
            }
        }
        for (int i = 0; i < 3; i++) {
            place_loop(&g, T74[3 + i] - 10.0f + sh, (float)FEET74[3 + i]);
            LoopEvent e = run_loop_event(&g, 40);
            int exp_stage = (i == 2) ? 2 : 1;
            int exp_tries = (i == 2) ? 0 : i + 1;
            int exp_ok = (i == 2) ? 0 : i + 1;
            if (!(e.hit && !e.rebased && e.prefix_ok && e.vis_ok && e.still_ok && e.tail_ok &&
                  g.loop74_stage == exp_stage && g.loop74_tries == exp_tries && g.loop74_ok == exp_ok &&
                  expect_74_tail(&g, 6) && spawns_are(&g, S74, 4))) d2_ok = 0;
        }
        int ok = d1_ok && d1_g1 && d2_g0 && d2_ok && g.loop74_stage == 2 && g.loop74_tries == 0 &&
                 g.loop74_ok == 0 && g.width <= LOOP_BASE_W + 64;
        printf("TEST 7-4 loop failures (seamless): g0_fail_retry=%d g1_fail_rebase=%d "
               "fresh_g0_pass=%d fresh_g1_fail_then_pass=%d(stage=%d rcol=%d w=%d) ok=%d\n",
               d1_ok, d1_g1, d2_g0, d2_ok, g.loop74_stage, g.loop_r_col, g.width, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 7-4 real route (big Mario, fresh 7-4 start, real jumps, drop platforms kept):
     * the three first-maze checks (Lower feet 208 -> Middle feet 160 -> Upper feet 96), then
     * the second maze (Upper feet 96 on the blocks 106-115 tower -> walk off the right edge
     * onto the floor under the 119-121 slab -> full jump from the 122-123 gap onto the
     * 124-130 slab -> Middle feet 160 -> jump from open column 130 onto blocks 132-134 ->
     * Upper feet 96 on blocks 137-152): stage 0 -> 1 -> 2 with tries 1,2 then 1,2. ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        game_init(&g); game_start(&g, 1, 7, 4); step(&g, none, 125);
        int n = 0;
        for (int i = 0; i < g.nspawns; i++) if (g.spawns[i].type == EN_DROP_PLATFORM) g.spawns[n++] = g.spawns[i];
        for (int i = n; i < g.nspawns; i++) g.spawn_done[i] = 0;
        g.nspawns = n; g.nfrenzy = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1;
        int phase = 0, pa = 0, done = 0, ok = 1;
        int f_stage1 = 0, f_stage2 = 0, saw_t1 = 0, saw_t2 = 0, saw_stage1_t2 = 0;
        for (int f = 1; f <= 3000 && !done; f++) {
            GameInput in2; memset(&in2, 0, sizeof(in2));
            float ft = g.p.y + 30.0f, x = g.p.x; int ong = g.p.on_ground;
            in2.right = 1; in2.b = 1;
            if (phase == 0) {
                if (ong && ft == 160.0f && x > 80.0f) phase = 1;
            } else if (phase == 1) {
                if (pa == 0 && ong && ft == 160.0f && x >= 248.0f) pa = 18;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft >= 120.0f && ft <= 140.0f && x > 330.0f) { phase = 3; pa = 0; }
                else if (x > 430.0f) { ok = 0; break; }
            } else if (phase == 2) {
                if (pa == 0 && ong) pa = 10;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft >= 120.0f && ft <= 140.0f && x >= 345.0f && x <= 405.0f) { phase = 3; pa = 0; }
                else if (ong && ft >= 200.0f) phase = 4;
                else if (x > 400.0f) phase = 3;
            } else if (phase == 3) {
                if (ong && ft == 208.0f) phase = 4;
                else if (ong && ft >= 120.0f && ft <= 140.0f && x >= 345.0f) {
                    if (pa == 0) pa = 14;
                    if (pa > 0) { in2.a = 1; pa--; }
                }
            } else if (phase == 4) {
                if (pa == 0 && ong && ft == 208.0f && x >= 820.0f) pa = 32;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 160.0f && x >= 860.0f && x <= 1080.0f) { phase = 5; pa = 0; }
                else if (ong && ft == 208.0f && x > 1100.0f) { ok = 0; break; }
            } else if (phase == 5) {
                if (pa == 0 && ong && ft == 160.0f && x >= 1060.0f) pa = 34;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 96.0f && x >= 1120.0f) { phase = 6; pa = 0; }
                else if (ong && ft == 208.0f && x > 1100.0f) { ok = 0; break; }
            } else if (phase == 6) {
                if (g.loop74_stage >= 1) { phase = 7; pa = 0; }
                else if (x > 1480.0f) { ok = 0; break; }
            } else if (phase == 7) {
                if (ong && ft == 160.0f && x >= 1486.0f && x <= 1536.0f) { phase = 8; pa = 0; }
                else if (ong && ft == 208.0f) { ok = 0; break; }
            } else if (phase == 8) {
                if (pa == 0 && ong && ft == 160.0f) pa = 34;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 96.0f && x >= 1570.0f) { phase = 9; pa = 0; }
                else if (ong && ft >= 206.0f) { ok = 0; break; }
            } else if (phase == 9) {
                if (ong && ft == 96.0f) {
                    if (pa == 0 && x > 1598.0f && x < 1622.0f) pa = 18;
                    else if (pa == 0 && x > 1662.0f && x < 1686.0f) pa = 18;
                }
                if (pa > 0) { in2.a = 1; pa--; }
                if (ft >= 200.0f) { ok = 0; break; }
                if (ong && ft == 96.0f && x >= 1696.0f) { phase = 10; pa = 0; }
            } else if (phase == 10) {
                /* tower top 106-115 -> walk off the right edge -> floor under slab 119-121 ->
                 * full jump from the 122-123 gap onto slab 124-130 */
                if (pa == 0 && ong && ft >= 207.0f && x >= 1956.0f) pa = 30;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 160.0f && x >= 1980.0f && x <= 2095.0f) { phase = 11; pa = 0; }
                else if (ong && ft >= 200.0f && x > 2000.0f && pa == 0) { ok = 0; break; }
            } else if (phase == 11) {
                /* run along slab 124-130 to open column 130 and full-jump right onto blocks 132-134 */
                if (pa == 0 && ong && ft == 160.0f && x >= 2082.0f) pa = 40;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 96.0f && x >= 2098.0f) { phase = 12; pa = 0; }
                else if (pa == 0 && ong && ft == 160.0f && x >= 2095.0f) { ok = 0; break; }
            } else if (phase == 12) {
                if (pa == 0 && ong && ft == 96.0f && x >= 2140.0f) pa = 30;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 96.0f && x >= 2188.0f) phase = 13;
                else if (ong && ft >= 200.0f) { ok = 0; break; }
            } else if (phase == 13) {
                if (g.loop74_stage >= 2) { done = 1; break; }
                if (x > 3600.0f) { ok = 0; break; }
            }
            game_tick(&g, in2);
            if (g.p.dead || g.mode != GM_PLAY) { ok = 0; break; }
            if (g.loop74_stage == 0 && g.loop74_tries == 1 && g.loop74_ok == 1) saw_t1 = 1;
            if (g.loop74_stage == 0 && g.loop74_tries == 2 && g.loop74_ok == 2) saw_t2 = 1;
            if (g.loop74_stage == 1 && g.loop74_tries == 2 && g.loop74_ok == 2) saw_stage1_t2 = 1;
            if (g.loop74_stage == 1 && g.loop74_tries == 0 && !f_stage1) f_stage1 = f;
            if (g.loop74_stage == 2 && !f_stage2) f_stage2 = f;
        }
        ok = ok && done && g.loop74_stage == 2 && g.loop74_tries == 0 && g.loop74_ok == 0 &&
             g.loop_shift == 0 && g.loop_r_col == 0 && saw_t1 && saw_t2 && saw_stage1_t2 && f_stage1 > 0;
        printf("TEST 7-4 real route big (fresh start): stage=%d shift=%d f1=%d f2=%d tries=%d/%d/%d ok=%d\n",
               g.loop74_stage, g.loop_shift, f_stage1, f_stage2, saw_t1, saw_t2, saw_stage1_t2, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 7-4 real group-0 failure + retry (big Mario, real jumps): check 3 fails on the
     * bottom floor -> loopback to page 2 (shift 64, r_col 32, front 96); the retried route
     * jumps the old 93-95 pillar to the re-rendered bottom floor, passes check 1' (feet 208
     * under the base 38-49 mass at front 128), jumps onto the base 54-66 slab for check 2'
     * (front 144, feet 160), jumps onto the base 70-91 mass for check 3' (front 160, feet
     * 96) -> stage 1 on the shifted tape; then passes checks 4'/5'/6' at fronts 192/208/224
     * on the shifted tail -> stage 2. ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        game_init(&g); game_start(&g, 1, 7, 4); step(&g, none, 125);
        g.nspawns = 0; g.nfrenzy = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.loop74_stage = 0; g.loop74_tries = 2; g.loop74_ok = 2; g.loop_shift = 0;
        g.cam_x = 1170.0f; g.p.power = 1; g.p.x = 1282.0f; g.p.y = 178.0f;
        g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.state = 0; g.p.dead = 0; g.p.crouch = 0;
        g.p.prev_a = 0; g.p.moving_dir = 1; g.p.facing = 1; g.p.ride = 0; g.p.invuln = 0;
        game_tick(&g, none);
        int loop_ok = (g.loop_shift == 64 && g.loop_r_col == 32 && g.loop74_stage == 0 &&
                       g.loop74_tries == 0 && g.loop74_ok == 0 && g.width == 240 + 64);
        int phase = 0, pa = 0, sub = 0, subpa = 0, done = 0, ok = 1;
        int saw_stage1 = 0, saw_t2 = 0, saw_t3 = 0;
        for (int f = 1; f <= 3000 && !done && loop_ok; f++) {
            GameInput in2; memset(&in2, 0, sizeof(in2));
            float ft = g.p.y + 30.0f, x = g.p.x; int ong = g.p.on_ground;
            in2.right = 1; in2.b = 1;
            if (phase == 0) {
                /* bottom floor under the old 70-87 mass -> jump over the old 93-95 pillar */
                if (pa == 0 && ong && ft == 208.0f && x >= 1456.0f) pa = 30;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 208.0f && x > 1536.0f) phase = 1;
                else if (ong && ft == 160.0f && x >= 1486.0f && x <= 1530.0f) pa = 0;
            } else if (phase == 1) {
                /* under base 38-49 mass (phys 102-113): check 1' at front 128; jump onto slab 118-130 */
                if (pa == 0 && ong && ft == 208.0f && x >= 1846.0f) pa = 30;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 160.0f && x >= 1880.0f && x <= 2095.0f) { phase = 2; pa = 0; }
                else if (ong && ft == 208.0f && x > 1970.0f && pa == 0) { ok = 0; break; }
            } else if (phase == 2) {
                /* slab 118-130 -> check 2' at front 144; jump onto base 70-91 mass (phys 134-155) */
                if (pa == 0 && ong && ft == 160.0f && x >= 2062.0f) pa = 40;
                if (pa > 0) { in2.a = 1; pa--; }
                if (ong && ft == 96.0f && x >= 2140.0f && x <= 2480.0f) { phase = 3; pa = 0; sub = 0; subpa = 0; }
                else if (ong && ft >= 200.0f) { ok = 0; break; }
            } else if (phase == 3) {
                if (g.loop74_stage >= 2) { done = 1; break; }
                if (sub == 0) {
                    if (ong && ft == 160.0f && x >= 2500.0f && x <= 2560.0f) { sub = 1; subpa = 0; }
                    else if (ong && ft == 208.0f && x >= 2500.0f) { sub = 1; subpa = 0; }
                } else if (sub == 1) {
                    if (subpa == 0 && ong && ft == 160.0f && x >= 2534.0f) subpa = 34;
                    else if (subpa == 0 && ong && ft == 208.0f && x >= 2546.0f) subpa = 34;
                    if (subpa > 0) { in2.a = 1; subpa--; }
                    if (ong && ft == 96.0f && x >= 2600.0f && x <= 2900.0f) { sub = 2; subpa = 0; }
                    else if (ong && ft == 208.0f && x > 2600.0f && subpa == 0) { ok = 0; break; }
                } else if (sub == 2) {
                    if (subpa == 0 && ong && ft == 96.0f && x >= 2648.0f && x < 2676.0f) subpa = 18;
                    if (subpa > 0) { in2.a = 1; subpa--; }
                    if (ong && ft == 208.0f && x >= 2900.0f) { sub = 3; subpa = 0; }
                    else if (ong && ft == 160.0f && x >= 3000.0f) { sub = 3; subpa = 0; }
                } else if (sub == 3) {
                    if (subpa == 0 && ong && ft == 208.0f && x >= 2976.0f) subpa = 30;
                    if (subpa > 0) { in2.a = 1; subpa--; }
                    if (ong && ft == 160.0f && x >= 3000.0f && x <= 3119.0f) { sub = 4; subpa = 0; }
                    else if (ong && ft == 208.0f && x > 3150.0f && subpa == 0) { ok = 0; break; }
                } else if (sub == 4) {
                    if (subpa == 0 && ong && ft == 160.0f && x >= 3106.0f) subpa = 40;
                    if (subpa > 0) { in2.a = 1; subpa--; }
                    if (ong && ft == 96.0f && x >= 3122.0f && x <= 3170.0f) { sub = 5; subpa = 0; }
                } else if (sub == 5) {
                    if (subpa == 0 && ong && ft == 96.0f && x >= 3168.0f) subpa = 30;
                    if (subpa > 0) { in2.a = 1; subpa--; }
                    if (ong && ft == 96.0f && x >= 3216.0f) sub = 6;
                    else if (ong && ft >= 200.0f) { ok = 0; break; }
                }
            }
            game_tick(&g, in2);
            if (g.p.dead || g.mode != GM_PLAY) { ok = 0; break; }
            if (g.loop_shift == 64 && g.loop74_stage == 1) saw_stage1 = 1;
            if (g.loop74_stage == 0 && g.loop74_tries == 2 && g.loop74_ok == 2) saw_t2 = 1;
            if (g.loop74_stage == 1 && g.loop74_tries == 2 && g.loop74_ok == 2) saw_t3 = 1;
        }
        ok = ok && loop_ok && done && g.loop74_stage == 2 && g.loop_shift == 64 &&
             g.loop_r_col == 32 && saw_stage1 && saw_t2 && saw_t3 && g.width == 240 + 64;
        printf("TEST 7-4 real group-0 fail+retry (big): loop=%d checks=%d/%d/%d stage=%d shift=%d rcol=%d ok=%d\n",
               loop_ok, saw_t2, saw_stage1, saw_t3, g.loop74_stage, g.loop_shift, g.loop_r_col, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- x-4 finish via finish_level (flagpole/other non-axe exit): 2-4 -> 3-1 with time bonus;
     *      World 8-4 keeps the GM_VICTORY fallback ---- */
    {
        game_init(&g); game_start(&g, 1, 2, 4); memset(&in, 0, sizeof(in)); step(&g, in, 111);
        g.score[0] = 4321; g.lives[0] = 4; g.lives[1] = 2; g.p.power = 1;
        int t0 = g.time_left;
        g.level_finished = true; g.ending_timer = 0;
        game_tick(&g, in);
        int next_ok = (g.mode == GM_INTRO && g.world == 3 && g.level == 1 && g.level_index == 8 &&
                       g.lvl && g.lvl->grid_off == LEVELS[8].grid_off && g.mode_timer == 110 &&
                       g.time_left == 400 && g.score[0] == 4321 + t0 * 50 && g.lives[0] == 4 &&
                       g.lives[1] == 2 && g.p.power == 1 && g.victory_phase == 0 && !g.level_finished);
        int w2 = g.world, l2 = g.level, m2 = g.mode, s2 = g.score[0], tm2 = g.mode_timer;
        game_init(&g); game_start(&g, 1, 8, 4); memset(&in, 0, sizeof(in)); step(&g, in, 111);
        g.score[0] = 9990; g.p.power = 2; g.time_left = 123;
        g.level_finished = true; g.ending_timer = 0;
        game_tick(&g, in);
        int w8_ok = (g.mode == GM_VICTORY && g.mode_timer == 0 && g.world == 8 && g.level == 4 &&
                     g.score[0] == 9990 + 123 * 50 && g.p.power == 2 && !g.level_finished);
        printf("TEST x-4 finish: 2-4->%d-%d mode=%d timer=%d score=%d ok=%d; 8-4 mode=%d score=%d ok=%d\n",
               w2, l2, m2, tm2, s2, next_ok, g.mode, g.score[0], w8_ok);
        if (next_ok && w8_ok) pass++; else fail++;
    }

    /* ---- 1-2 exit pipe -> flagpole ending area (1-1's data at entrance page 11) -> 1-3 ----
     * In the original the sideways pipe at column 166 is the normal level exit: the exit pip
     * reloads AreaPointer $25 at page 11 and the player rises out of the column-179 pipe
     * (AltEntranceControl = 2).  Big Mario walks into the pipe: BG priority bit, pipe sound,
     * EnterSidePipe advances 0.5 px/frame until Player_X_Position = 2656 (port hit box 2658,
     * flush with the pipe's left edge); ChangeAreaTimerData[1] = $34 = 52 frames after the
     * collision the ending area loads: cam_x = 2816, world X = 11*256 + $38 = 2872 -> hit box
     * 2874, feet 272, behind the pipe; Mario rises 1 px/frame (EntrMode2, 96 frames) to
     * Player_Y_Position $90 (feet 176, the top of the column-179 pipe) before PlayerRdy
     * resumes normal play; the flagpole at column 198 then finishes "1-2" -> 1-3. */
    start_game(&g, 2);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    if (g.has_exit_pipe) {
        g.p.power = 1; g.p.crouch = 0;
        g.p.x = (float)(g.exit_pipe_col * TS) - 4.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = g.p.x - 120.0f;
        in.right = true;
        int trig_tick = 0, end_tick = 0, walk7 = 0, stop_ok = 1, align_ok = 1, behind_ok = 1, frac_cam = 0;
        for (int f = 0; f < 160 && !end_tick; f++) {
            game_tick(&g, in);
            if (g.pipe_scene == 7) {
                if (!trig_tick) trig_tick = g.tick;
                walk7++;
                if (!g.p.behind_bg) behind_ok = 0;
                int sx = game_world_sx(&g, g.p.x) - 2;
                int pipe_sx = g.exit_pipe_col * TS - (int)floorf(g.cam_x);
                if (sx > pipe_sx) align_ok = 0; /* never right of the pipe's left edge */
            } else if (g.pipe_scene == 9) {
                if (fabsf(g.p.x - ((float)(g.exit_pipe_col * TS) + 2.0f)) > 0.01f || !g.p.behind_bg || !g.p.on_ground)
                    stop_ok = 0;
                if (fabsf(g.cam_x - floorf(g.cam_x)) > 0.01f) frac_cam = 1;
                int sx = game_world_sx(&g, g.p.x) - 2;
                int pipe_sx = g.exit_pipe_col * TS - (int)floorf(g.cam_x);
                if (sx != pipe_sx) align_ok = 0; /* fully behind the pipe, no column poking out */
            }
            if (g.lvl && g.lvl->grid_off != LEVELS[1].grid_off) { end_tick = g.tick; break; }
        }
        int enter12_ok = (trig_tick && end_tick && end_tick - trig_tick == 52 && walk7 > 0 &&
                          stop_ok && align_ok && behind_ok && frac_cam);
        int emerge12_start = (g.pipe_scene == 8 && g.p.behind_bg == 1 && g.p.power == 1 &&
                              g.lvl && g.lvl->grid_off == LEVELS[0].grid_off &&
                              fabsf(g.cam_x - 2816.0f) < 0.01f && fabsf(g.p.x - 2874.0f) < 0.01f &&
                              fabsf((g.p.y + 30.0f) - 272.0f) < 0.01f && g.world == 1 && g.level == 2 &&
                              g.has_flag && !g.has_exit_pipe && g.time_left >= 396 && g.time_left <= 400 &&
                              g.warp_zone == 0 && g.warp_room == 0);
        in.right = false;
        /* right after the reload: the goomba group at 2832 is already marked done (skipped)
           and no regular enemy spawn is pending; the piranha spawn of the column-179 pipe
           (x = 2872) is in the list (it has already been spawned while Mario rises) */
        int pir_spawn_ok = 0, reg_pending = 0;
        for (int i = 0; i < g.nspawns; i++) {
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (g.spawns[i].type == EN_PIRANHA && sx == 2872) pir_spawn_ok = 1;
            if (g.spawns[i].type != EN_PIRANHA && !g.spawn_done[i]) reg_pending++;
        }
        /* 96 frames rising behind the column-179 pipe: halfway up at frame 48, one pixel
         * short at frame 95, fully out (priority bit cleared) at frame 96 */
        step(&g, in, 48);
        int emerge12_mid = (g.pipe_scene == 8 && g.p.behind_bg == 1 && fabsf((g.p.y + 30.0f) - 224.0f) < 0.01f);
        step(&g, in, 47);
        int emerge12_still = (g.pipe_scene == 8 && g.p.behind_bg == 1 && fabsf((g.p.y + 30.0f) - 177.0f) < 0.01f);
        step(&g, in, 1);
        int emerge12_done = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 &&
                             fabsf((g.p.y + 30.0f) - 176.0f) < 0.01f && fabsf(g.p.x - 2874.0f) < 0.01f);
        printf("TEST 1-2 exit: enter=%d (frames=%d walk7=%d stop=%d align=%d behind=%d frac=%d) start=%d mid=%d still=%d done=%d x=%.0f\n",
               enter12_ok, end_tick - trig_tick, walk7, stop_ok, align_ok, behind_ok, frac_cam,
               emerge12_start, emerge12_mid, emerge12_still, emerge12_done, g.p.x);
        if (enter12_ok && emerge12_start && emerge12_mid && emerge12_still && emerge12_done) pass++; else fail++;
        /* no regular enemies near the flagpole: 1-1's enemy list ends with the goomba group
           at x = 2832, which lies left of the right screen edge (2816 + 256) when the area is
           reloaded at page 11, so it is skipped like in the original (no goombas at all); the
           piranha plant of the exit pipe (col 179, x = 2872) is spawned from the pipe (the
           original adds piranhas outside world 1-1's very first area), stays hidden while
           Mario stands on the pipe and emerges only after he has left it for the staircase */
        int en_goomba = 0, pir_active = 0;
        step(&g, in, 8);
        for (int i = 0; i < MAX_ENEMIES; i++) {
            if (g.enemies[i].active && g.enemies[i].type != EN_PIRANHA) en_goomba++;
            if (g.enemies[i].active && g.enemies[i].type == EN_PIRANHA) {
                pir_active = 1;
                if (g.enemies[i].state != 0) pir_active = 2; /* must still be hidden on the pipe */
            }
        }
        int exit_clean = (en_goomba == 0 && reg_pending == 0 && pir_spawn_ok == 1 && pir_active == 1);
        /* hop up the staircase to the right: now |dx| >= 33 and the piranha emerges behind */
        int pir_risen = 0;
        for (int f = 0; f < 120 && !pir_risen; f++) {
            memset(&in, 0, sizeof(in));
            in.right = true; in.b = true; in.a = ((f % 24) < 14);
            game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++)
                if (g.enemies[i].active && g.enemies[i].type == EN_PIRANHA && g.enemies[i].state > 0) pir_risen = 1;
        }
        memset(&in, 0, sizeof(in));
        printf("TEST 1-2 ending: goombas=%d pir_spawn=%d pir_state_on_pipe=%d pir_risen_after=%d x=%.0f\n",
               en_goomba, pir_spawn_ok, pir_active, pir_risen, g.p.x);
        if (exit_clean && pir_risen) pass++; else fail++;
        /* now jump onto the flagpole of the ending area: "1-2" is finished and 1-3 starts */
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = g.flag_x - 20.0f; g.p.y = 178.0f; g.p.vy = 0; g.p.vx = 0; g.p.on_ground = 1; g.cam_x = g.p.x - 100.0f;
        int fin_hold = 0;
        for (int f = 0; f < 900 && !(g.world == 1 && g.level == 3); f++) {
            in = flag_walk_jump(&g, &fin_hold);
            game_tick(&g, in);
        }
        in.right = false;
        printf("TEST 1-2 finish: now=%d-%d mode=%d\n", g.world, g.level, g.mode);
        if (g.world == 1 && g.level == 3) pass++; else fail++;
    } else { printf("TEST 1-2 exit: missing exit pipe entity!\n"); fail++; }

    /* ---- 1-2 secret warp zone: the brick-ceiling route (not the exit pipe!) --------------
     * The warp room is page 11 of 1-2's own area (columns 176..191).  In the original it is
     * reached along the top of the brick ceiling (row 0, top y = 32): the up-lift in the
     * second pit brings Mario to the top of the screen, he jumps right onto the ceiling bricks
     * at column 161, runs right above the exit pipe and the tower wall (columns 161..185) and
     * the camera scrolls to column 176 (x = 2816), where ScrollLockObject_Warp arms the warp
     * zone: WarpZoneControl = 4 (numbers 4-3-2), "WELCOME TO WARP ZONE!", piranha plants
     * killed (the three warp pipes spawned them while the camera scrolled past) and the
     * scroll locked on the room.  The ceiling has a gap at columns 186..188: running further
     * right Mario drops into the room. */
    {
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        /* Mario on top of the ceiling bricks at column 161; the real 1-2 spawn list stays
           (the piranha plants of the warp pipes are spawned like in real play and must be
           killed when ScrollLockObject_Warp arms the warp zone) */
        g.p.x = 2580.0f; g.p.y = 32.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2468.0f;
        step(&g, in, 1);
        int ceil_ok = 1, arm_f = -1, arm_cam = 0, arm_pir_active = 0, arm_pir_pending = 0, arm_zone = 0, in_room_f = -1;
        in.right = true;
        for (int f = 1; f <= 400 && in_room_f < 0; f++) {
            game_tick(&g, in);
            if (arm_f < 0) {
                if (g.warp_zone == 4) {
                    arm_f = f; arm_cam = (int)g.cam_x; arm_zone = g.warp_zone;
                    arm_pir_pending = 0;
                    for (int i = 0; i < g.nspawns; i++)
                        if (g.spawns[i].type == EN_PIRANHA && !g.spawn_done[i]) arm_pir_pending++;
                } else if (!g.p.on_ground || fabsf((g.p.y + 16.0f) - 32.0f) > 0.01f) {
                    /* before the camera reaches the room he must stay on top of the bricks */
                    if (!(g.p.y > 100.0f && g.p.x > 2970.0f)) ceil_ok = 0;
                }
            } else {
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active && g.enemies[i].type == EN_PIRANHA) arm_pir_active++;
                if (g.p.on_ground && g.p.x >= 2970.0f && g.p.y > 100.0f) in_room_f = f;
            }
        }
        in.right = false;
        float feet = g.p.y + 16.0f;
        int room_ok = (in_room_f > 0 && arm_f > 0 && arm_zone == 4 && arm_cam == 2816 &&
                       arm_pir_pending == 0 && arm_pir_active == 0 &&
                       fabsf(g.cam_x - 2816.0f) < 0.01f && fabsf(g.cam_max_x - 2816.0f) < 0.01f &&
                       g.warp_room == 1 && g.lvl && g.lvl->grid_off == LEVELS[1].grid_off &&
                       g.world == 1 && g.level == 2 && g.has_exit_pipe &&
                       g.p.x >= 2974.0f && g.p.x <= 3030.0f &&
                       (fabsf(feet - 160.0f) < 0.5f || fabsf(feet - 208.0f) < 0.5f));
        int nums_ok = (game_warp_number(&g, 0) == 4 && game_warp_number(&g, 1) == 3 && game_warp_number(&g, 2) == 2);
        printf("TEST 1-2 ceiling route: on_ceiling=%d arm_f=%d cam=%d zone=%d pir=%d/%d landed_f=%d x=%.0f feet=%.0f room=%d nums=%d\n",
               ceil_ok, arm_f, arm_cam, arm_zone, arm_pir_pending, arm_pir_active, in_room_f, g.p.x, feet, room_ok, nums_ok);
        if (ceil_ok && room_ok && nums_ok) pass++; else fail++;
        /* ScrollLock keeps the camera on the warp room: walking left/right inside the room
         * (blocked by the third pipe's right side at x = 3008 on the left and the solid wall
         * at column 190, x = 3040, on the right: hit box 12 wide stops at 3028) never scrolls
         * the camera away */
        in.left = true; step(&g, in, 200); in.left = false;
        int lock_l = (fabsf(g.cam_x - 2816.0f) < 0.01f && fabsf(g.p.x - 3008.0f) < 1.0f && g.warp_room == 1);
        in.right = true; step(&g, in, 200); in.right = false;
        int lock_r = (fabsf(g.cam_x - 2816.0f) < 0.01f && fabsf(g.p.x - 3028.0f) < 1.0f && g.warp_room == 1);
        printf("TEST 1-2 warp lock: left=%d right=%d cam=%.0f x=%.0f\n", lock_l, lock_r, g.cam_x, g.p.x);
        if (lock_l && lock_r) pass++; else fail++;
        /* warp pipes: reach the warp room along the ceiling, stand on top of a pipe (top row
         * 8, y = 160), press Down: VerticalPipeEntry (no crouch for big Mario) sinks 1 px/frame
         * for 48 frames, then the world picked by HandlePipeEntry loads its first level with
         * the WORLD card; status/power are kept */
        int warp_ok = 1;
        for (int pi = 0; pi < 3; pi++) {
            static const int pipe_col[3] = { 178, 182, 186 };
            static const int want_world[3] = { 4, 3, 2 }; /* WarpZoneNumbers 4, 3, 2 */
            game_init(&g); memset(&in, 0, sizeof(in));
            game_start(&g, 1, 1, 2); step(&g, in, 125);
            memset(g.enemies, 0, sizeof(g.enemies));
            g.p.power = 1; g.score[0] = 1200; g.coins[0] = 7;
            g.p.x = 2580.0f; g.p.y = 32.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
            g.cam_x = 2468.0f;
            in.right = true;
            int entered = 0;
            for (int f = 0; f < 400 && !entered; f++) {
                game_tick(&g, in);
                if (g.warp_room == 1 && g.p.on_ground && g.p.x >= 2974.0f && g.p.y > 100.0f) entered = 1;
            }
            in.right = false;
            int room_state_ok = (entered && g.warp_zone == 4 && fabsf(g.cam_x - 2816.0f) < 0.01f &&
                                 g.p.power == 1 && g.score[0] == 1200 && g.coins[0] == 7);
            float px = (float)(pipe_col[pi] * TS + 14);
            g.p.x = px; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.ride = 0; g.p.crouch = 0;
            step(&g, in, 2);
            in.down = true; step(&g, in, 2); in.down = false;
            int sinking = (g.pipe_scene == 4 && g.warp_pipe_idx == pi && !g.p.crouch);
            float y0 = g.p.y;
            step(&g, in, 10);
            int sink_ok = sinking && g.pipe_scene == 4 && fabsf(g.p.y - (y0 + 10.0f)) < 0.01f;
            int done = 0, warp_frames = 0;
            for (int f = 0; f < 80 && !done; f++) { game_tick(&g, in); warp_frames++; if (g.world == want_world[pi]) done = 1; }
            int target_ok = (done && g.level == 1 && g.level_index == (want_world[pi] - 1) * 4 && g.mode == GM_INTRO &&
                             g.warp_zone == 0 && g.warp_room == 0 && g.warp_pipe_idx == 0 &&
                             g.p.power == 1 && g.score[0] == 1200 && g.coins[0] == 7 && g.time_left == 400);
            int card_frames = g.mode_timer;
            step(&g, in, 115);
            int play_ok = (g.mode == GM_PLAY && g.lvl &&
                           g.lvl->grid_off == LEVELS[(want_world[pi] - 1) * 4].grid_off);
            if (!(room_state_ok && sink_ok && target_ok && play_ok)) warp_ok = 0;
            printf("TEST 1-2 warp pipe %d (col %d): room=%d sink=%d target=%d play=%d frames=%d card=%d now=%d-%d power=%d\n",
                   pi, pipe_col[pi], room_state_ok, sink_ok, target_ok, play_ok, warp_frames, card_frames,
                   g.world, g.level, g.p.power);
        }
        if (warp_ok) pass++; else fail++;
    }

    /* ---- 1-2 bonus coin room: first vertical pipe (col 103, top row 8 = y 160) -> room 1 of
     * the shared underground bonus area (area 66, entrance page 2 = columns 32..47, cam 512)
     * -> sideways exit pipe (columns 45..47, rows 9..10, x = 720) -> back to 1-2 at page 7
     * (cam 1792), emerging from the short pipe at columns 115-116 (top row 9 = y 176) ---- */
    {
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        int npipes = g.n_enter_pipes;
        int pipe_ok = (npipes == 1 && g.enter_pipes[0].col == 103 && g.enter_pipes[0].row == 8 &&
                       g.enter_pipes[0].room == 1);
        g.p.power = 1; g.score[0] = 500; g.coins[0] = 3;
        g.p.x = 1655.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.crouch = 0;
        g.cam_x = 1543.0f; /* p.x - 112 */
        step(&g, in, 2);
        in.down = true; step(&g, in, 2); in.down = false;
        int sink_ok = (g.pipe_scene == 4 && g.p.behind_bg == 1 && !g.p.crouch && g.pipe_timer == 47);
        float y0 = g.p.y;
        step(&g, in, 10);
        int sink_ok2 = sink_ok && g.pipe_scene == 4 && fabsf(g.p.y - (y0 + 10.0f)) < 0.01f;
        int in_room = 0;
        for (int f = 0; f < 80 && !in_room; f++) { game_tick(&g, in); if (g.lvl && g.lvl->grid_off == BONUS_LEVEL_12.grid_off) in_room = 1; }
        int room_ok = (in_room && fabsf(g.cam_x - 512.0f) < 0.01f && fabsf(g.cam_max_x - 512.0f) < 0.01f &&
                       fabsf(g.p.x - 538.0f) < 0.01f && fabsf((g.p.y + 30.0f) - 64.0f) < 0.01f &&
                       g.pipe_scene == 0 && g.world == 1 && g.level == 2 && g.level_index == 1 &&
                       g.p.power == 1 && g.score[0] == 500 && g.coins[0] == 3 && !g.has_flag &&
                       g.warp_zone == 0 && g.warp_room == 0);
        int mouth_solid = 1;
        for (int cc = 45; cc <= 47; cc++)
            for (int rr = 9; rr <= 10; rr++)
                if (!game_cell_solid(&g, cc, rr)) mouth_solid = 0;
        int coin_cells = (g.cell[35 * MAX_ROWS + 10] == CT_COIN && g.cell[43 * MAX_ROWS + 10] == CT_COIN &&
                          g.cell[36 * MAX_ROWS + 6] == CT_COIN && g.cell[44 * MAX_ROWS + 7] == CT_COIN_BRICK &&
                          g.cell[47 * MAX_ROWS + 0] != CT_EMPTY);
        /* drop onto the floor (feet 208) in the top-left corner, then run right: collect the 9
           floor coins (cols 35..43, row 10), the bricks platform (row 7) stays overhead, and
           walk into the sideways exit pipe at x = 720 */
        step(&g, in, 45);
        int landed = (g.p.on_ground && fabsf((g.p.y + 30.0f) - 208.0f) < 0.01f && fabsf(g.p.x - 538.0f) < 0.01f);
        in.right = true;
        int trig_f = 0, leave_f = 0, scene_bad = 0;
        for (int f = 1; f <= 300 && !leave_f; f++) {
            game_tick(&g, in);
            if (!trig_f && g.pipe_scene == 5) { trig_f = f; if (!g.p.behind_bg) scene_bad = 1; }
            if (trig_f && g.pipe_scene == 5 && g.p.x > 722.5f) scene_bad = 1;
            if (trig_f && g.pipe_scene == 0) scene_bad = 1; /* 1-2 must not load before the timer ends */
            if (g.lvl && g.lvl->grid_off == LEVELS[1].grid_off) leave_f = f;
        }
        in.right = false;
        int coins_ok = (g.coins[0] == 3 + 9);
        int exit_ok = (trig_f > 0 && leave_f - trig_f == 52 && !scene_bad);
        int back_ok = (leave_f > 0 && fabsf(g.cam_x - 1792.0f) < 0.01f && fabsf(g.p.x - 1850.0f) < 0.01f &&
                       fabsf((g.p.y + 30.0f) - 272.0f) < 0.01f && g.p.behind_bg == 1 && g.pipe_scene == 8 &&
                       g.level_index == 1 && g.world == 1 && g.level == 2 && g.p.power == 1 &&
                       g.score[0] > 500 && g.coins[0] == 12 && g.time_left > 0);
        /* rising out of the short pipe at columns 115-116 (top row 9: feet 176): halfway up
           after 48 frames (feet 224), fully out after 96 (feet 176, on_ground, behind_bg 0);
           the goomba at x = 1808 (column 113) is skipped, the piranha of this pipe (x = 1848)
           is there (hidden while Mario stands on the pipe, emerges after he leaves); the
           piranha of the pipe at column 109 (x = 1752, left of the screen) is skipped */
        step(&g, in, 48);
        int back_mid = (g.pipe_scene == 8 && g.p.behind_bg == 1 && fabsf((g.p.y + 30.0f) - 224.0f) < 0.01f);
        step(&g, in, 48);
        int back_done = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 &&
                         fabsf((g.p.y + 30.0f) - 176.0f) < 0.01f && fabsf(g.p.x - 1850.0f) < 0.01f);
        int goomba_n = 0, pir_ok = 0;
        for (int i = 0; i < g.nspawns; i++) {
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (g.spawns[i].type == EN_PIRANHA && sx == 1752) pir_ok = g.spawn_done[i] ? 0 : 1; /* must be skipped */
        }
        for (int i = 0; i < MAX_ENEMIES; i++) {
            if (!g.enemies[i].active) continue;
            if (g.enemies[i].type == EN_GOOMBA) goomba_n++;
            if (g.enemies[i].type == EN_PIRANHA && fabsf(g.enemies[i].base_x - 1848.0f) < 0.01f) {
                pir_ok = 1;
                if (g.enemies[i].state != 0) pir_ok = 0; /* hidden while on the pipe */
            }
        }
        printf("TEST 1-2 bonus: pipes=%d(%d,%d,r%d) sink=%d room=%d (cam=%.0f x=%.0f feet=%.0f) mouth=%d cells=%d landed=%d coins=%d trig=%d leave=%d(+-%d) bad=%d back=%d mid=%d done=%d goomba=%d pir_ok=%d\n",
               npipes, g.enter_pipes[0].col, g.enter_pipes[0].row, g.enter_pipes[0].room, sink_ok2, room_ok,
               512.0f, g.p.x, g.p.y + 30.0f, mouth_solid, coin_cells, landed, g.coins[0], trig_f, leave_f,
               leave_f - trig_f, scene_bad, back_ok, back_mid, back_done, goomba_n, pir_ok);
        if (pipe_ok && sink_ok2 && room_ok && mouth_solid && coin_cells && landed && coins_ok && exit_ok &&
            back_ok && back_mid && back_done && goomba_n == 0 && pir_ok) pass++; else fail++;
        /* leave the pipe to the right: the piranha plant of the column-115 pipe emerges behind */
        int pir_risen = 0;
        for (int f = 0; f < 120 && !pir_risen; f++) {
            memset(&in, 0, sizeof(in));
            in.right = true; in.b = true; in.a = ((f % 24) < 14);
            game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++)
                if (g.enemies[i].active && g.enemies[i].type == EN_PIRANHA && g.enemies[i].state > 0) pir_risen = 1;
        }
        printf("TEST 1-2 bonus return: piranha emerges after leaving the pipe=%d x=%.0f\n", pir_risen, g.p.x);
        if (pir_risen) pass++; else fail++;
    }

    /* ---- 1-2 group enemies + lifts (HandleGroupEnemies / LargeLiftUp+Down) ------------ */
    {
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        /* group object at x=1632 (3 goombas): skip every earlier spawn record so only it is
           pending; the camera at 1329 puts the extended right boundary (cam+303) past 1632 */
        for (int i = 0; i < g.nspawns; i++) {
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (sx < 1632) g.spawn_done[i] = 1;
        }
        g.p.x = 1440.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 1329.0f;
        step(&g, in, 1);
        int grp_n = 0, grp_pipe = 0, grp_pos = 0;
        for (int i = 0; i < MAX_ENEMIES; i++) {
            Enemy *e = &g.enemies[i];
            if (!e->active || e->type != EN_GOOMBA) continue;
            grp_n++;
            int k = grp_n - 1;
            /* spawned at ScreenRight (cam+255) + 24*k and already walking left (0.5 px/frame) */
            if (fabsf(e->x - (1329.0f + 255.0f + 24.0f * (float)k)) > 1.0f) grp_pos = 0;
            else if (k == 0) grp_pos = 1;
            /* the old bug: the JSON x of the 2nd goomba (1656) lies inside the pipe at cols 103-104 */
            if (e->x + 14.0f > 1648.0f && e->x < 1680.0f) grp_pipe++;
        }
        /* the 3 goombas walk left in the next frames (nobody is stuck inside the pipe) */
        step(&g, in, 10);
        int grp_left = 1;
        for (int i = 0; i < MAX_ENEMIES; i++) {
            Enemy *e = &g.enemies[i];
            if (e->active && e->type == EN_GOOMBA && e->vx >= 0.0f) grp_left = 0;
        }
        printf("TEST 1-2 group: n=%d pos=%d pipe=%d left=%d\n", grp_n, grp_pos, grp_pipe, grp_left);
        if (grp_n == 3 && grp_pos == 1 && grp_pipe == 0 && grp_left) pass++; else fail++;

        /* down-lifts ($27 at x=2224, y=112 and 208) spawn when the camera reaches 1921,
           only descend at 15/16 px per frame (y=112 -> 127, y=208 -> 223 in 16 frames),
           wrap around endlessly (Enemy_Y_Position is one byte: 255 -> 0 at the top, so after
           160 frames y = 6 and 102 again) and are erased only when 72 px past the left
           screen edge (OffscreenBoundsCheck) */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        int lifts_at_start = 0;
        for (int i = 0; i < 8; i++) if (g.platforms[i].active) lifts_at_start++;
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++) {
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (sx < 2200) g.spawn_done[i] = 1;
        }
        g.p.x = 2040.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 1921.0f;
        step(&g, in, 1);
        int down_n = 0, down_mode = 0, down_x = 0, down_y0 = 0, down_y1 = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            down_n++;
            if (pl->mode == 3 && fabsf(pl->x - 2236.0f) < 0.01f) down_mode++;
            if (pl->y < 150.0f) { down_y0 = (int)pl->y; down_x = (int)pl->x; } else down_y1 = (int)pl->y;
        }
        step(&g, in, 16);
        int d0 = 0, d1 = 0, dn = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            dn++;
            if (pl->y < 150.0f) d0 = (int)pl->y; else d1 = (int)pl->y;
        }
        /* down: y=112 -> 127 and 208 -> 223 after 16 frames; monotonic (20 more frames: keep
           going down, the lower one leaves the screen and is erased) */
        int down_ok = (lifts_at_start == 0 && down_n == 2 && down_mode == 2 && down_x == 2236 &&
                       down_y0 == 112 && down_y1 == 208 && dn == 2 && d0 == 127 && d1 == 223);
        step(&g, in, 20);
        int d0b = 0, d1b = 0, dnb = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            dnb++;
            if (pl->y < 150.0f) d0b = (int)pl->y; else d1b = (int)pl->y;
        }
        int down_only = (dnb == 2 && d0b > d0 && d1b > d1);
        /* endless: after 160 frames from the spawn the lifts have gone off the bottom and
           wrapped around to the top: y = (112 + 150) & 0xFF = 6 and (208 + 150) & 0xFF = 102 */
        step(&g, in, 124);
        int dw0 = -1, dw1 = -1, dnw = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            dnw++;
            if (pl->base_y < 150.0f) dw0 = (int)pl->y; else dw1 = (int)pl->y;
        }
        int down_wrap = (dnw == 2 && dw0 == 6 && dw1 == 102);
        /* OffscreenBoundsCheck: 72 px behind the left screen edge (2236 < cam - 72 -> cam > 2308) */
        g.cam_x = 2310.0f;
        game_tick(&g, in);
        int dn_after = 0, up_after = 0;
        for (int i = 0; i < 8; i++) {
            if (!g.platforms[i].active) continue;
            if (g.platforms[i].mode == 3) dn_after++;
            if (g.platforms[i].mode == 4) up_after++;
        }
        int down_erase = (dn_after == 0 && up_after == 2); /* the up-lifts (x=2476) spawned at cam 2310 */
        printf("TEST 1-2 lifts down: start=%d spawn=%d mode=%d x=%d y=%d/%d t16=%d/%d t36=%d/%d wrap=%d/%d erase=%d (down=%d up=%d) ok=%d\n",
               lifts_at_start, down_n, down_mode, down_x, down_y0, down_y1, d0, d1, d0b, d1b, dw0, dw1,
               down_erase, dn_after, up_after, down_ok && down_only && down_wrap && down_erase);
        if (down_ok && down_only && down_wrap && down_erase) pass++; else fail++;

        /* up-lifts ($26 at x=2464, y=16 and 144) spawn when the camera reaches 2161, only rise
           at 15/16 px per frame (16 frames: y=16 -> 1, y=144 -> 129), and carry the player */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++) {
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            if (sx < 2400) g.spawn_done[i] = 1;
        }
        g.p.x = 2273.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2161.0f;
        step(&g, in, 1);
        int up_n = 0, up_mode = 0, up_y0 = 0, up_y1 = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            up_n++;
            if (pl->mode == 4 && fabsf(pl->x - 2476.0f) < 0.01f) up_mode++;
            if (pl->base_y < 100.0f) up_y0 = (int)pl->y; else up_y1 = (int)pl->y;
        }
        /* drop the player onto the second up-lift (top at y=144, x 2476..2524) */
        g.p.x = 2490.0f; g.p.y = 100.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.p.ride = 0;
        int ride = 0; float ry_a = 0, ry_b = 0;
        for (int f = 0; f < 30; f++) {
            game_tick(&g, in);
            if (g.p.ride > 0 && !ride) { ride = g.p.ride; ry_a = g.p.y + 16.0f; }
        }
        ry_b = g.p.y + 16.0f;
        int u0 = 0, u1 = 0, un = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            un++;
            if (pl->base_y < 100.0f) u0 = (int)pl->y; else u1 = (int)pl->y;
        }
        /* 30 frames after spawning (8-bit Enemy_Y_Position: Y = start - frames + carries):
           the first lift 16 - 30 + 1 = -13 & 0xFF = 243 (already wrapped to the bottom), the
           second 144 - 30 + 1 = 115; the player stands on the second lift with his feet on its
           top (g.p.y + 16 == pl->y) */
        int feet_on_lift = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (pl->active && fabsf(pl->y - (g.p.y + 16.0f)) < 0.01f) feet_on_lift = 1;
        }
        int up_ok = (up_n == 2 && up_mode == 2 && up_y0 == 16 && up_y1 == 144 && un == 2 &&
                     u0 == 243 && u1 == 115 && ride != 0 && g.p.on_ground == 1 && feet_on_lift &&
                     ry_b < ry_a - 10.0f && fabsf(ry_b - 115.0f) < 0.01f);
        /* endless: the lifts have no bottom/top end — they wrap around (8-bit Y).  The second
           lift (the one the player rides, starting at y = 144) reaches the top and wraps to
           255 at frame 154 after the spawn: CheckPlayerVertical stops the carry (box top
           255 - 32 = 223 >= 208), so the player is dropped off the lift and falls to his
           death while the lift keeps cycling. */
        int detach_f = -1, detach_y = -1;
        for (int f = 1; f <= 200; f++) {
            game_tick(&g, in);
            if (g.p.ride == 0) {
                detach_f = f;
                detach_y = (int)g.platforms[1].y;
                break;
            }
        }
        int dropped = (detach_f > 100 && detach_f < 140 && g.p.on_ground == 0 && g.p.ride == 0 &&
                       detach_y == 255);
        /* 6 frames later (160 moves since the spawn: 30 + 124 + 6): lifts at (16-160+10)&255 =
           122 and (144-160+10)&255 = 250, both still active, the player falling (not on the lift) */
        step(&g, in, 6);
        int uw0 = -1, uw1 = -1, unw = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            unw++;
            if (pl->base_y < 100.0f) uw0 = (int)pl->y; else uw1 = (int)pl->y;
        }
        int up_wrap = (unw == 2 && uw0 == 122 && uw1 == 250 && g.p.on_ground == 0 && g.p.ride == 0 && g.p.vy > 0.0f);
        printf("TEST 1-2 lifts up: spawn=%d mode=%d y=%d/%d t30=%d/%d ride=%d feet=%.0f->%.0f lift=%d detach_f=%d detach_y=%d t160=%d/%d ok=%d\n",
               up_n, up_mode, up_y0, up_y1, u0, u1, ride, ry_a, ry_b, feet_on_lift, detach_f, detach_y, uw0, uw1,
               up_ok && dropped && up_wrap);
        if (up_ok && dropped && up_wrap) pass++; else fail++;
    }

    /* ---- 1-2 passability: scripted Mario crosses both pits on the endless lifts ------------
     * Because the lifts wrap around endlessly (like the original) the player can always wait
     * for the next lift: pit 1 (down-lifts at x = 2236) — run off the left ledge (col 137, top
     * 144) onto a descending lift, immediately jump right onto the higher ledge (col 145, top
     * 128); pit 2 (up-lifts at x = 2476) — short hop from the low floor (col 151-152, top 208)
     * onto a lift rising from below, ride it up to the exit tower top (col 160, y = 160) and
     * jump onto it. */
    {
        /* --- pit 1 --- */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_UP && g.spawns[i].type != EN_LIFT_DOWN) g.spawn_done[i] = 1;
        g.p.x = 2050.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 1938.0f;
        step(&g, in, 1); /* down-lifts spawn at y = 112 / 208 */
        /* Mario on the left ledge of pit 1 */
        g.p.x = 2180.0f; g.p.y = 144.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2068.0f;
        int go1 = 0, rode1 = 0, jump1 = 0, pit1 = 0, pit1_f = 0;
        for (int f = 0; f < 1500 && !pit1; f++) {
            memset(&in, 0, sizeof(in));
            float top_down = 999.0f;
            for (int i = 0; i < 8; i++) {
                Platform *pl = &g.platforms[i];
                if (pl->active && pl->mode == 3 && pl->y < top_down) top_down = pl->y;
            }
            if (g.p.ride > 0 && g.p.on_ground) {
                rode1 = 1;
                in.right = true; in.b = true;
                in.a = (jump1 < 26);
                jump1++;
            } else if (rode1) {
                in.right = true; in.b = true;
                in.a = (jump1 < 26);
                jump1++;
            } else if (!go1) {
                /* wait for a descending lift to come down to just above the ledge top */
                if (top_down >= 148.0f && top_down <= 154.0f) go1 = 1;
            } else {
                in.right = true; in.b = true;
            }
            game_tick(&g, in);
            if (go1 && !rode1 && g.p.y > 240.0f) break;
            if (rode1 && g.p.on_ground && fabsf((g.p.y + 16.0f) - 128.0f) < 0.5f && g.p.x >= 2316.0f) {
                pit1 = 1; pit1_f = f;
            }
        }
        printf("TEST 1-2 bot pit1: rode=%d crossed=%d f=%d x=%.0f feet=%.0f cam=%.0f\n",
               rode1, pit1, pit1_f, g.p.x, g.p.y + 16.0f, g.cam_x);
        if (rode1 && pit1) pass++; else fail++;

        /* --- pit 2: from the low floor (col 151-152) onto the exit tower (col 160, top 160) --- */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_UP && g.spawns[i].type != EN_LIFT_DOWN) g.spawn_done[i] = 1;
        g.p.x = 2424.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2312.0f;
        step(&g, in, 1); /* up-lifts spawn at y = 16 / 144 */
        int go2 = 0, hop2 = -1, rode2 = 0, jump2 = 0, pit2 = 0, pit2_f = 0, landed2 = 0;
        for (int f = 0; f < 2000 && !pit2; f++) {
            memset(&in, 0, sizeof(in));
            /* a lift rising from below the screen: its top is near the floor (y 186..202) */
            int catchable = 0;
            for (int i = 0; i < 8; i++) {
                Platform *pl = &g.platforms[i];
                if (pl->active && pl->mode == 4 && pl->y >= 186.0f && pl->y <= 202.0f) catchable = 1;
            }
            if (rode2) {
                /* ride the lift up; once its top gets near the tower top (y = 160) jump right */
                in.right = true; in.b = true;
                if (g.p.ride > 0 && g.p.on_ground && !jump2) {
                    Platform *pl = &g.platforms[g.p.ride - 1];
                    if (pl->active && pl->y <= 150.0f) jump2 = 1;
                }
                if (jump2) {
                    /* A held for the jump, then brake in the air so the longer original
                     * running jump (class 3/4: -5 initial speed, 57 air frames) lands on the
                     * tower top at x ~ 2598 instead of overshooting onto the col-166 wall. */
                    in.a = (jump2 < 28);
                    in.right = (g.p.x < 2580.0f); in.left = !in.right; in.b = in.right;
                    jump2++;
                }
            } else if (hop2 >= 0) {
                /* full jump towards the rising lift */
                in.right = true; in.b = true;
                in.a = (hop2 < 40);
                hop2++;
                if (g.p.ride > 0 && g.p.on_ground) { rode2 = 1; landed2 = f; jump2 = 0; }
                if (g.p.y > 240.0f) break;
            } else if (!go2) {
                if (catchable) go2 = 1;
            } else {
                in.right = true; in.b = true;
                in.a = true; /* start the jump */
                hop2 = 1;
            }
            game_tick(&g, in);
            if (rode2 && g.p.ride == 0 && g.p.on_ground && fabsf((g.p.y + 16.0f) - 160.0f) < 0.5f && g.p.x >= 2556.0f) {
                pit2 = 1; pit2_f = f;
            }
        }
        printf("TEST 1-2 bot pit2: rode=%d crossed=%d f=%d landed_f=%d x=%.0f feet=%.0f cam=%.0f\n",
               rode2, pit2, pit2_f, landed2, g.p.x, g.p.y + 16.0f, g.cam_x);
        if (rode2 && pit2) pass++; else fail++;

        /* --- full secret route to the warp zone: low floor -> up-lift -> ride to the top of
         * the screen -> jump right onto the brick ceiling (row 0, top y = 32) -> run right
         * along the ceiling above the exit tower -> camera reaches 2816 (banner, numbers,
         * piranhas killed, ScrollLock) -> drop through the ceiling gap (columns 186..188)
         * into the warp room --- */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 1, 2); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++) {
            const EnemyDef *d = &g.spawns[i];
            int sx = (int)d->xlo | ((int)d->xhi << 8);
            int lift = (d->type == EN_LIFT_UP || d->type == EN_LIFT_DOWN);
            int warp_piranha = (d->type == EN_PIRANHA && sx >= 2800);
            if (!lift && !warp_piranha) g.spawn_done[i] = 1;
        }
        g.p.x = 2424.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2312.0f;
        step(&g, in, 1);
        /* st: 0 wait for a lift near the floor, 1 hop (full jump right), 2 ride (brake, stand),
         * 3 jump right off the lift at the top, 4 on the ceiling running right / in the room */
        int st = 0, ts = 0, s_ceil_f = 0, s_arm_f = 0, s_room_f = 0;
        int s_ceil_x = 0, s_arm_cam = 0, s_pir = -1, s_lift_f = 0;
        for (int f = 1; f <= 1600 && !s_room_f; f++) {
            memset(&in, 0, sizeof(in));
            if (st == 0) {
                int catchable = 0;
                for (int i = 0; i < 8; i++) {
                    Platform *pl = &g.platforms[i];
                    if (pl->active && pl->mode == 4 && pl->y >= 186.0f && pl->y <= 202.0f) catchable = 1;
                }
                if (catchable) { st = 1; ts = 0; in.right = true; in.b = true; in.a = true; }
            } else if (st == 1) {
                in.right = true; in.b = true; in.a = (ts < 40);
            } else if (st == 2) {
                /* riding up: brake the landing momentum, then stand still */
                if (g.p.vx > 0.2f) in.left = true;
                Platform *pl = &g.platforms[g.p.ride > 0 ? g.p.ride - 1 : 0];
                if (g.p.on_ground && g.p.ride > 0 && pl->active && pl->y <= 40.0f && pl->y >= 12.0f) {
                    st = 3; ts = 0; g.p.prev_a = 0; /* clear A edge for the jump */
                }
            } else if (st == 3) {
                in.right = true; in.b = true; in.a = (ts < 32);
            } else {
                in.right = true; in.b = true;
            }
            game_tick(&g, in);
            ts++;
            if (st == 1) {
                if (g.p.on_ground && g.p.ride > 0) { st = 2; ts = 0; s_lift_f = f; }
                else if (ts > 80 || g.p.y > 240.0f) break; /* missed the lift */
            } else if (st == 3 && ts > 3 && g.p.on_ground) {
                if (fabsf((g.p.y + 16.0f) - 32.0f) < 0.5f) { st = 4; s_ceil_f = f; }
                else break; /* landed somewhere else (tower top / lift) */
            } else if (st == 4) {
                if (s_arm_f == 0 && g.warp_zone == 4) {
                    s_arm_f = f; s_arm_cam = (int)g.cam_x; s_pir = 0;
                    for (int i = 0; i < MAX_ENEMIES; i++)
                        if (g.enemies[i].active && g.enemies[i].type == EN_PIRANHA) s_pir++;
                    for (int i = 0; i < g.nspawns; i++)
                        if (g.spawns[i].type == EN_PIRANHA && !g.spawn_done[i]) s_pir++;
                } else if (s_arm_f == 0 && !g.p.on_ground && g.p.y > 60.0f) {
                    break; /* fell off the ceiling before the camera reached the warp room */
                }
                if (s_arm_f > 0 && g.p.on_ground && g.p.y > 100.0f && g.p.x >= 2974.0f) {
                    s_room_f = f; s_ceil_x = (int)g.p.x;
                }
            }
        }
        int route_ok = (s_ceil_f > 0 && s_arm_f > s_ceil_f && s_room_f > s_arm_f &&
                        s_arm_cam == 2816 && s_pir == 0 && g.warp_zone == 4 && g.warp_room == 1 &&
                        fabsf(g.cam_x - 2816.0f) < 0.01f && g.lvl && g.lvl->grid_off == LEVELS[1].grid_off &&
                        s_ceil_x >= 2974 && s_ceil_x <= 3030);
        printf("TEST 1-2 bot ceiling route: lift_f=%d ceiling_f=%d arm_f=%d cam=%d pir=%d room_f=%d x=%d feet=%.0f cam=%.0f warp=%d/%d ok=%d\n",
               s_lift_f, s_ceil_f, s_arm_f, s_arm_cam, s_pir, s_room_f, s_ceil_x, g.p.y + 16.0f, g.cam_x,
               g.warp_zone, g.warp_room, route_ok);
        if (route_ok) pass++; else fail++;
    }

    /* ---- 2-4 / 5-4 small lifts ($2b/$2c -> EN_LIFT_SMALL_UP / EN_LIFT_SMALL_DOWN) ---- */
    {
        /* data: both 2-4 and 5-4 carry id 43 at (1360,160) and id 44 at (1408,160); gen_assets
           maps them to the small lifts (not to $25 EN_PLATFORM_V) */
        int data_ok = 1;
        static const int SLV[2] = { 7, 19 };
        for (int q = 0; q < 2; q++) {
            const LevelDef *lv = &LEVELS[SLV[q]];
            int upx = -1, dnx = -1, vplat = 0;
            for (int k = 0; k < lv->en_count; k++) {
                const EnemyDef *e = &LEVEL_ENEMIES[lv->en_start + k];
                int x = (int)e->xlo | ((int)e->xhi << 8);
                if (e->type == EN_LIFT_SMALL_UP) upx = x;
                else if (e->type == EN_LIFT_SMALL_DOWN) dnx = x;
                else if (e->type == EN_PLATFORM_V) vplat++;
            }
            if (upx != 1360 || dnx != 1408 || vplat != 0) data_ok = 0;
        }
        printf("TEST 2-4/5-4 small lift data: ok=%d\n", data_ok);
        if (data_ok) pass++; else fail++;

        /* spawn + motion: the enemy stream spawns both small lifts when the extended right
           screen edge reaches their data X; CommonSmallLift adds 12 px to X, w=24, h=6;
           PlatLiftUp rises, PlatLiftDown descends 15/16 px per frame and wraps 8-bit */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 2, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        int nu = 0, nd = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type == EN_LIFT_SMALL_UP) nu++;
            else if (g.spawns[i].type == EN_LIFT_SMALL_DOWN) nd++;
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        }
        g.p.x = 1200.0f; g.p.y = 144.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.ride = 0;
        g.cam_x = 1120.0f;
        step(&g, in, 1);
        Platform *su = NULL, *sd = NULL; int nact = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active) continue;
            nact++;
            if (pl->small && pl->kind == EN_LIFT_SMALL_UP) su = pl;
            if (pl->small && pl->kind == EN_LIFT_SMALL_DOWN) sd = pl;
        }
        int spawn_ok = (nu == 1 && nd == 1 && nact == 2 && su && sd &&
                        su->mode == 4 && sd->mode == 3 &&
                        fabsf(su->x - 1372.0f) < 0.01f && fabsf(sd->x - 1420.0f) < 0.01f &&
                        fabsf(su->y - 160.0f) < 0.01f && fabsf(sd->y - 160.0f) < 0.01f &&
                        su->w == 24 && sd->w == 24 && su->h == 6 && sd->h == 6 &&
                        su->small == 1 && sd->small == 1 && su->col_flag == 0 && sd->col_flag == 0);
        step(&g, in, 16);
        float y16u = su ? su->y : -1.0f, y16d = sd ? sd->y : -1.0f;
        int y16_ok = (su && sd && fabsf(y16u - 145.0f) < 0.01f && fabsf(y16d - 175.0f) < 0.01f);
        step(&g, in, 144);
        int wrap_ok = (su && sd && su->active && sd->active &&
                       fabsf(su->y - 10.0f) < 0.01f && fabsf(sd->y - 54.0f) < 0.01f);
        printf("TEST 2-4 small lifts: spawns=%d/%d at(%.0f/%.0f,%.0f) w=%d h=%d t16=%.0f/%.0f t160=%.0f/%.0f ok=%d\n",
               nu, nd, su ? su->x : -1.0f, sd ? sd->x : -1.0f, su ? su->y : -1.0f,
               su ? su->w : -1, su ? su->h : -1, y16u, y16d, su ? su->y : -1.0f, sd ? sd->y : -1.0f,
               spawn_ok && y16_ok && wrap_ok);
        if (spawn_ok && y16_ok && wrap_ok) pass++; else fail++;

        /* 5-4 shares the 2-4 layout: both small lifts spawn at the same places */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 5, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        int nu5 = 0, nd5 = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type == EN_LIFT_SMALL_UP) nu5++;
            else if (g.spawns[i].type == EN_LIFT_SMALL_DOWN) nd5++;
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        }
        g.p.x = 1200.0f; g.p.y = 144.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.ride = 0;
        g.cam_x = 1120.0f;
        step(&g, in, 1);
        int sp5 = 0, pos5 = 0;
        for (int i = 0; i < 8; i++) {
            Platform *pl = &g.platforms[i];
            if (!pl->active || !pl->small) continue;
            sp5++;
            if ((pl->kind == EN_LIFT_SMALL_UP && fabsf(pl->x - 1372.0f) < 0.01f && pl->mode == 4) ||
                (pl->kind == EN_LIFT_SMALL_DOWN && fabsf(pl->x - 1420.0f) < 0.01f && pl->mode == 3)) pos5++;
        }
        printf("TEST 5-4 small lifts: spawns=%d/%d active=%d pos=%d ok=%d\n", nu5, nd5, sp5, pos5,
               nu5 == 1 && nd5 == 1 && sp5 == 2 && pos5 == 2);
        if (nu5 == 1 && nd5 == 1 && sp5 == 2 && pos5 == 2) pass++; else fail++;

        /* ride on the upper box (flag 2 -> offset $00): land on the rising up-lift, follow it
           up, then drop off when the box goes above the status bar (Y < $20) */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 2, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        g.p.x = 1200.0f; g.p.y = 144.0f; g.p.on_ground = 1; g.p.ride = 0; g.p.vx = 0; g.p.vy = 0;
        g.cam_x = 1120.0f;
        step(&g, in, 1);
        int ui = -1;
        for (int i = 0; i < 8; i++)
            if (g.platforms[i].active && g.platforms[i].kind == EN_LIFT_SMALL_UP) ui = i;
        int up_land = -1; float up_feet = 0, up_y0 = 0, up_y20 = 0; int up_flag = 0, up_hold_ok = 0;
        int up_rel_f = -1, up_rel_y = -1, up_rel_flag = -1;
        if (ui >= 0) {
            Platform *pl = &g.platforms[ui];
            g.cam_x = 1180.0f;
            g.p.x = 1380.0f; g.p.y = 120.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.p.ride = 0;
            for (int f = 0; f < 60; f++) {
                game_tick(&g, in);
                if (g.p.ride == ui + 1 && g.p.on_ground) {
                    up_land = f; up_feet = g.p.y + 16.0f; up_y0 = pl->y; up_flag = pl->col_flag;
                    break;
                }
            }
            if (up_land >= 0 && up_flag == 2 && fabsf(up_feet - up_y0) < 0.01f) {
                int ok30 = 1;
                for (int f = 0; f < 30; f++) {
                    game_tick(&g, in);
                    if (g.p.ride != ui + 1 || g.p.on_ground != 1 || pl->col_flag != 2 ||
                        fabsf((g.p.y + 16.0f) - pl->y) > 0.01f) ok30 = 0;
                }
                up_y20 = pl->y;
                up_hold_ok = ok30 && up_y20 < up_y0 - 20.0f;
            }
            if (up_hold_ok) {
                for (int f = 0; f < 220; f++) {
                    game_tick(&g, in);
                    if (g.p.ride == 0) {
                        up_rel_f = f; up_rel_y = (int)pl->y; up_rel_flag = pl->col_flag;
                        break;
                    }
                }
            }
        }
        int up_ok = (ui >= 0 && up_land >= 0 && up_flag == 2 && up_hold_ok &&
                     up_rel_f > 0 && up_rel_y < 32 && up_rel_flag == 0 && g.p.on_ground == 0);
        printf("TEST 2-4 small lift up ride: land_f=%d flag=%d feet=%.0f y=%.0f->%.0f hold=%d rel_f=%d rel_y=%d ok=%d\n",
               up_land, up_flag, up_feet, up_y0, up_y20, up_hold_ok, up_rel_f, up_rel_y, up_ok);
        if (up_ok) pass++; else fail++;

        /* ride on the lower box (flag 1 -> offset $80): land on the lower box of the
           descending down-lift at (160+$80)&$ff = 32, follow it down, then drop off when the
           box reaches $f0 = 240 (box top $d0 = 208, CheckPlayerVertical) */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 2, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        g.p.x = 1200.0f; g.p.y = 144.0f; g.p.on_ground = 1; g.p.ride = 0; g.p.vx = 0; g.p.vy = 0;
        g.cam_x = 1120.0f;
        step(&g, in, 1);
        int di = -1;
        for (int i = 0; i < 8; i++)
            if (g.platforms[i].active && g.platforms[i].kind == EN_LIFT_SMALL_DOWN) di = i;
        int dn_land = -1, dn_flag = 0, dn_ok = 0, dn_rel_f = -1, dn_rel_y = -1;
        float dn_feet = 0, dn_top = 0, dn_feet20 = 0, dn_top20 = 0;
        if (di >= 0) {
            Platform *pl = &g.platforms[di];
            g.cam_x = 1180.0f;
            g.p.x = 1428.0f; g.p.y = 0.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; g.p.ride = 0;
            for (int f = 0; f < 60; f++) {
                game_tick(&g, in);
                if (g.p.ride == di + 1 && g.p.on_ground) {
                    dn_land = f; dn_feet = g.p.y + 16.0f;
                    dn_top = (float)(((int)pl->y + 128) & 0xFF);
                    dn_flag = pl->col_flag;
                    break;
                }
            }
            if (dn_land >= 0 && dn_flag == 1 && fabsf(dn_feet - dn_top) < 0.01f) {
                int ok20 = 1;
                for (int f = 0; f < 20; f++) {
                    game_tick(&g, in);
                    float top = (float)(((int)pl->y + 128) & 0xFF);
                    if (g.p.ride != di + 1 || g.p.on_ground != 1 || pl->col_flag != 1 ||
                        fabsf((g.p.y + 16.0f) - top) > 0.01f) ok20 = 0;
                }
                dn_feet20 = g.p.y + 16.0f;
                dn_top20 = (float)(((int)pl->y + 128) & 0xFF);
                dn_ok = ok20 && dn_top20 > dn_top + 10.0f && fabsf(dn_feet20 - dn_top20) < 0.01f;
            }
            if (dn_ok) {
                for (int f = 0; f < 320; f++) {
                    game_tick(&g, in);
                    if (g.p.ride == 0) {
                        dn_rel_f = f; dn_rel_y = (int)pl->y;
                        break;
                    }
                }
            }
        }
        int dn_okall = (di >= 0 && dn_land >= 0 && dn_flag == 1 && dn_ok &&
                        dn_rel_f > 0 && dn_rel_y == 112 && g.p.ride == 0 && g.p.on_ground == 0);
        printf("TEST 2-4 small lift down ride: land_f=%d flag=%d feet=%.0f/%.0f -> %.0f/%.0f rel_f=%d rel_y=%d ok=%d\n",
               dn_land, dn_flag, dn_feet, dn_top, dn_feet20, dn_top20, dn_rel_f, dn_rel_y, dn_okall);
        if (dn_okall) pass++; else fail++;

        /* passability: small-Mario bot crosses the 2-4 lava pits using only jumps and the two
           small lifts: from the left ledge (cols 82-83, top 160) he jumps onto the up-lift,
           rides it, jumps to the down-lift, rides it down and jumps onto the right ledge
           (col 92, top 160).  Other spawns are disabled so only the lifts are in play. */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 2, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        g.p.x = 1328.0f; g.p.y = 144.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.ride = 0;
        g.p.crouch = 0; g.p.state = 0; g.p.facing = 1; g.p.prev_a = 0;
        g.cam_x = 1180.0f;
        step(&g, in, 1);
        int trace = getenv("BOT_TRACE") != NULL;
        /* bot states: 0 wait on ledge, 1 jump 1 (to up-lift), 2 ride up-lift, 3 jump 2 (to
           down-lift), 4 ride down-lift, 5 jump 3 (to right ledge), 6 crossed */
        int bst = 0, jt = 0, jdur = 0, death_f = -1, cross_f = -1;
        int land1_f = -1, land2_f = -1, trig1 = -1, trig2 = -1, trig3 = -1;
        float jx1 = 0.0f, y1 = 0.0f, y2 = 0.0f, y3 = 0.0f;
        for (int f = 0; f < 6000 && cross_f < 0; f++) {
            memset(&in, 0, sizeof(in));
            Player *P = &g.p;
            Platform *up = NULL, *dn = NULL;
            for (int i = 0; i < 8; i++) {
                if (!g.platforms[i].active || !g.platforms[i].small) continue;
                if (g.platforms[i].kind == EN_LIFT_SMALL_UP) up = &g.platforms[i];
                else if (g.platforms[i].kind == EN_LIFT_SMALL_DOWN) dn = &g.platforms[i];
            }
            if (!up || !dn) break;
            int uy[2] = { (int)up->y, ((int)up->y + 128) & 0xFF };
            int dy[2] = { (int)dn->y, ((int)dn->y + 128) & 0xFF };
            float feet = P->y + 16.0f;
            if (bst == 0) {
                /* standing on the ledge: jump when a rising up-lift box is reachable */
                for (int b = 0; b < 2; b++) {
                    if (uy[b] < 152 || uy[b] > 168) continue;
                    int t = bot_land_t(160.0f, (float)uy[b], -0.9375f);
                    if (t < 0) continue;
                    bst = 1; jt = 0; jdur = t; jx1 = 1378.0f; trig1 = f; y1 = (float)uy[b];
                    P->prev_a = 0;
                    break;
                }
            }
            if (bst == 2 && P->on_ground && P->ride > 0) {
                /* standing on the up-lift: jump when a down-lift box becomes reachable */
                float h_u = feet;
                int pick = -1; float pick_y = 0.0f; int pick_t = -1;
                for (int b = 0; b < 2; b++) {
                    float y = (float)dy[b];
                    if (y < 32.0f || y > 236.0f) continue;
                    if (pick >= 0 && y >= pick_y) continue;
                    if (y > h_u - 48.0f || y > 184.0f) continue;
                    int t = bot_land_t(h_u, y, 0.9375f);
                    if (t < 0) continue;
                    pick = b; pick_y = y; pick_t = t;
                }
                if (pick >= 0) {
                    bst = 3; jt = 0; jdur = pick_t; jx1 = 1428.0f; trig2 = f; y2 = pick_y;
                    P->prev_a = 0;
                }
            }
            if (bst == 4 && P->on_ground && P->ride > 0) {
                /* standing on the down-lift: jump to the right ledge when high enough */
                float h_d = feet;
                if (h_d >= 146.0f && h_d <= 172.0f) {
                    int t = bot_land_t(h_d, 160.0f, 0.0f);
                    if (t > 0) {
                        bst = 5; jt = 0; jdur = t; jx1 = 1476.0f; trig3 = f; y3 = h_d;
                        P->prev_a = 0;
                    }
                }
            }
            if (bst == 1 || bst == 3 || bst == 5) {
                /* airborne: hold A for the full jump, steer to reach jx1 around frame jdur */
                in.a = true;
                float tl = (float)(jdur - jt);
                if (tl < 4.0f) tl = 4.0f;
                float vt = (jx1 - P->x) / tl;
                if (vt > 2.2f) vt = 2.2f;
                if (vt < -2.2f) vt = -2.2f;
                if (P->vx < vt - 0.03f) { in.right = true; in.b = true; }
                else if (P->vx > vt + 0.03f) { in.left = true; in.b = true; }
                jt++;
            } else if (bst == 2 || bst == 4) {
                /* standing on a lift: brake to a stop and stay put */
                if (P->vx > 0.09f) in.left = true;
                else if (P->vx < -0.09f) in.right = true;
            }
            game_tick(&g, in);
            if (trace) {
                printf("  bot f=%d st=%d x=%.1f feet=%.1f vx=%.2f vy=%.2f g=%d ride=%d up=(%.0f/%.0f) dn=(%.0f/%.0f)\n",
                       f, bst, P->x, P->y + 16.0f, P->vx, P->vy, P->on_ground, P->ride,
                       up->y, (float)(((int)up->y + 128) & 0xFF),
                       dn->y, (float)(((int)dn->y + 128) & 0xFF));
            }
            if (P->y > 230.0f && death_f < 0) { death_f = f; break; }
            if (bst == 1 && P->ride > 0 && P->on_ground && g.platforms[P->ride - 1].kind == EN_LIFT_SMALL_UP) {
                land1_f = f; bst = 2;
            } else if (bst == 3 && P->ride > 0 && P->on_ground && g.platforms[P->ride - 1].kind == EN_LIFT_SMALL_DOWN) {
                land2_f = f; bst = 4;
            } else if (bst == 5 && P->ride == 0 && P->on_ground &&
                       fabsf((P->y + 16.0f) - 160.0f) < 0.5f && P->x >= 1462.0f) {
                cross_f = f; bst = 6;
            }
        }
        int bot_ok = (land1_f >= 0 && land2_f > land1_f && cross_f > land2_f && death_f < 0 &&
                      bst == 6 && g.p.ride == 0);
        printf("TEST 2-4 bot crossing: trig1=%d(y=%.0f) land1=%d trig2=%d(y=%.0f) land2=%d trig3=%d(y=%.0f) cross=%d x=%.0f feet=%.0f death=%d ok=%d\n",
               trig1, y1, land1_f, trig2, y2, land2_f, trig3, y3, cross_f,
               g.p.x, g.p.y + 16.0f, death_f, bot_ok);
        if (bot_ok) pass++; else fail++;

        /* side collisions and jump-kill (ProcSPlatCollisions / ImpedePlayerMove): the small
           lift boxes also block the player from the side, and a rising player whose feet reach
           the top 4 px of a box has his jump killed and lands on the box top next frame */
        game_init(&g); memset(&in, 0, sizeof(in));
        game_start(&g, 1, 2, 4); step(&g, in, 125);
        memset(g.enemies, 0, sizeof(g.enemies));
        for (int i = 0; i < g.nspawns; i++)
            if (g.spawns[i].type != EN_LIFT_SMALL_UP && g.spawns[i].type != EN_LIFT_SMALL_DOWN)
                g.spawn_done[i] = 1;
        g.p.x = 1328.0f; g.p.y = 144.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.ride = 0;
        g.cam_x = 1180.0f;
        step(&g, in, 1);
        int di2 = -1;
        for (int i = 0; i < 8; i++)
            if (g.platforms[i].active && g.platforms[i].small && g.platforms[i].kind == EN_LIFT_SMALL_DOWN) di2 = i;
        int side_l_ok = 0, side_r_ok = 0, jumpkill_ok = 0, jk_killed = 0, jk_ride = 0, jk_flag = 0;
        float sl_x = 0, sl_vx = 1, sr_x = 0, sr_vx = 1, jk_feet = 0;
        if (di2 >= 0) {
            Platform *pl = &g.platforms[di2];
            int by = (int)pl->y;
            /* left side: small Mario's right edge overlaps the box left edge by 4 px, feet 8 px
               below the box top, moving right into it -> vx zeroed, nudged 1 px left */
            g.p.x = pl->x - 8.0f; g.p.y = (float)by + 8.0f - 16.0f;
            g.p.vx = 1.5f; g.p.vy = 0.0f; g.p.on_ground = 0; g.p.ride = 0; g.p.prev_a = 0; g.p.crouch = 0;
            in.right = true; game_tick(&g, in); in.right = false;
            sl_x = g.p.x; sl_vx = g.p.vx;
            side_l_ok = (fabsf(g.p.vx) < 0.001f && g.p.ride == 0 && g.p.x <= pl->x - 7.3f);
            /* right side: left edge overlaps the box right edge by 5 px, moving left */
            by = (int)pl->y;
            g.p.x = pl->x + (float)pl->w - 5.0f; g.p.y = (float)by + 8.0f - 16.0f;
            g.p.vx = -1.5f; g.p.vy = 0.0f; g.p.on_ground = 0; g.p.ride = 0; g.p.prev_a = 0;
            in.left = true; game_tick(&g, in); in.left = false;
            sr_x = g.p.x; sr_vx = g.p.vx;
            side_r_ok = (fabsf(g.p.vx) < 0.001f && g.p.ride == 0 && g.p.x >= pl->x + (float)pl->w - 6.0f);
            /* jump-kill: rising with feet 4 px below the box top (deep horizontal overlap);
               vy becomes 1 and the next frame the player lands on the box top */
            by = (int)pl->y;
            g.p.x = pl->x + 6.0f; g.p.y = (float)by + 4.0f - 16.0f;
            g.p.vx = 0.0f; g.p.vy = -1.0f; g.p.on_ground = 0; g.p.ride = 0; g.p.prev_a = 0;
            memset(&in, 0, sizeof(in)); game_tick(&g, in);
            jk_killed = (fabsf(g.p.vy - 1.0f) < 0.001f && g.p.ride == 0);
            game_tick(&g, in);
            jk_feet = g.p.y + 16.0f; jk_ride = g.p.ride; jk_flag = pl->col_flag;
            jumpkill_ok = (jk_killed && g.p.ride == di2 + 1 && g.p.on_ground == 1 && pl->col_flag == 2 &&
                           fabsf(jk_feet - pl->y) < 0.01f);
        }
        printf("TEST 2-4 small lift collisions: sideL(x=%.1f vx=%.2f ok=%d) sideR(x=%.1f vx=%.2f ok=%d) jumpkill(killed=%d ride=%d flag=%d feet=%.0f ok=%d)\n",
               sl_x, sl_vx, side_l_ok, sr_x, sr_vx, side_r_ok, jk_killed, jk_ride, jk_flag, jk_feet, jumpkill_ok);
        if (side_l_ok && side_r_ok && jumpkill_ok) pass++; else fail++;
    }

    /* ---- 1-3: platforms spawn from the enemy stream with the original motion/positions ---- */
    start_game(&g, 3);
    memset(&in, 0, sizeof(in));
    int act0 = 0, sp_plat = 0, sp_vert = 0;
    for (int i = 0; i < 8; i++) if (g.platforms[i].active) act0++;
    for (int i = 0; i < g.nspawns; i++) {
        if (g.spawns[i].type == EN_PLATFORM) sp_plat++;
        if (g.spawns[i].type == EN_PLATFORM_V) sp_vert++;
    }
    filter_spawns(&g, EN_PLATFORM, EN_PLATFORM_V);
    /* vertical platform ($25) at data (880, 96): spawns when the right edge + 48 reaches 880
     * (cam 580 -> 884); its Y is the screen Y 96 (not 96+32) and it is 48 px wide in 1-3 */
    hover_cam(&g, 580.0f, 640.0f);
    game_tick(&g, in);
    Platform *pv = NULL;
    for (int i = 0; i < 8; i++) if (g.platforms[i].active) { pv = &g.platforms[i]; break; }
    int vspawn_ok = (pv && pv->mode == 0 && pv->kind == EN_PLATFORM_V &&
                     fabsf(pv->x - 880.0f) < 0.01f && fabsf(pv->y - 96.0f) < 0.01f && pv->w == 48);
    static const int VK[13] = { 7, 15, 23, 39, 55, 71, 87, 119, 151, 159, 167, 199, 231 };
    static const int VY[13] = { 96, 98, 101, 111, 126, 145, 170, 207, 225, 227, 226, 214, 182 };
    int vok = vspawn_ok, vseq_bad = 0, vj = 0;
    float y_at[13];
    for (int k = 0; k <= 231 && vspawn_ok; k++) {
        hover_cam(&g, 580.0f, 640.0f);
        game_tick(&g, in);
        if (vj < 13 && k == VK[vj]) y_at[vj++] = pv->y;
    }
    for (int j = 0; j < 13; j++) if ((int)(y_at[j] + 0.5f) != VY[j]) { vseq_bad++; vok = 0; }
    /* OffscreenBoundsCheck erases the platform once it is 72 px left of the screen */
    hover_cam(&g, 1000.0f, 1060.0f);
    game_tick(&g, in);
    int verase_ok = (pv && !pv->active);
    vok = vok && verase_ok;
    printf("TEST 1-3 vertical: spawns=%d/%d active0=%d at(%.0f,%.0f) seq_bad=%d y=%d->%d->%d..%d->%d erase=%d ok=%d\n",
           sp_plat, sp_vert, act0, pv ? pv->x : -1.0f, pv ? pv->y : -1.0f, vseq_bad,
           (int)y_at[0], (int)y_at[1], (int)y_at[2], (int)y_at[8], (int)y_at[9], verase_ok, vok);
    if (sp_plat == 3 && sp_vert == 1 && act0 == 0 && vok) pass++; else fail++;

    /* horizontal platform ($28) at data (1376, 128): XMoveCntr_Platform / MoveWithXMCntrs.
     * Every fourth frame the secondary counter walks 0..$0e or back; the platform moves by
     * +/-sec/16 px, travelling 13.125 px left of its data X and back over a 224-frame cycle.
     * Checkpoints below are the original FCEUX trace (cam=1074, sample k=1,9,17,... as
     * 1376,1375,1373,1370,... 1323,1323,... 1376,1376,1375).  The counters step when
     * (FrameCounter & 3) == 0, so first wait until the spawning tick is at phase 2 mod 4
     * (tick value 2 at spawn -> the first sample after spawn is tick%4 == 3, like FCEUX). */
    while ((g.tick & 3) != 1) { hover_cam(&g, 1000.0f, 1060.0f); game_tick(&g, in); }
    hover_cam(&g, 1074.0f, 1134.0f);
    game_tick(&g, in);
    Platform *ph = NULL;
    for (int i = 0; i < 8; i++) if (g.platforms[i].active) { ph = &g.platforms[i]; break; }
    int hspawn_ok = (ph && ph->mode == 1 && ph->kind == EN_PLATFORM &&
                     fabsf(ph->x - 1376.0f) < 0.01f && fabsf(ph->y - 128.0f) < 0.01f && ph->w == 48);
    static const int HK[15] = { 1, 9, 17, 25, 57, 89, 113, 121, 129, 145, 161, 209, 233, 241, 249 };
    static const int HX[15] = { 1376, 1375, 1373, 1370, 1349, 1328, 1323, 1323, 1324, 1328, 1337, 1370, 1376, 1376, 1375 };
    int hop = hspawn_ok, hbad = 0, hj = 0;
    for (int k = 1; k <= 249 && hspawn_ok; k++) {
        hover_cam(&g, 1074.0f, 1134.0f);
        game_tick(&g, in);
        if (hj < 15 && k == HK[hj]) { if ((int)(ph->x + 0.5f) != HX[hj]) hbad++; hj++; }
    }
    if (hbad) hop = 0;
    printf("TEST 1-3 horizontal: spawn=(%.0f,%.0f) mode=%d w=%d bad=%d x:1376->1375->1373..1323->1324..1376->1375 ok=%d\n",
           ph ? ph->x : -1.0f, ph ? ph->y : -1.0f, ph ? ph->mode : -1, ph ? ph->w : -1, hbad, hop);
    if (hop) pass++; else fail++;

    /* ---- 1-3 flagpole ---- */
    start_game(&g, 3);
    memset(&in, 0, sizeof(in));
    printf("TEST 1-3: lvl_ents=%d has_flag=%d\n", (int)g.lvl->ent_count, g.has_flag);
    if (g.has_flag) pass++; else fail++;
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = g.flag_x - 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = g.p.x - 100.0f;
    int fin3_hold = 0;
    for (int f = 0; f < 900 && !(g.world == 1 && g.level == 4); f++) {
        in = flag_walk_jump(&g, &fin3_hold);
        game_tick(&g, in);
    }
    printf("TEST 1-3 finish: now=%d-%d mode=%d\n", g.world, g.level, g.mode);
    if (g.world == 1 && g.level == 4) pass++; else fail++;

    /* ---- 1-3 vertical lift: land on it, ride down as it falls ---- */
    start_game(&g, 3);
    memset(&in, 0, sizeof(in));
    filter_spawns(&g, EN_PLATFORM, EN_PLATFORM_V);
    g.p.x = 895.0f; g.p.y = 40.0f; g.p.vy = 0.0f; g.p.vx = 0.0f; g.p.on_ground = 0; g.p.ride = 0; g.cam_x = 760.0f;
    step(&g, in, 60);
    float y1 = g.p.y; int ride1 = g.p.ride, gr1 = g.p.on_ground; float lift1 = g.platforms[0].y;
    step(&g, in, 50);
    float y2 = g.p.y; int ride2 = g.p.ride; float lift2 = g.platforms[0].y;
    printf("TEST lift: f60 y=%.1f lift=%.1f ride=%d ground=%d | f110 y=%.1f lift=%.1f ride=%d\n",
           y1, lift1, ride1, gr1, y2, lift2, ride2);
    /* the vertical platform starts at its top bound and falls first (YMovingPlatform), so the
     * rider is carried downwards: lift 129 -> 197, player y 113 -> 181 */
    if (ride1 > 0 && gr1 && ride2 > 0 && fabsf(y1 + 16.0f - lift1) < 0.6f && fabsf(y2 + 16.0f - lift2) < 0.6f && (y2 - y1) > 10.0f)
        pass++; else fail++;

    /* ---- 2P alternating turns on death + game over when both are out ---- */
    memset(&in, 0, sizeof(in));
    game_init(&g);
    game_start(&g, 2, 1, 1);
    step(&g, in, 125);
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.y = 320.0f; step(&g, in, 2);                       /* P1 falls into a pit */
    int was_dead = (g.mode == GM_DEAD);
    step(&g, in, 140);
    int sw1 = (g.cur_player == 1 && g.lives[0] == 2 && g.lives[1] == 3 && g.mode == GM_INTRO && !g.p.dead);
    step(&g, in, 100);                                     /* pass P2 intro */
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.y = 320.0f; step(&g, in, 2); step(&g, in, 140);   /* P2 dies too */
    int sw2 = (g.cur_player == 0 && g.lives[0] == 2 && g.lives[1] == 2 && g.mode == GM_INTRO);
    g.lives[0] = 1; g.lives[1] = 1;
    step(&g, in, 100);
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.y = 320.0f; step(&g, in, 2); step(&g, in, 140);   /* P1 last life -> P2 */
    int sw3 = (g.cur_player == 1 && g.lives[0] == 0 && g.lives[1] == 1 && g.mode == GM_INTRO);
    step(&g, in, 100);
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.y = 320.0f; step(&g, in, 2); step(&g, in, 140);   /* P2 last life -> game over */
    int sw4 = (g.mode == GM_GAMEOVER && g.lives[0] == 0 && g.lives[1] == 0);
    printf("TEST 2p turns: dead=%d p2_turn=%d p1_turn=%d p2_again=%d gameover=%d mode=%d lives=%d/%d\n",
           was_dead, sw1, sw2, sw3, sw4, g.mode, g.lives[0], g.lives[1]);
    if (was_dead && sw1 && sw2 && sw3 && sw4) pass++; else fail++;

    /* ---- fireworks: timer digit 1/3/6 launches that many 500-point bursts ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.time_left = 23; g.timer_ticks = 0;
    /* at the flagpole base, jump: the grab happens within a few frames, so the timer is
     * still 23 when the level ends (fireworks digit 3) */
    g.p.x = g.flag_x - 12.0f; g.cam_x = 2750.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    int fw_hold = 0;
    int fw_total = 0, fw_seen = 0;
    float fw_x = 0; int fw_ok = 1;
    for (int f = 0; f < 900; f++) {
        in = flag_walk_jump(&g, &fw_hold);
        game_tick(&g, in);
        if (g.level_finished) {
            if (g.fireworks_left > 0 && fw_total == 0) fw_total = g.fireworks_left;
            if (fw_total > 0) fw_seen = fw_total - g.fireworks_left;
            fw_x = g.cam_x;
        }
        if (g.world == 1 && g.level == 2) break;
    }
    /* 3 bursts = 1500 pts + time bonus 23*50 = 1150 + flag bonus (400..5000) */
    int expected_min = 1500 + 23 * 50 + 400;
    printf("TEST fireworks: bursts=%d seen=%d score=%d (min %d)\n", fw_total, fw_seen, g.score[0], expected_min);
    if (fw_total == 3 && fw_seen == 3 && g.score[0] >= expected_min) pass++; else fail++;
    (void)fw_x; (void)fw_ok;

    /* ---- hidden 1-UP block in 1-1 (col 64, row 6): only revealed by a head bump ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 64 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 64 * TS - 120.0f;
    step(&g, in, 2);
    int hidden_before = g.cell[64 * 13 + 6];
    in.a = true; step(&g, in, 34); in.a = false; step(&g, in, 60);
    int hidden_after = g.cell[64 * 13 + 6];
    int oneup_items = 0;
    for (int i = 0; i < MAX_ITEMS; i++) if (g.items[i].active && g.items[i].kind == ITEM_1UP) oneup_items++;
    printf("TEST hidden 1-up: cell_before=%d cell_after=%d (CT_USED=%d) 1up_items=%d\n",
           hidden_before, hidden_after, CT_USED, oneup_items);
    if (hidden_before == CT_HIDDEN && hidden_after == CT_USED && oneup_items == 1) pass++; else fail++;

    /* ---- growing / shrinking keeps the feet on the ground (no sinking into the floor) ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    memset(&g.items[0], 0, sizeof(g.items[0]));
    g.items[0].active = true; g.items[0].kind = ITEM_MUSHROOM; g.items[0].x = g.p.x; g.items[0].y = g.p.y; g.items[0].w = 16; g.items[0].h = 16;
    step(&g, in, 1);
    float grow_y = g.p.y;
    step(&g, in, 45);
    printf("TEST grow keeps feet: power=%d y_collect=%.1f y_settled=%.1f feet=%.1f ground=%d\n",
           g.p.power, grow_y, g.p.y, g.p.y + 30.0f, g.p.on_ground);
    if (g.p.power == 1 && fabsf(grow_y - 178.0f) < 0.01f && fabsf((g.p.y + 30.0f) - 208.0f) < 0.01f && g.p.on_ground) pass++; else fail++;
    g.p.invuln = 0;
    Enemy *h = &g.enemies[0];
    h->active = true; h->type = EN_GOOMBA; h->state = 0; h->x = g.p.x; h->y = 192.0f; h->w = 14; h->h = 16; h->vx = 0;
    step(&g, in, 2);
    step(&g, in, 45);
    printf("TEST shrink keeps feet: power=%d y=%.1f feet=%.1f\n", g.p.power, g.p.y, g.p.y + 16.0f);
    if (g.p.power == 0 && fabsf((g.p.y + 16.0f) - 208.0f) < 0.01f) pass++; else fail++;

    /* ---- star: every touched enemy is knocked upside-down, pops up and falls through the
     *      floor off the bottom of the screen (no landing, no reviving) ---------------- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    g.p.star_timer = 5000;
    Enemy *sg = &g.enemies[0];
    sg->active = true; sg->type = EN_GOOMBA; sg->state = 0; sg->x = 106.0f; sg->y = 192.0f; sg->w = 14; sg->h = 16; sg->vx = -0.5f;
    Enemy *sk = &g.enemies[1];
    sk->active = true; sk->type = EN_KOOPA_GREEN; sk->state = 0; sk->x = 106.0f; sk->y = 184.0f; sk->w = 14; sk->h = 24; sk->vx = -0.5f;
    step(&g, in, 1);
    int gm_flip = (sg->state == 2 && sg->upside == 1 && sg->vy < 0.0f && sg->vx > 0.0f);
    int kp_flip = (sk->state == 2 && sk->upside == 1 && sk->vy < 0.0f && sk->vx > 0.0f);
    g.p.x = 30.0f; /* keep the star player away while they tumble away */
    step(&g, in, 70);
    int gm_gone = !sg->active;
    int kp_gone = !sk->active;
    printf("TEST star flip: goomba_flip=%d goomba_gone=%d koopa_flip=%d koopa_gone=%d\n",
           gm_flip, gm_gone, kp_flip, kp_gone);
    if (gm_flip && gm_gone && kp_flip && kp_gone) pass++; else fail++;

    /* ---- stomping a paratroopa demotes it to a walking koopa (ChkForDemoteKoopa) ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    Enemy *pt = &g.enemies[0];
    pt->active = true; pt->type = EN_PARATROOPA; pt->flying = true; pt->state = 0; pt->x = 104.0f; pt->base_x = 104.0f;
    pt->base_y = 208.0f; pt->y = 180.0f; pt->w = 14; pt->h = 24; pt->vx = -0.5f; pt->dir = -1;
    g.p.x = 104.0f; g.p.y = 152.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
    int demoted = 0;
    for (int f = 0; f < 20 && !demoted; f++) { game_tick(&g, in); if (pt->type == EN_KOOPA_GREEN) demoted = 1; }
    int para_ok = (demoted && pt->state == 0 && !pt->flying && pt->h == 24 && fabsf(pt->vx) == 0.5f);
    g.p.x = 30.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; /* step away from the koopa */
    step(&g, in, 80);
    para_ok = para_ok && g.mode == GM_PLAY && pt->active && fabsf((pt->y + 24.0f) - 208.0f) < 0.01f;
    printf("TEST paratroopa demote: demoted=%d type=%d state=%d h=%d vx=%.2f y=%.1f\n",
           demoted, pt->type, pt->state, pt->h, pt->vx, pt->y);
    if (para_ok) pass++; else fail++;

    /* ---- green koopa: stomp -> shell sits still; untouched -> gets up and walks; pushed -> slides;
     *      stomping a sliding shell stops it ------------------------------------------------ */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    Enemy *k = &g.enemies[0];
    k->active = true; k->type = EN_KOOPA_GREEN; k->state = 0; k->x = 104.0f; k->base_x = 104.0f; k->y = 184.0f; k->w = 14; k->h = 24; k->vx = -0.5f; k->dir = -1;
    g.p.x = 105.0f; g.p.y = 166.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
    int stomped = 0;
    for (int f = 0; f < 20 && !stomped; f++) { game_tick(&g, in); if (k->state == 3) stomped = 1; }
    int shell_ok = (k->state == 3 && k->upside == 0 && k->vx == 0.0f && k->h == 14 && fabsf((k->y + 14.0f) - 208.0f) < 0.01f);
    /* step aside and watch the untouched shell: it must not move by itself */
    g.p.x = 30.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    float kx = k->x;
    step(&g, in, 120);
    int shell_still = (k->state == 3 && k->vx == 0.0f && fabsf(k->x - kx) < 0.01f);
    step(&g, in, 240);
    int shell_revived = (k->state == 0 && k->upside == 0 && k->h == 24 && fabsf(fabsf(k->vx) - 0.5f) < 0.01f &&
                         fabsf((k->y + 24.0f) - 208.0f) < 0.01f);
    /* push the idle shell from the side: it slides away */
    k->state = 3; k->upside = 0; k->vx = 0; k->vy = 0; k->w = 14; k->h = 14; k->y = 194.0f; k->timer = 336; k->x = 106.0f; k->dir = 1;
    g.p.x = 96.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    step(&g, in, 1);
    int kicked = (k->state == 4 && fabsf(k->vx - 3.2f) < 0.01f && g.mode == GM_PLAY);
    step(&g, in, 60);
    int sliding = (k->state == 4 && k->active && g.mode == GM_PLAY);
    /* stomp the sliding shell: it stops in place */
    if (k->active) {
        k->state = 4; k->vx = 3.2f; k->dir = 1; k->x = 104.0f; k->y = 194.0f;
        g.p.x = 105.0f; g.p.y = 166.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
        int stopped = 0;
        for (int f = 0; f < 20 && !stopped; f++) { game_tick(&g, in); if (k->state == 3 && k->vx == 0.0f) stopped = 1; }
        printf("TEST koopa shell: stomped=%d shell=%d still=%d revived=%d kicked=%d sliding=%d stopped=%d\n",
               stomped, shell_ok, shell_still, shell_revived, kicked, sliding, stopped);
        if (stomped && shell_ok && shell_still && shell_revived && kicked && sliding && stopped) pass++; else fail++;
    } else { printf("TEST koopa shell: sliding shell vanished\n"); fail++; }

    /* ---- fire flower + fireballs: Fire Mario shoots, the fireball flies, flips an enemy
     *      and plays its explosion animation instead of vanishing at once ------------ */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 178.0f; g.p.power = 1; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    step(&g, in, 2);
    memset(&g.items[0], 0, sizeof(g.items[0]));
    g.items[0].active = true; g.items[0].kind = ITEM_FLOWER; g.items[0].x = g.p.x; g.items[0].y = 176.0f; g.items[0].w = 16; g.items[0].h = 16;
    step(&g, in, 2);
    int flower_ok = (g.p.power == 2 && fabsf((g.p.y + 30.0f) - 208.0f) < 0.01f);
    /* put a goomba ahead and shoot: the fireball flies for a few frames, hits the goomba,
     * which flips over, and then runs the 6-frame explosion before it is removed */
    g.p.x = 360.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.facing = 1; g.cam_x = 288.0f;
    step(&g, in, 1);
    Enemy *fg = &g.enemies[0];
    memset(fg, 0, sizeof(*fg));
    fg->active = true; fg->type = EN_GOOMBA; fg->state = 0; fg->x = 408.0f; fg->y = 192.0f; fg->w = 14; fg->h = 16; fg->vx = 0.0f;
    in.b = true; step(&g, in, 1); in.b = false;
    int fb_spawned = (g.fireballs[0].active && g.fireballs[0].explode == 0);
    int fb_expl_frames = (g.fireballs[0].active && g.fireballs[0].explode > 0) ? 1 : 0;
    int fb_hit_enemy = 0;
    for (int f = 0; f < 30; f++) {
        game_tick(&g, in);
        Fireball *fb = &g.fireballs[0];
        if (fb->active && fb->explode == 0) fb_spawned = 1;
        if (fb->active && fb->explode > 0) fb_expl_frames++;
        if (fg->state == 2 && fg->upside == 1) fb_hit_enemy = 1;
    }
    int fb_gone = !g.fireballs[0].active;
    printf("TEST fire flower: power=%d feet=%.1f spawned=%d hit_enemy=%d expl_frames=%d gone=%d\n",
           g.p.power, g.p.y + 30.0f, fb_spawned, fb_hit_enemy, fb_expl_frames, fb_gone);
    if (flower_ok && fb_spawned && fb_hit_enemy && fb_expl_frames == 6 && fb_gone) pass++; else fail++;

    /* ---- wall explosion of a fireball (InitFireballExplode) ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 424.0f; g.p.y = 178.0f; g.p.power = 2; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.p.facing = 1; g.cam_x = 288.0f;
    step(&g, in, 1);
    in.b = true; step(&g, in, 1); in.b = false;
    int wall_expl = (g.fireballs[0].active && g.fireballs[0].explode > 0) ? 1 : 0;
    for (int f = 0; f < 30; f++) {
        game_tick(&g, in);
        Fireball *fb = &g.fireballs[0];
        if (fb->active && fb->explode > 0) wall_expl++;
    }
    int wall_gone = !g.fireballs[0].active;
    printf("TEST fireball wall: expl_frames=%d gone=%d\n", wall_expl, wall_gone);
    if (wall_expl == 6 && wall_gone) pass++; else fail++;

    /* ---- 1-1 ending: star flag rises, fireworks use the original launch tables, time
     *      drains to 000; then the pipe-intro scene runs (WORLD 1-2 card -> auto walk ->
     *      behind pipe -> pipe), and 1-2 starts with Fire Mario dropping in from the top -- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    /* at the flagpole base, jump onto the pole: the grab happens within a few frames, so the
     * timer is still 23 when it stops and the fireworks digit is 3 */
    g.p.power = 2; g.p.x = g.flag_x - 12.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 2750.0f;
    g.time_left = 23; g.timer_ticks = 0;
    in.right = true;
    int saw_scene = 0, scene_cam0 = 1, scene_time400 = 1, saw_behind = 0, saw_flag_up = 0, timer_drained = 0;
    int fw_n = 0; float fw_xs[6], fw_ys[6];
    int intro_seen = 0, end_hold = 0, flag_bonus_seen = 0;
    for (int f = 0; f < 1500; f++) {
        in = flag_walk_jump(&g, &end_hold);
        game_tick(&g, in);
        if (g.flag_phase == 1 && flag_bonus_seen == 0) flag_bonus_seen = g.flag_bonus;
        if (g.mode == GM_INTRO && g.world == 1 && g.level == 2) intro_seen = 1;
        if (g.pipe_scene > 0) {
            saw_scene = 1;
            if (g.cam_x != 0.0f) scene_cam0 = 0;
            if (g.time_left != 400) scene_time400 = 0;
            if (g.p.behind_bg) saw_behind = 1;
        }
        if (g.level_finished && g.flag_phase == 3) {
            if (g.has_star_flag && g.star_flag_y_cur <= 114) saw_flag_up = 1;
            if (g.time_left == 0) timer_drained = 1;
            for (int i = 0; i < MAX_FIREWORKS; i++) {
                Firework *fw = &g.fireworks[i];
                if (fw->active && fw->timer == 0 && fw_n < 6) {
                    fw_xs[fw_n] = fw->x; fw_ys[fw_n] = fw->y; fw_n++;
                }
            }
        }
        /* note: every .c file has its own static copy of LEVELS[], so compare grid offsets */
        if (g.pipe_scene == 0 && g.lvl && g.lvl->grid_off == LEVELS[1].grid_off && g.mode == GM_PLAY) break;
    }
    int fw_pos_ok = (fw_n == 3 &&
        fabsf(fw_xs[0] - (g.star_flag_x - 48.0f + 0x20)) < 0.01f && fabsf(fw_ys[0] - 0x30) < 0.01f &&
        fabsf(fw_xs[1] - (g.star_flag_x - 48.0f + 0x00)) < 0.01f && fabsf(fw_ys[1] - 0x60) < 0.01f &&
        fabsf(fw_xs[2] - (g.star_flag_x - 48.0f + 0x60)) < 0.01f && fabsf(fw_ys[2] - 0x40) < 0.01f);
    /* score = 3 fireworks (1500) + time bonus 23 * 50 + the flagpole bonus for the jump grab */
    int l12_start = (g.mode == GM_PLAY && g.lvl && g.lvl->grid_off == LEVELS[1].grid_off && g.world == 1 && g.level == 2 &&
                     g.p.power == 2 && fabsf(g.p.x - 40.0f) < 0.01f && !g.p.on_ground && g.p.y < 100.0f &&
                     g.time_left == 400 && flag_bonus_seen >= 400 &&
                     g.score[0] == 1500 + 23 * 50 + flag_bonus_seen);
    memset(&in, 0, sizeof(in));
    step(&g, in, 90);
    int l12_land = (g.p.on_ground == 1 && fabsf(g.p.y - 178.0f) < 0.01f && g.p.power == 2);
    in.b = true; step(&g, in, 1); in.b = false; step(&g, in, 1);
    int l12_fire = (g.fireballs[0].active && g.p.power == 2);
    printf("TEST ending: intro=%d scene=%d cam0=%d time400=%d behind=%d flagup=%d drained=%d fw=%d pos_ok=%d\n",
           intro_seen, saw_scene, scene_cam0, scene_time400, saw_behind, saw_flag_up, timer_drained, fw_n, fw_pos_ok);
    printf("TEST pipe scene -> 1-2: start=%d land=%d fire=%d power=%d y=%.1f score=%d\n",
           l12_start, l12_land, l12_fire, g.p.power, g.p.y, g.score[0]);
    if (intro_seen && saw_scene && scene_cam0 && scene_time400 && saw_behind && saw_flag_up && timer_drained &&
        fw_n == 3 && fw_pos_ok && l12_start && l12_land && l12_fire) pass++; else fail++;

    /* ---- pipe-intro scene (L_GroundArea10) for small and big Mario: exact stop and timing ----
     * PipeDwnS side probe X + $0d touches the pipe at x = 160 when original X = 147; with the
     * port hit box p->x = X + 2 and draw_player at floor(p->x) - 2 that is p->x = 149 (sprite
     * left 147, still in front of the pipe); from there behind_bg = 1 and EnterSidePipe moves
     * 0.5 px/frame until Player_X_Position & $0f == 0 -> original X = 160 (sprite left 160,
     * fully under the pipe x = 160..191) -> port p->x = 162, floor(p->x) - 2 = 160.  ChangeArea-
     * Timer: pinned to 159 while walking, no reload on the stop frame -> 158 frames inside. */
    int pipe_variants_ok = 1;
    for (int v = 0; v < 2; v++) {
        int power = v ? 1 : 0; /* 0 = small, 1 = Super (big) */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = power;
        g.p.x = g.flag_x - 24.0f; g.p.y = power ? 178.0f : 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 2750.0f; g.time_left = 23; g.timer_ticks = 0; in.right = true;
        int sc1 = 0, sc2 = 0, sc3 = 0, ok1 = 1, ok2 = 1, ok3 = 1, t3_first = -1, t3_last = -1, reached = 0;
        int pi_hold = 0;
        float x2_first = 0.0f, x2_last = 0.0f, x2_prev = -1.0f;
        for (int f = 0; f < 1800; f++) {
            in = flag_walk_jump(&g, &pi_hold);
            game_tick(&g, in);
            if (g.pipe_scene == 1) {
                sc1++;
                /* scene 1: still in front of the pipe, never past the PipeDwnS trigger */
                if (g.p.behind_bg || g.p.x >= 149.0f || g.cam_x != 0.0f) ok1 = 0;
            } else if (g.pipe_scene == 2) {
                int sx = game_world_sx(&g, g.p.x) - 2;
                if (sc2 == 0) x2_first = g.p.x;
                else if (fabsf(g.p.x - (x2_prev + 0.5f)) > 0.01f) ok2 = 0;
                x2_prev = g.p.x; x2_last = g.p.x; sc2++;
                /* behind the BG while walking in; sprite left edge never reaches 160 yet */
                if (!g.p.behind_bg || !g.p.on_ground || g.p.x < 149.0f || g.p.x >= 162.0f || sx > 159) ok2 = 0;
            } else if (g.pipe_scene == 3) {
                if (sc3 == 0) t3_first = g.pipe_timer;
                t3_last = g.pipe_timer; sc3++;
                /* stopped flush with the pipe: p->x = 162, sprite left edge sx = 160, hidden */
                if (fabsf(g.p.x - 162.0f) > 0.01f || g.p.vx != 0.0f || !g.p.on_ground || !g.p.behind_bg ||
                    game_world_sx(&g, g.p.x) - 2 != 160) ok3 = 0;
            }
            if (g.pipe_scene == 0 && g.lvl && g.lvl->grid_off == LEVELS[1].grid_off && g.mode == GM_PLAY) { reached = 1; break; }
        }
        int ok = (reached && sc1 > 50 && sc2 >= 20 && x2_first < 149.95f && x2_last >= 161.5f &&
                  ok1 && ok2 && ok3 && sc3 == 158 && t3_first == 158 && t3_last == 1 &&
                  g.mode == GM_PLAY && g.world == 1 && g.level == 2 && g.p.power == power &&
                  fabsf(g.p.x - 40.0f) < 0.01f && g.p.y < 100.0f && !g.p.on_ground && !g.p.behind_bg &&
                  g.time_left == 400);
        printf("TEST pipe intro %s: sc1=%d sc2=%d [%.2f..%.2f] sc3=%d timer=%d..%d end=(%d-%d x=%.0f y=%.0f p=%d) ok=%d/%d/%d\n",
               power ? "big" : "small", sc1, sc2, x2_first, x2_last, sc3, t3_first, t3_last,
               g.world, g.level, g.p.x, g.p.y, g.p.power, ok1, ok2, ok3);
        if (!ok) pipe_variants_ok = 0;
    }
    if (pipe_variants_ok) pass++; else fail++;

    /* ---- bumping a block from below knocks out the enemy standing on it (HandleEToBGCollision /
     *      KillEnemyAboveBlock) and a coin block pops a jumping coin out (SetupJumpCoin) ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 16 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    Enemy *bg = &g.enemies[0];
    memset(bg, 0, sizeof(*bg));
    bg->active = true; bg->type = EN_GOOMBA; bg->state = 0; bg->x = 16 * TS + 1.0f; bg->y = 32.0f + 7.0f * TS - 16.0f; bg->w = 14; bg->h = 16; bg->vx = 0.0f;
    step(&g, in, 2);
    int bump_g = 0, saw_coin_pop = 0, saw_coin_200 = 0;
    in.a = true;
    for (int f = 0; f < 44; f++) {
        game_tick(&g, in);
        if (bg->state == 2 && bg->upside == 1 && bg->stun == 0) bump_g = 1;
        for (int i = 0; i < MAX_POPUPS; i++) {
            if (g.popups[i].active && g.popups[i].kind == 4) saw_coin_pop = 1;
            if (g.popups[i].active && g.popups[i].kind == 0 && g.popups[i].value == 200) saw_coin_200 = 1;
        }
    }
    in.a = false;
    step(&g, in, 40);
    int bg_gone = !bg->active;
    printf("TEST bump kill goomba: flipped=%d gone=%d coin_pop=%d coin_200=%d coins=%d score=%d\n",
           bump_g, bg_gone, saw_coin_pop, saw_coin_200, g.coins[0], g.score[0]);
    if (bump_g && bg_gone && saw_coin_pop && saw_coin_200 && g.coins[0] == 1 && g.score[0] >= 300) pass++; else fail++;

    /* koopa on a plain brick (col 20, row 7): small Mario bumps the brick -> the koopa is stunned
     * (pops up as an upside-down shell), lands upside-down and later walks out of it again */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 20 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    Enemy *bk = &g.enemies[0];
    memset(bk, 0, sizeof(*bk));
    bk->active = true; bk->type = EN_KOOPA_GREEN; bk->state = 0; bk->x = 20 * TS + 1.0f; bk->y = 32.0f + 7.0f * TS - 24.0f; bk->w = 14; bk->h = 24; bk->vx = 0.0f;
    step(&g, in, 2);
    in.a = true;
    int kp_stun = 0;
    for (int f = 0; f < 44 && !kp_stun; f++) { game_tick(&g, in); if (bk->state == 2 && bk->upside == 1 && bk->stun == 1) kp_stun = 1; }
    in.a = false;
    g.p.x = 40.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f; /* step away */
    step(&g, in, 60);
    int kp_upshell = (bk->active && bk->state == 3 && bk->upside == 1 && bk->stun == 0 && bk->h == 14);
    step(&g, in, 360);
    int kp_walks = (bk->active && bk->state == 0 && bk->upside == 0 && bk->h == 24 && fabsf(bk->vx) == 0.5f);
    printf("TEST bump kill koopa: stunned=%d up_shell=%d revived=%d\n", kp_stun, kp_upshell, kp_walks);
    if (kp_stun && kp_upshell && kp_walks) pass++; else fail++;

    /* Hammer Bro standing on a plain brick (col 20, row 7): bumping the brick from below
     * must defeat him (HammerBroBGColl sees the blank $23 metatile -> KillEnemyAboveBlock
     * -> ShellOrBlockDefeat: state $22, 1000 points, smack sound), not merely start his
     * next jump. */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 20 * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    Enemy *bh = &g.enemies[0];
    memset(bh, 0, sizeof(*bh));
    bh->active = true; bh->type = EN_HAMMER; bh->state = 0;
    bh->x = 20 * TS + 1.0f; bh->y = 32.0f + 7.0f * TS - 24.0f;
    bh->w = 16; bh->h = 24; bh->vx = 0.0f; bh->pal = 1; bh->timer = 0x80;
    bh->y_pos = ((int)bh->y) & 0xff; bh->y_high = 1;
    int hb_score0 = g.score[0];
    /* bump the brick before the Hammer Bro's AI can jump away from it */
    bump_block_at(&g, 20, 7);
    int hb_done = (bh->active && bh->state == 2 && bh->upside == 1 && bh->stun == 0 &&
                   bh->vx == 1.0f && g.score[0] == hb_score0 + 1000);
    int hb_smack = (g.last_sfx == SND_KICK);
    int hb_killed = (hb_done && hb_smack && g.stat_enemies_killed == 1);
    printf("TEST bump kill hammer bro: killed=%d state=%d upside=%d score=%d sfx=%d\n",
           hb_killed, bh->state, bh->upside, g.score[0] - hb_score0, hb_smack);
    if (hb_killed) pass++; else fail++;

    /* ---- stomping a walking koopa keeps the shell where the koopa was (no jump back to the
     *      spawn point); the player enters the castle door and disappears behind it ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 160.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0;
    Enemy *fk = &g.enemies[0];
    memset(fk, 0, sizeof(*fk));
    fk->active = true; fk->type = EN_KOOPA_GREEN; fk->state = 0; fk->x = 231.0f; fk->base_x = 1000.0f; fk->y = 184.0f; fk->w = 14; fk->h = 24; fk->vx = 0.0f;
    step(&g, in, 2);
    g.p.x = fk->x - 1.0f; g.p.y = 168.0f; g.p.vy = 1.0f; g.p.on_ground = 0;
    game_tick(&g, in);
    int kp_stay = (fk->state == 3 && fk->vx == 0.0f && fabsf(fk->x - 230.0f) < 2.0f && fk->timer == 336);
    printf("TEST koopa stomp stays: state=%d x=%.1f timer=%d ok=%d\n", fk->state, fk->x, fk->timer, kp_stay);
    if (kp_stay) pass++; else fail++;

    /* ---- jumping straight down on a koopa: the first landing turns it into a resting shell,
     *      bounces Mario once and starts the stomp chain (StompChainCounter = 1 -> 100 points);
     *      when he falls back onto the RESTING shell the shell is kicked away at once
     *      (HandlePECollisions: state 4 without the moving bit -> kick, Sfx_EnemySmack,
     *      control 3 + StompChainCounter = 4 -> 500 points) and Mario is NOT bounced again -
     *      he lands on the ground while the shell slides off.  Total 600 = 100 + 500.
     *      A sliding shell landed on from above is still stomped (stopped + bounce,
     *      covered by "koopa shell" above). ---------------- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 100.0f; g.p.y = 160.0f; g.p.vx = 0.0f; g.p.vy = 1.0f; g.p.on_ground = 0; g.cam_x = 0.0f;
    g.time_left = 400; g.timer_ticks = 0;
    Enemy *rk = &g.enemies[0];
    memset(rk, 0, sizeof(*rk));
    rk->active = true; rk->type = EN_KOOPA_GREEN; rk->state = 0; rk->x = 102.0f; rk->y = 184.0f; rk->w = 14; rk->h = 24;
    rk->vx = 0.0f; rk->dir = 1; rk->on_ground = 1; rk->pal = 1; rk->base_x = 102.0f; rk->base_y = 208.0f;
    int rk_bounces = 0, rk_stomp_f = -1, rk_kick_f = -1, rk_land_f = -1;
    float rk_prev_vy = g.p.vy;
    for (int f = 0; f < 90; f++) {
        game_tick(&g, in);
        if (g.p.vy < -4.0f && rk_prev_vy > 0.0f) {
            rk_bounces++;
            if (rk_stomp_f < 0) rk_stomp_f = f;
        }
        if (rk_kick_f < 0 && rk->state == 4) rk_kick_f = f;
        if (rk_stomp_f >= 0 && rk_kick_f >= 0 && rk_land_f < 0 && g.p.on_ground) rk_land_f = f;
        rk_prev_vy = g.p.vy;
    }
    int rk_ok = (rk_bounces == 1 && rk_stomp_f >= 0 && rk_kick_f > rk_stomp_f && rk->state == 4 && rk->active &&
                 fabsf(fabsf(rk->vx) - 3.2f) < 0.01f && rk_land_f > rk_kick_f && g.p.on_ground == 1 &&
                 g.mode == GM_PLAY && g.score[0] == 600 && g.p.vx == 0.0f);
    printf("TEST resting shell kick: bounces=%d stomp_f=%d kick_f=%d land_f=%d shell_state=%d vx=%.2f score=%d (100+500=600) ok=%d\n",
           rk_bounces, rk_stomp_f, rk_kick_f, rk_land_f, rk->state, rk->vx, g.score[0], rk_ok);
    if (rk_ok) pass++; else fail++;

    /* ---- stomp chain (StompChainCounter $0484 / StompTimer $0791 / FloateyNumbersRoutine):
     *      stomping Goombas/Koopas/Buzzy Beetles without touching the ground increments the
     *      counter; the floatey control is 1..10 -> 100, 200, 400, 500, 800, 1000, 2000,
     *      4000, 5000, 8000 points and is clamped to $0b (1-UP, no points) from the 11th
     *      stomp on, so the 11th and every later stomp gives one extra life.  The 8th stomp
     *      is still 4000 points (not a 1-UP - verified against the original code and a FCEUX
     *      RAM probe).  The floatey pays out five frames after the stomp (timer $30 -> $2b),
     *      StompTimer is set to 1 for the stomp frame only, and landing resets the chain. --- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.lives[0] = 3; g.score[0] = 0; g.stomp_chain = 0; g.stomp_timer = 0; g.p.power = 0; g.cam_x = 0;
        int pval[13] = {0};
        int chain_ok = 1, popups_ok = 1, c8_ok = 0, c10_ok = 0, c11_ok = 0, c12_ok = 0;
        for (int k = 1; k <= 12; k++) {
            Popup *q = stomp_one(&g, &in);
            if (!q) { chain_ok = 0; pval[k] = -1; }
            else {
                pval[k] = q->value;
                if (q->value != (k <= 10 ? k : 11)) popups_ok = 0;
            }
            if (k == 8) {
                step(&g, in, 6);
                c8_ok = (g.score[0] == 9000 && g.lives[0] == 3 && g.stomp_chain == 8);
            } else if (k == 10) {
                step(&g, in, 6);
                c10_ok = (g.score[0] == 22000 && g.lives[0] == 3 && g.stomp_chain == 10);
            } else if (k == 11) {
                step(&g, in, 6);
                c11_ok = (g.score[0] == 22000 && g.lives[0] == 4 && g.stomp_chain == 11);
            } else if (k == 12) {
                step(&g, in, 6);
                c12_ok = (g.score[0] == 22000 && g.lives[0] == 5 && g.stomp_chain == 12 && g.mode == GM_PLAY);
            }
        }
        printf("TEST stomp chain: ctl=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d 8th(4000)=%d 10th(8000)=%d 11th(1up)=%d 12th(1up)=%d score=%d lives=%d chain=%d ok=%d\n",
               pval[1], pval[2], pval[3], pval[4], pval[5], pval[6], pval[7], pval[8], pval[9], pval[10], pval[11], pval[12],
               c8_ok, c10_ok, c11_ok, c12_ok, g.score[0], g.lives[0], g.stomp_chain,
               chain_ok && popups_ok && c8_ok && c10_ok && c11_ok && c12_ok);
        if (chain_ok && popups_ok && c8_ok && c10_ok && c11_ok && c12_ok) pass++; else fail++;
    }

    /* ---- stomp floatey timing (SetupFloateyNumber $30 / FloateyNumbersRoutine): points are
     *      paid five frames after the stomp; the floatey rises 1 px/frame for 48 frames ---- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.lives[0] = 3; g.score[0] = 0; g.stomp_chain = 0; g.stomp_timer = 0; g.p.power = 0; g.cam_x = 0;
        Enemy *te = place_goomba(&g, 101.0f);
        g.p.x = 100.0f; g.p.y = 160.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
        int sf = -1;
        for (int f = 0; f < 12 && sf < 0; f++) { game_tick(&g, in); if (te->state == 2) sf = f; }
        Popup *tq = NULL;
        for (int i = 0; i < MAX_POPUPS; i++)
            if (g.popups[i].active && g.popups[i].kind == 5) tq = &g.popups[i];
        float ty0 = tq ? tq->y : 0.0f;
        int tm0 = (sf >= 0 && tq && g.stomp_chain == 1 && g.stomp_timer == 1 && g.score[0] == 0 &&
                   g.lives[0] == 3 && tq->value == 1 && tq->timer == 47);
        step(&g, in, 4);
        int tm4 = (g.score[0] == 0 && g.stomp_timer == 0 && tq && tq->active);
        step(&g, in, 1);
        int tm5 = (g.score[0] == 100 && g.lives[0] == 3 && g.stomp_chain == 1 &&
                   tq && fabsf((ty0 - tq->y) - 5.0f) < 0.01f);
        step(&g, in, 43);
        int tdone = !tq->active && g.score[0] == 100;
        printf("TEST stomp floatey: stomp_f=%d at_stomp(t=%d)=%d at4=%d at5=%d (+100, rise=%.0f) gone=%d ok=%d\n",
               sf, tq ? tq->timer : -1, tm0, tm4, tm5, tq ? (ty0 - tq->y) : 0.0f, tdone,
               tm0 && tm4 && tm5 && tdone);
        if (tm0 && tm4 && tm5 && tdone) pass++; else fail++;
    }

    /* ---- landing resets the chain (LandPlyr: StompChainCounter = 0): after 3 stomps
     *      (100+200+400=700) touching the ground makes the next stomp worth 100 again ---- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.lives[0] = 3; g.score[0] = 0; g.stomp_chain = 0; g.stomp_timer = 0; g.p.power = 0; g.cam_x = 0;
        Popup *q1 = stomp_one(&g, &in);
        Popup *q2 = stomp_one(&g, &in);
        Popup *q3 = stomp_one(&g, &in);
        step(&g, in, 6);
        int pre = (q1 && q2 && q3 && q1->value == 1 && q2->value == 2 && q3->value == 3 &&
                   g.stomp_chain == 3 && g.score[0] == 700 && g.lives[0] == 3);
        memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 100.0f; g.p.y = 150.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
        int landed = 0;
        for (int f = 0; f < 60; f++) { game_tick(&g, in); if (g.p.on_ground) { landed = 1; break; } }
        int reset = (landed && g.stomp_chain == 0 && g.stomp_timer == 0);
        Popup *q4 = stomp_one(&g, &in);
        step(&g, in, 6);
        int restart = (q4 && q4->value == 1 && g.stomp_chain == 1 && g.score[0] == 800 && g.lives[0] == 3);
        printf("TEST stomp chain landing reset: before=%d landed=%d reset=%d next_ctl=%d score=%d chain=%d ok=%d\n",
               pre, landed, reset, q4 ? q4->value : -1, g.score[0], g.stomp_chain, pre && reset && restart);
        if (pre && reset && restart) pass++; else fail++;
    }

    /* ---- a 400-point paratroopa demotion (ChkForDemoteKoopa) is NOT part of the chain;
     *      a 1-UP chain goes to the current player in 2P ---- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.lives[0] = 3; g.score[0] = 0; g.stomp_chain = 0; g.stomp_timer = 0; g.p.power = 0; g.cam_x = 0;
        Enemy *pt = &g.enemies[0];
        pt->active = true; pt->type = EN_PARATROOPA; pt->flying = true; pt->state = 0; pt->x = 104.0f; pt->base_x = 104.0f;
        pt->base_y = 208.0f; pt->y = 180.0f; pt->w = 14; pt->h = 24; pt->vx = -0.5f; pt->dir = -1;
        g.p.x = 104.0f; g.p.y = 152.0f; g.p.vx = 0; g.p.vy = 2.0f; g.p.on_ground = 0;
        Popup *pq = NULL; int demoted = 0;
        for (int f = 0; f < 20 && !demoted; f++) {
            game_tick(&g, in);
            if (pt->type == EN_KOOPA_GREEN) {
                demoted = 1;
                for (int i = 0; i < MAX_POPUPS; i++)
                    if (g.popups[i].active && g.popups[i].kind == 5) pq = &g.popups[i];
            }
        }
        step(&g, in, 6);
        int fixed_ok = (demoted && pq && pq->value == 3 && g.stomp_chain == 0 && g.score[0] == 400);
        Popup *nq = stomp_one(&g, &in);
        step(&g, in, 6);
        fixed_ok = fixed_ok && nq && nq->value == 1 && g.stomp_chain == 1 && g.score[0] == 500;
        printf("TEST stomp chain fixed enemies: paratroopa_ctl=%d chain=%d score=%d then_goomba_ctl=%d ok=%d\n",
               pq ? pq->value : -1, fixed_ok ? g.stomp_chain : -1, g.score[0], nq ? nq->value : -1, fixed_ok);
        if (fixed_ok) pass++; else fail++;
    }
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.num_players = 2; g.cur_player = 1;
        g.lives[0] = 3; g.lives[1] = 3; g.score[0] = 0; g.score[1] = 0;
        g.stomp_chain = 0; g.stomp_timer = 0; g.p.power = 0; g.cam_x = 0;
        int ok = 1;
        for (int k = 1; k <= 11; k++) { if (!stomp_one(&g, &in)) ok = 0; }
        step(&g, in, 6);
        ok = ok && (g.lives[1] == 4 && g.lives[0] == 3 && g.score[1] == 22000 && g.score[0] == 0 &&
                    g.stomp_chain == 11 && g.cur_player == 1);
        printf("TEST stomp chain 2P: ok=%d lives=%d/%d score=%d/%d chain=%d\n",
               ok, g.lives[0], g.lives[1], g.score[0], g.score[1], g.stomp_chain);
        if (ok) pass++; else fail++;
    }
    /* castle: walk into the door in 1-1: from the moment Mario reaches the doorway he is drawn
     * behind the castle (behind_bg = 1, the BG priority bit of PlayerEndLevel/InCastle) and keeps
     * walking a little into the castle, so he vanishes inside instead of standing at the entrance */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = g.flag_x - 24.0f; g.cam_x = 2750.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    g.time_left = 24; g.timer_ticks = 0;
    int door_hold = 0;
    float door_x = (float)(g.castle_col * TS + 24);
    int door_phase3 = 0, door_hidden = 1, door_inside_x = 0, door_finished = 0;
    for (int f = 0; f < 1100; f++) {
        in = flag_walk_jump(&g, &door_hold);
        game_tick(&g, in);
        if (g.flag_phase == 3 && g.mode == GM_PLAY) {
            door_phase3 = 1;
            if (!g.p.behind_bg) door_hidden = 0;
            if ((int)g.p.x > door_inside_x) door_inside_x = (int)g.p.x;
        }
        if (door_phase3 && g.mode != GM_PLAY) { door_finished = 1; break; }
    }
    printf("TEST castle enter: phase3=%d hidden=%d inside_x=%d (door %.0f) next=%d-%d mode=%d\n",
           door_phase3, door_hidden, door_inside_x, door_x, g.world, g.level, g.mode);
    if (door_phase3 && door_hidden && door_inside_x >= (int)door_x + 6 && door_finished && g.world == 1 && g.level == 2) pass++; else fail++;

    /* ---- World 1-1 fourth pipe -> underground bonus coin room -> exit pipe -> 1-1 page 10 ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.power = 1; g.p.crouch = 0;
    /* stand on top of the fourth pipe (col 57, top y = 32 + 7*16 = 144) */
    g.p.x = 922.0f; g.p.y = 144.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    g.cam_x = 800.0f; g.time_left = 310; g.timer_ticks = 0;
    step(&g, in, 2);
    int enter_pipes_n = g.n_enter_pipes;
    in.down = true; step(&g, in, 2); in.down = false;
    int sinking_ok = (g.pipe_scene == 4 && g.p.behind_bg == 1);
    int to_bonus = 0;
    for (int f = 0; f < 80 && !to_bonus; f++) {
        game_tick(&g, in);
        if (g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) to_bonus = 1;
    }
    int bonus_coins = 0;
    for (int c = 0; c < 33 * MAX_ROWS; c++) if (g.cell[c] == CT_COIN) bonus_coins++;
    int bonus_ok = (to_bonus && g.mode == GM_PLAY && g.pipe_scene == 0 && g.world == 1 && g.level == 1 &&
                    g.p.power == 1 && g.time_left == 310 && bonus_coins == 19 && !g.p.on_ground &&
                    fabsf(g.p.x - 26.0f) < 0.01f);
    step(&g, in, 40); /* land on the floor */
    int coins_before = g.coins[0], score_before = g.score[0];
    g.p.x = 5 * TS + 2.0f; g.p.y = 32.0f + 3.0f * TS; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0; /* top coin row */
    step(&g, in, 2);
    int coin_ok = (g.coins[0] == coins_before + 1 && g.score[0] == score_before + 200);
    /* stand on the floor past the brick platform and walk right into the sideways exit pipe */
    g.p.x = 180.0f; g.p.y = 208.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
    in.right = true;
    int exit_walk = 0, back_to_11 = 0;
    int trig_tick = 0, leave_tick = 0, walk5 = 0, stop_x_ok = 1, pipe_align_ok = 1, pipe_behind_ok = 1, pipe_frac_cam = 0;
    for (int f = 0; f < 400; f++) {
        game_tick(&g, in);
        if (g.pipe_scene == 5) {
            exit_walk = 1;
            if (!trig_tick) trig_tick = g.tick;
            walk5++;
            if (!g.p.behind_bg) pipe_behind_ok = 0;
        } else if (g.pipe_scene == 6) {
            /* EnterSidePipe walks 0.5 px/frame to Player_X_Position 208 (port x = 210,
             * flush with the pipe at column 13); ChangeAreaTimer $a0 = 160 frames from
             * the collision runs down meanwhile.  The sprite's left column must coincide
             * with the pipe's left edge even while cam_x keeps a fractional part. */
            if (fabsf(g.p.x - 210.0f) > 0.01f || !g.p.behind_bg) stop_x_ok = 0;
            if (fabsf(g.cam_x - floorf(g.cam_x)) > 0.01f) pipe_frac_cam = 1;
            int sx = game_world_sx(&g, g.p.x) - 2;
            int pipe_sx = 13 * TS - (int)floorf(g.cam_x);
            if (sx != pipe_sx) pipe_align_ok = 0;
        }
        if (g.lvl && g.lvl->grid_off == LEVELS[0].grid_off) { leave_tick = g.tick; back_to_11 = 1; break; }
    }
    in.right = false;
    int pipe_timer_ok = (trig_tick && leave_tick && leave_tick - trig_tick == 160 && walk5 == 28);
    int emerge_start = (back_to_11 && g.pipe_scene == 8 && g.p.behind_bg == 1 && fabsf(g.cam_x - 2560.0f) < 0.01f &&
                        fabsf(g.p.x - 2618.0f) < 0.01f && fabsf((g.p.y + 30.0f) - 272.0f) < 0.01f &&
                        g.p.power == 1 && g.world == 1 && g.level == 1);
    /* halfway up he is still behind the pipe (BG priority bit $20, EntrMode2) so only the
     * part above the pipe top is visible; once fully out the bit is cleared */
    step(&g, in, 48);
    int emerge_mid_behind = (g.pipe_scene == 8 && g.p.behind_bg == 1 && (g.p.y + 30.0f) > 176.0f);
    step(&g, in, 52);
    int emerge_done = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 && g.mode == GM_PLAY &&
                       fabsf((g.p.y + 30.0f) - 176.0f) < 0.01f);
    printf("TEST bonus room: pipes=%d sink=%d bonus=%d coins=%d coin_ok=%d exit=%d pipe=%d (walk5=%d frames=%d stop=%d align=%d behind=%d frac=%d) emerge=%d mid=%d done=%d time=%d coins=%d\n",
           enter_pipes_n, sinking_ok, bonus_ok, bonus_coins, coin_ok, exit_walk, pipe_timer_ok, walk5,
           leave_tick - trig_tick, stop_x_ok, pipe_align_ok, pipe_behind_ok, pipe_frac_cam,
           emerge_start, emerge_mid_behind, emerge_done, g.time_left, g.coins[0]);
    if (enter_pipes_n == 1 && sinking_ok && bonus_ok && coin_ok && exit_walk && pipe_timer_ok &&
        stop_x_ok && pipe_align_ok && pipe_behind_ok && pipe_frac_cam &&
        emerge_start && emerge_mid_behind && emerge_done) pass++; else fail++;

    /* ---- shared bonus rooms (area 66): every enterable pipe of 2-1/3-1/4-1/4-2/5-1/6-2/7-1/
     *      8-1/8-2 -> its 32-column room (rooms 0..4 at pages 0/2/4/6/8) -> sideways exit ->
     *      BONUS_LINKS destination level at the linked entrance page. ---- */
    {
        static const struct { int w, l, col, row, room, dest_idx, page; } BC[] = {
            { 2, 1, 103, 7, 0,  4,  7 }, { 3, 1,  38, 7, 2,  8,  4 },
            { 4, 1, 132, 7, 3, 12, 10 }, { 4, 2,  84, 8, 4, 13,  8 },
            { 5, 1, 156, 5, 4, 16, 10 }, { 6, 2,  19, 7, 4, 21,  2 },
            { 6, 2, 153, 8, 3, 21, 11 }, { 7, 1,  93, 8, 0, 24,  7 },
            { 8, 1, 104, 7, 1, 28,  7 }, { 8, 2, 156, 7, 4, 29, 10 },
        };
        static const int ROOM_COINS[5] = { 19, 17, 12, 18, 10 };
        int all_ok = 1, bad = -1, bad_enter = 0, bad_exit = 0;
        for (int t = 0; t < (int)(sizeof(BC) / sizeof(BC[0])); t++) {
            Game g; GameInput none, in2; memset(&none, 0, sizeof(none));
            game_init(&g); game_start(&g, 1, BC[t].w, BC[t].l); step(&g, none, 125);
            memset(g.enemies, 0, sizeof(g.enemies)); g.nspawns = 0; g.nfrenzy = 0;
            int np = g.n_enter_pipes, found = 0;
            for (int i = 0; i < np; i++)
                if (g.enter_pipes[i].col == BC[t].col && g.enter_pipes[i].row == BC[t].row &&
                    g.enter_pipes[i].room == BC[t].room) found = 1;
            g.p.power = 1; g.p.crouch = 0; g.p.power = 1;
            g.p.x = (float)(BC[t].col * 16 + 7);
            g.p.y = (float)(HUD_H + BC[t].row * 16) - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.state = 0;
            g.cam_x = (float)(BC[t].col * 16 - 112);
            memset(&in2, 0, sizeof(in2)); in2.down = true;
            step(&g, in2, 2); in2.down = false;
            int enter_ok = 0;
            for (int f = 0; f < 120 && !enter_ok; f++) {
                game_tick(&g, in2);
                if (g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) enter_ok = 1;
            }
            int room = BC[t].room, page = room * 2;
            int coins = 0;
            for (int c = room * 32; c < room * 32 + 32; c++)
                for (int r = 0; r < MAX_ROWS; r++)
                    if (g.cell[c * MAX_ROWS + r] == CT_COIN) coins++;
            int mouth_solid = 1;
            for (int cc = room * 32 + 13; cc <= room * 32 + 15; cc++)
                for (int rr = 9; rr <= 10; rr++)
                    if (!game_cell_solid(&g, cc, rr)) mouth_solid = 0;
            float want_max = (room == 0) ? 272.0f : (room == 1) ? 512.0f : (float)(page * 256);
            int enter_all = (found && enter_ok && g.bonus_room == room &&
                             fabsf(g.cam_x - (float)(page * 256)) < 0.01f &&
                             fabsf(g.cam_max_x - want_max) < 0.01f &&
                             fabsf(g.p.x - (float)(page * 256 + 26)) < 0.01f &&
                             fabsf((g.p.y + 30.0f) - 64.0f) < 0.01f && mouth_solid && coins == ROOM_COINS[room]);
            if (!enter_all) { all_ok = 0; if (bad < 0) bad = t; bad_enter = 1; }
            /* walk right into the sideways exit pipe, then wait for the return to load */
            float mouth_x = (float)((room * 32 + 13) * 16);
            g.p.x = mouth_x - 20.0f; g.p.y = 208.0f - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.crouch = 0;
            memset(&in2, 0, sizeof(in2)); in2.right = true;
            int returned = 0;
            for (int f = 0; f < 480; f++) {
                game_tick(&g, in2);
                if (g.lvl && g.lvl->grid_off != BONUS_LEVEL.grid_off) { returned = 1; break; }
            }
            in2.right = false;
            int dest_w = BC[t].dest_idx / 4 + 1, dest_l = BC[t].dest_idx % 4 + 1;
            int exit_ok = (returned && g.lvl && g.lvl->grid_off == LEVELS[BC[t].dest_idx].grid_off &&
                           g.world == dest_w && g.level == dest_l && g.level_index == BC[t].dest_idx &&
                           fabsf(g.cam_x - (float)(BC[t].page * 256)) < 0.01f &&
                           fabsf(g.p.x - (float)(BC[t].page * 256 + 58)) < 0.01f &&
                           g.p.behind_bg == 1 && g.pipe_scene == 8 && g.p.power == 1 &&
                           fabsf((g.p.y + 30.0f) - 272.0f) < 0.01f);
            if (!exit_ok) { all_ok = 0; if (bad < 0) bad = t; bad_exit = 1; }
        }
        printf("TEST bonus rooms (all): cases=%d bad=%d enter=%d exit=%d ok=%d\n",
               (int)(sizeof(BC) / sizeof(BC[0])), bad, bad_enter, bad_exit, all_ok);
        if (all_ok) pass++; else fail++;
    }

    /* ---- horizontal pipe tops are solid (original sideways pipe metatiles $1c..$21 and water
     *      pipe $6b/$6c stay in the block buffer): Mario lands on the pipe body from above and
     *      stands on it; the pipe is entered only through the mouth on the ground facing right
     *      (ChkPBtm -> PipeDwnS on the bottom-left metatile $1f / $6c), never by falling through
     *      the top.  Checked for the 1-2 exit pipe (cols 166..167, row 6 top y=128), the 4-2
     *      exit pipe (cols 187..188, row 6 top y=128) and the 1-2 coin-room sideways exit pipe
     *      (cols 45..46, row 9 top y=176; col 47 / 48 is under the vertical pipe). ---- */
    {
        GameInput none, r, down;
        memset(&none, 0, sizeof(none)); memset(&r, 0, sizeof(r)); memset(&down, 0, sizeof(down));
        r.right = true; down.down = true;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 2); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        int l12_big0 = 0, l12_big1 = 0, l12_small = 0;
        if (g.has_exit_pipe) {
            float base = (float)(g.exit_pipe_col * TS), top = (float)(HUD_H + 6 * TS);
            g.cam_x = base - 100.0f;
            l12_big0 = land_on_pipe_top(&g, base + 2.0f, top, 1);
            l12_big1 = land_on_pipe_top(&g, base + TS + 2.0f, top, 1);
            l12_small = land_on_pipe_top(&g, base + TS + 2.0f, top, 0);
        }
        int l42_big = 0, l42_small = 0, mouth42 = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 4, 2); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        if (g.has_exit_pipe) {
            float base = (float)(g.exit_pipe_col * TS), top = (float)(HUD_H + 6 * TS);
            g.cam_x = base - 100.0f;
            l42_big = land_on_pipe_top(&g, base + 2.0f, top, 1);
            l42_small = land_on_pipe_top(&g, base + TS + 2.0f, top, 0);
            /* walking right into the mouth on the floor still enters (PipeDwnS -> scene 7) */
            g.pipe_scene = 0; g.p.behind_bg = 0;
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.ride = 0;
            g.p.x = base - 20.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
            g.p.on_ground = 1; g.p.facing = 1; g.p.prev_a = 0; g.p.jump_hold = 0;
            g.cam_x = base - 140.0f;
            for (int f = 0; f < 80 && g.pipe_scene == 0; f++) game_tick(&g, r);
            mouth42 = (g.pipe_scene == 7 && g.p.behind_bg == 1);
        }
        int bonus_big = 0, bonus_small = 0, bonus_mouth = 0, bonus_cells = 0, bonus_jump = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); start_world(&g, 1, 1);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.x = 922.0f;
        g.p.y = 144.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.facing = 1;
        g.cam_x = 800.0f; g.time_left = 310; g.timer_ticks = 0;
        step(&g, none, 2);
        step(&g, down, 2);
        down.down = false;
        int in_bonus = 0;
        for (int f = 0; f < 120 && !in_bonus; f++) {
            game_tick(&g, none);
            if (g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) in_bonus = 1;
        }
        for (int f = 0; f < 120 && in_bonus && (g.pipe_scene != 0 || !g.p.on_ground); f++)
            game_tick(&g, none);
        if (in_bonus && g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) {
            int room = g.bonus_room, lc = room * 32 + 13;
            float base = (float)(lc * TS), top = (float)(HUD_H + 9 * TS);
            bonus_cells = 1;
            for (int cc = lc; cc <= lc + 2; cc++)
                for (int rr = 9; rr <= 10; rr++)
                    if (!game_cell_solid(&g, cc, rr)) bonus_cells = 0;
            g.cam_x = base - 120.0f;
            bonus_big = land_on_pipe_top(&g, base + 2.0f, top, 1);
            bonus_small = land_on_pipe_top(&g, base + TS + 2.0f, top, 0);
            /* a real jump from the floor left of the pipe lands on its top */
            g.pipe_scene = 0; g.p.behind_bg = 0;
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.ride = 0;
            g.p.x = base - 28.0f; g.p.y = 208.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
            g.p.on_ground = 1; g.p.facing = 1; g.p.prev_a = 0; g.p.jump_hold = 0;
            g.cam_x = base - 140.0f;
            GameInput jr; memset(&jr, 0, sizeof(jr)); jr.right = true; jr.a = true;
            for (int f = 0; f < 90 && g.pipe_scene == 0; f++) {
                game_tick(&g, jr);
                if (g.p.on_ground && fabsf(g.p.y + 30.0f - top) < 0.01f &&
                    g.p.x >= base && g.p.x < base + 2.0f * TS) { bonus_jump = 1; break; }
            }
            /* standing on the floor and walking right into the mouth still enters */
            g.pipe_scene = 0; g.p.behind_bg = 0;
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0; g.p.invuln = 0; g.p.ride = 0;
            g.p.x = base - 20.0f; g.p.y = 208.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
            g.p.on_ground = 1; g.p.facing = 1; g.p.prev_a = 0; g.p.jump_hold = 0;
            g.cam_x = base - 140.0f;
            for (int f = 0; f < 80 && g.pipe_scene == 0; f++) game_tick(&g, r);
            bonus_mouth = (g.pipe_scene == 5 && g.p.behind_bg == 1 && g.pipe_timer == 160);
        }
        int pipe_tops_ok = (l12_big0 && l12_big1 && l12_small && l42_big && l42_small &&
                            mouth42 && bonus_big && bonus_small && bonus_mouth && bonus_cells &&
                            bonus_jump);
        printf("TEST horizontal pipe tops: 1-2=%d%d%d 4-2=%d%d(mouth=%d) bonus=%d%d(cells=%d jump=%d mouth=%d) ok=%d\n",
               l12_big0, l12_big1, l12_small, l42_big, l42_small, mouth42,
               bonus_big, bonus_small, bonus_cells, bonus_jump, bonus_mouth, pipe_tops_ok);
        if (pipe_tops_ok) pass++; else fail++;
    }

    /* ---- underwater bonus rooms (5-2 pipe col 55 row 8 and 6-2 pipe col 56 row 6):
     *      -> WATER_BONUS_LEVEL (area 0, 20 coins, 4 whirlpools, camera lock 784)
     *      -> sideways water pipe at cols 62 rows 5-6 -> back to 5-2/6-2 at page 7. ---- */
    {
        static const struct { int w, l, col, row, idx; } WC[2] = {
            { 5, 2, 55, 8, 17 }, { 6, 2, 56, 6, 21 },
        };
        int all_ok = 1, bad = -1;
        for (int t = 0; t < 2; t++) {
            Game g; GameInput in2; memset(&in2, 0, sizeof(in2));
            game_init(&g); game_start(&g, 1, WC[t].w, WC[t].l); step(&g, in2, 125);
            memset(g.enemies, 0, sizeof(g.enemies)); g.nspawns = 0; g.nfrenzy = 0;
            int found = 0;
            for (int i = 0; i < g.n_enter_pipes; i++)
                if (g.enter_pipes[i].col == WC[t].col && g.enter_pipes[i].row == WC[t].row &&
                    g.enter_pipes[i].water == 1) found = 1;
            g.p.power = 1; g.p.crouch = 0;
            g.p.x = (float)(WC[t].col * 16 + 7);
            g.p.y = (float)(HUD_H + WC[t].row * 16) - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            g.cam_x = (float)(WC[t].col * 16 - 112);
            in2.down = true; step(&g, in2, 2); in2.down = false;
            int in_room = 0;
            for (int f = 0; f < 120; f++) {
                game_tick(&g, in2);
                if (g.lvl && g.lvl->grid_off == WATER_BONUS_LEVEL.grid_off) { in_room = 1; break; }
            }
            int coins = 0;
            if (in_room)
                for (int c = 0; c < WATER_BONUS_LEVEL.width * MAX_ROWS; c++)
                    if (g.cell[c] == CT_COIN) coins++;
            int pipe_solid = (g.cell[62 * MAX_ROWS + 5] == CT_SOLID &&
                              g.cell[62 * MAX_ROWS + 6] == CT_SOLID);
            int enter_ok = (found && in_room && g.bonus_water == 1 && g.world == WC[t].w &&
                            g.level == WC[t].l && g.level_index == WC[t].idx &&
                            g.cam_x == 0.0f && fabsf(g.cam_max_x - 784.0f) < 0.01f &&
                            fabsf(g.p.x - 26.0f) < 0.01f && g.nwhirl == 4 && coins == 20 && pipe_solid);
            /* swim right into the water pipe at columns 62 rows 5-6 */
            int exit_ok = 0;
            if (in_room) {
                g.p.x = 975.0f; g.p.y = 100.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
                g.p.xs_speed = 8; g.p.facing = 1; g.p.state = 0; g.p.on_ground = 0;
                memset(&in2, 0, sizeof(in2)); in2.right = true;
                int trig = 0;
                for (int f = 0; f < 130; f++) {
                    game_tick(&g, in2);
                    if (g.pipe_scene == 5 || g.pipe_scene == 6) { trig = 1; break; }
                }
                for (int f = 0; f < 300 && g.pipe_scene != 8; f++) game_tick(&g, in2);
                in2.right = false;

                exit_ok = (trig && g.lvl && g.lvl->grid_off == LEVELS[WC[t].idx].grid_off &&
                           g.world == WC[t].w && g.level == WC[t].l && g.level_index == WC[t].idx &&
                           fabsf(g.cam_x - 1792.0f) < 0.01f &&
                           fabsf(g.p.x - 1850.0f) < 0.01f && g.p.behind_bg == 1 &&
                           g.pipe_scene == 8 && g.p.power == 1 && g.bonus_water == 0);
            }
            if (!(enter_ok && exit_ok)) { all_ok = 0; if (bad < 0) bad = t; }
            printf("  water bonus %d-%d: enter=%d coins=%d exit=%d\n", WC[t].w, WC[t].l, enter_ok, coins, exit_ok);
        }
        printf("TEST underwater bonus: bad=%d ok=%d\n", bad, all_ok);
        if (all_ok) pass++; else fail++;
    }

    /* ---- 4-2 hidden vine (col 64, row 3) -> area 47 surface (19 coins, mushroom palette,
     *      warp room): hit the vine block, grow the full 96-px vine (two pieces, top 80 -> -16,
     *      climb cells rows 2, 1, 0), climb up to the top -> area 47 with warp_zone 6 (left
     *      pipe 8, middle 7, right 6); entering the left pipe loads World 8-1 after the
     *      sinking timer and the intro card. ---- */
    {
        start_world(&g, 4, 2);
        memset(&in, 0, sizeof(in));
        int col = 64, row = 3;
        int s0 = g.score[0];
        bump_block_at(&g, col, row);
        int hit_ok = (g.cell[cell_ix(col, row)] == CT_USED && g.grid[cell_ix(col, row)] == 0xC4 &&
                      g.vine_flag == 2 && g.vine_height == 0 && g.vine_top == 80.0f &&
                      g.vine_block_col == col && g.vine_dest_area == 47 && g.score[0] == s0);
        int growf = 0;
        while (g.vine_height < 96 && growf < 300) { game_tick(&g, in); growf++; }
        step(&g, in, 20);
        int grow_ok = (g.vine_height == 96 && g.vine_top == -16.0f && g.vine_flag == 2 &&
                       g.cell[cell_ix(col, 2)] == CT_CLIMB && g.cell[cell_ix(col, 1)] == CT_CLIMB &&
                       g.cell[cell_ix(col, 0)] == CT_CLIMB);
        g.p.x = (float)(col * 16 + 8); g.p.y = 64.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.ride = 0; g.p.facing = 1; g.p.state = 0; g.cam_x = 912.0f;
        game_tick(&g, in);
        int grab_ok = (g.p.climb == 1 && g.p.x == (float)(col * 16 - 5));
        in.up = true;
        int inf = 0, in47 = 0;
        for (; inf < 400; inf++) {
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == VINE_LEVEL_47.grid_off) { in47 = 1; break; }
        }
        in.up = false;
        int coins47 = 0;
        if (in47)
            for (int c = 0; c < VINE_LEVEL_47.width * MAX_ROWS; c++)
                if (g.cell[c] == CT_COIN) coins47++;
        int enter_ok = (in47 && g.world == 4 && g.level == 2 && g.level_index == 13 &&
                        g.cam_x == 0.0f && fabsf(g.p.x - 40.0f) < 0.01f &&
                        fabsf(g.p.y - 192.0f) < 0.01f && g.p.on_ground == 1 &&
                        g.warp_zone == 6 && g.warp_room == 0 && g.cloud_area == 47 &&
                        g.cloud_override == 0 && coins47 == 19 &&
                        game_warp_number(&g, 0) == 8 && game_warp_number(&g, 1) == 7 &&
                        game_warp_number(&g, 2) == 6);
        /* left warp pipe (col 50, row 8) -> World 8-1 */
        int pipe_ok = 0, world_ok = 0;
        if (in47) {
            g.p.x = 50 * 16 + 7.0f; g.p.y = 160.0f - 16.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.state = 0; g.cam_x = 700.0f;
            memset(&in, 0, sizeof(in)); in.down = true;
            step(&g, in, 2); in.down = false;
            pipe_ok = (g.pipe_scene == 4 && g.warp_pipe_idx == 0);
            step(&g, in, 60);
            world_ok = (g.mode == GM_INTRO && g.world == 8 && g.level == 1 && g.level_index == 28 &&
                        g.pipe_scene == 0 && g.time_left == 400);
        }
        int ok = hit_ok && grow_ok && grab_ok && enter_ok && pipe_ok && world_ok;
        printf("TEST 4-2 vine/warp: hit=%d grow=%d(%d) grab=%d enter47=%d(f=%d coins=%d) pipe=%d world=%d-%d mode=%d ok=%d\n",
               hit_ok, grow_ok, growf, grab_ok, enter_ok, inf, coins47, pipe_ok, g.world, g.level, g.mode, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 4-2 ceiling route to World 5 (mario.txt section 1): Super Mario jumps from the
     *      tall pipe (cols 180-181, top y=96), breaks the two row-0 bricks above it, jumps
     *      through the hole and lands on the ceiling top (feet y=32); the camera clamps at
     *      2784 = (196-22)*16 and the ceiling walk releases the scroll lock -> WarpZoneControl
     *      5, cam_max 3328 = (230-22)*16; the player runs right, drops through the row-0 hole
     *      at cols 219-221 onto the row-11 floor, stands on the pipe at cols 214-215 (top
     *      row 8, y=160) and presses Down -> middle warp number 5 -> World 5-1 intro. ---- */
    {
        start_world(&g, 4, 2);
        memset(&in, 0, sizeof(in));
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
        int layout_ok = (g.cell[cell_ix(180, 0)] == CT_BRICK && g.cell[cell_ix(181, 0)] == CT_BRICK &&
                         g.cell[cell_ix(180, 4)] == CT_PIPE && g.cell[cell_ix(181, 4)] == CT_PIPE &&
                         g.cell[cell_ix(214, 8)] == CT_PIPE && g.cell[cell_ix(215, 8)] == CT_PIPE &&
                         g.cell[cell_ix(219, 0)] == CT_EMPTY && g.cell[cell_ix(220, 0)] == CT_EMPTY &&
                         g.cell[cell_ix(221, 0)] == CT_EMPTY && g.cell[cell_ix(222, 0)] == CT_BRICK);
        /* the normal route on the tower top (feet y=160) must not trigger the ceiling warp */
        g.p.x = 186 * 16 + 6.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.state = 0; g.p.ride = 0; g.cam_x = 2784.0f;
        step(&g, in, 4);
        int normal_ok = (g.warp_zone == 0 && fabsf(g.cam_x - 2784.0f) < 0.01f &&
                         fabsf(g.cam_max_x - 2784.0f) < 0.01f && g.mode == GM_PLAY);
        /* authentic route: jump from the pipe top, break col 180 (centred head), shift half a
         * tile right and break col 181, then jump through the hole and steer onto col 182 */
        start_world(&g, 4, 2);
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
        memset(&in, 0, sizeof(in));
        g.p.x = 2888.0f; g.p.y = 96.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.ride = 0; g.cam_x = 2720.0f;
        step(&g, in, 2);
        in.a = true; in.b = true;
        step(&g, in, 40);
        in.a = false; in.b = false;
        step(&g, in, 10);
        g.p.x = 2896.0f; g.p.vx = 0.0f;
        in.a = true; in.b = true;
        step(&g, in, 40);
        in.a = false; in.b = false;
        step(&g, in, 10);
        g.p.x = 2888.0f; g.p.vx = 0.0f;
        in.a = true; in.b = true;
        int top_ok = 0;
        for (int f = 0; f < 90; f++) {
            if (f == 8) in.right = true;
            game_tick(&g, in);
            if (f > 15 && g.p.on_ground) {
                top_ok = (fabsf(g.p.y - 2.0f) < 0.01f && g.p.x > 2912.0f); /* feet = 32 */
                break;
            }
        }
        in.a = false; in.b = false; in.right = false;
        int break_ok = (g.cell[cell_ix(180, 0)] == CT_EMPTY && g.grid[cell_ix(180, 0)] == 0 &&
                        g.cell[cell_ix(181, 0)] == CT_EMPTY && g.grid[cell_ix(181, 0)] == 0 &&
                        g.cell[cell_ix(180, 1)] == CT_EMPTY && g.cell[cell_ix(180, 4)] == CT_PIPE);
        /* run right along the ceiling: the lock at 2784 releases and the camera reaches 3328 */
        int lockf = -1, armed = 0, fallf = -1, room_y = 0, room_cam = 0;
        memset(&in, 0, sizeof(in)); in.right = true; in.b = true;
        for (int f = 0; f < 400; f++) {
            game_tick(&g, in);
            if (lockf < 0 && g.warp_zone == 5) { lockf = f; armed = (fabsf(g.cam_max_x - 3328.0f) < 0.01f); }
            if (f > 20 && g.p.on_ground && fabsf(g.p.y - 178.0f) < 0.5f) {
                fallf = f; room_y = (int)(g.p.y + 0.5f); room_cam = (int)(g.cam_x + 0.5f); break;
            }
        }
        in.right = false; in.b = false;
        int room_ok = (armed && fallf >= 0 && room_cam == 3328 && room_y == 178 && g.p.on_ground == 1 &&
                       game_warp_number(&g, 0) == 0 && game_warp_number(&g, 1) == 5 &&
                       game_warp_number(&g, 2) == 0);
        /* stand centred on the room pipe (cols 214-215, top row 8 = y 160) and press Down */
        g.p.x = 214 * 16 + 7.0f; g.p.y = 160.0f - 30.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.state = 0; g.p.ride = 0;
        memset(&in, 0, sizeof(in)); in.down = true;
        step(&g, in, 2); in.down = false;
        int pipe_ok = (g.pipe_scene == 4 && g.warp_pipe_idx == 1 && g.warp_zone == 5);
        step(&g, in, 60);
        int world_ok = (g.mode == GM_INTRO && g.world == 5 && g.level == 1 && g.level_index == 16 &&
                        g.pipe_scene == 0 && g.time_left == 400 && g.warp_zone == 0);
        int ok = layout_ok && normal_ok && break_ok && top_ok && room_ok && pipe_ok && world_ok;
        printf("TEST 4-2 ceiling warp: layout=%d normal=%d break=%d top=%d lock=%d armed=%d "
               "room=%d(f=%d cam=%d y=%d) pipe=%d world=%d-%d mode=%d ok=%d\n",
               layout_ok, normal_ok, break_ok, top_ok, lockf, armed, room_ok, fallf, room_cam, room_y,
               pipe_ok, g.world, g.level, g.mode, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 8-4 pipe route (mario.txt section 1): the 7 enterable pipes of area 101 with their
     *      area-link destinations (area 101 entrance pages 1/7/12, or area 2 page 0 for the
     *      underwater tunnel).  Trap pipes 51/132/212/266 return to page 1 (emerge from pipe
     *      col 19), pipe 81 jumps to page 7 (pipe col 115), the hanging pipe 152 (reached from
     *      the hidden coin block at col 150 row 7) jumps to page 12 (pipe col 195), and pipe
     *      228 enters the water tunnel (WATER_TUNNEL_LEVEL, area pointer 2, 96 cols): emerge
     *      from pipe col 3, swim into the sideways water pipe at col 68 rows 5-6 -> 8-4 page
     *      16 (emerge from pipe col 259 next to Bowser's bridge). ---- */
    {
        static const struct { int col, row, area, page; } PP[7] = {
            { 51, 9, 101, 1 }, { 81, 6, 101, 7 }, { 132, 9, 101, 1 }, { 152, 4, 101, 12 },
            { 212, 5, 101, 1 }, { 228, 6, 2, 0 }, { 266, 9, 101, 1 },
        };
        memset(&in, 0, sizeof(in));
        game_init(&g); game_start(&g, 0, 8, 4); step(&g, in, 125);
        int list_ok = (g.n_enter_pipes == 7), bad_list = 0;
        for (int k = 0; k < 7 && k < g.n_enter_pipes; k++) {
            const EnterPipe *ep = &g.enter_pipes[k];
            if (ep->col != PP[k].col || ep->row != PP[k].row || ep->area != PP[k].area ||
                ep->page != PP[k].page) { list_ok = 0; bad_list = k + 1; }
        }
        /* trap pipes and forward pipes: 0=51, 1=81, 2=132, 3=152 (direct), 4=212, 6=266 */
        static const struct { int t; int page; int ecol; } C[6] = {
            { 0, 1, 19 }, { 1, 7, 115 }, { 2, 1, 19 }, { 3, 12, 195 }, { 4, 1, 19 }, { 6, 1, 19 },
        };
        int cases_ok = 1, bad_case = -1;
        for (int c = 0; c < 6; c++) {
            int k = C[c].t;
            memset(&in, 0, sizeof(in));
            game_init(&g); game_start(&g, 0, 8, 4); step(&g, in, 125);
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
            g.p.x = (float)(PP[k].col * 16 + 7);
            g.p.y = (float)(HUD_H + PP[k].row * 16) - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
            g.cam_x = g.p.x - 112.0f;
            step(&g, in, 2);
            in.down = true; step(&g, in, 2); in.down = false;
            int pipe_ok = (g.pipe_scene == 4 && g.pipe_area == 101 && g.pipe_page == PP[k].page);
            step(&g, in, 60);
            int cam = C[c].page * 256;
            int spawns_ok = 1;
            for (int i = 0; i < g.nspawns; i++) {
                int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
                if (g.spawns[i].type == EN_PIRANHA) { if ((float)sx < (float)cam && !g.spawn_done[i]) spawns_ok = 0; }
                else if ((float)sx < (float)cam + 256.0f && !g.spawn_done[i]) spawns_ok = 0;
            }
            int arrive_ok = (g.mode == GM_PLAY && g.lvl && g.lvl->grid_off == LEVELS[31].grid_off &&
                             g.world == 8 && g.level == 4 && g.level_index == 31 &&
                             fabsf(g.cam_x - (float)cam) < 0.01f && fabsf(g.p.x - (float)(cam + 58)) < 0.01f &&
                             g.pipe_scene == 8 && g.p.power == 1 && g.p.behind_bg == 1 &&
                             fabsf(g.emerge_stop_y - 176.0f) < 0.01f && spawns_ok);
            /* rise out of the pipe at column ecol up to its top (feet y = 176) */
            for (int f = 0; f < 140 && g.pipe_scene == 8; f++) game_tick(&g, in);
            int stand_ok = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 &&
                            fabsf(g.p.y - 146.0f) < 0.01f &&
                            g.p.x >= (float)(C[c].ecol * 16 + 6) && g.p.x <= (float)(C[c].ecol * 16 + 14));
            if (!(pipe_ok && arrive_ok && stand_ok)) { cases_ok = 0; if (bad_case < 0) bad_case = k; }
            if (c == 1 || c == 3) printf("  8-4 pipe col %d -> page %d: pipe=%d arrive=%d(spawns=%d) stand=%d\n",
                                         PP[k].col, C[c].page, pipe_ok, arrive_ok, spawns_ok, stand_ok);
        }
        /* hanging pipe 152 from the hidden coin block at col 150 row 7 (real jump) */
        int blk_ok = 0, blk_land = 0, blk_pipe = 0, blk_page = 0;
        {
            memset(&in, 0, sizeof(in));
            game_init(&g); game_start(&g, 0, 8, 4); step(&g, in, 125);
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
            bump_block_at(&g, 150, 7);
            blk_ok = (g.cell[cell_ix(150, 7)] == CT_USED && g.grid[cell_ix(150, 7)] == 0xC4);
            g.p.x = 150 * 16 + 3.0f; g.p.y = (float)(HUD_H + 7 * 16) - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
            g.cam_x = g.p.x - 112.0f;
            step(&g, in, 3);
            in.a = true; in.b = true;
            for (int f = 0; f < 90; f++) {
                /* Steer toward the pipe top centre (col 152, x=2432..2463): release/brake with
                 * Left after x ~ 2422 so the original standing jump lands centred and slow. */
                in.right = (g.p.x < 2421.0f);
                in.left = (g.p.x > 2424.0f);
                game_tick(&g, in);
                if (f > 12 && g.p.on_ground) { blk_land = 1; break; }
            }
            in.a = false; in.b = false; in.right = false; in.left = false;
            int on_top = (blk_land && fabsf(g.p.y - 66.0f) < 1.5f && g.p.x >= 2426.0f && g.p.x <= 2460.0f);
            if (on_top) {
                for (int f = 0; f < 40; f++) {   /* centre and stop on the pipe top */
                    if (g.p.x >= 2439.0f && g.p.x <= 2445.0f && fabsf(g.p.vx) < 0.05f) break;
                    in.right = (g.p.x < 2439.0f); in.left = (g.p.x > 2445.0f);
                    game_tick(&g, in);
                }
                in.right = false; in.left = false;
                step(&g, in, 2);
                in.down = true; step(&g, in, 2); in.down = false;
                blk_pipe = (g.pipe_scene == 4 && g.pipe_area == 101 && g.pipe_page == 12);
                step(&g, in, 60);
                blk_page = (g.lvl && g.lvl->grid_off == LEVELS[31].grid_off && fabsf(g.cam_x - 3072.0f) < 0.01f &&
                            fabsf(g.p.x - 3130.0f) < 0.01f && g.pipe_scene == 8);
            }
        }
        /* pipe 228 -> underwater tunnel (area pointer 2): emerge from pipe col 3, swim right
         * into the sideways water pipe at col 68 rows 5-6 -> 8-4 page 16 (final section) */
        int tun_ok = 0, tun_stand = 0, tun_exit = 0, tun_final = 0;
        {
            memset(&in, 0, sizeof(in));
            game_init(&g); game_start(&g, 0, 8, 4); step(&g, in, 125);
            g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
            g.p.x = (float)(228 * 16 + 7); g.p.y = (float)(HUD_H + 6 * 16) - 30.0f;
            g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
            g.cam_x = g.p.x - 112.0f;
            step(&g, in, 2);
            in.down = true; step(&g, in, 2); in.down = false;
            int enter_ok = (g.pipe_scene == 4 && g.pipe_area == 2 && g.pipe_page == 0);
            step(&g, in, 60);
            tun_ok = (enter_ok && g.lvl && g.lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off &&
                      g.world == 8 && g.level == 4 && g.level_index == 31 && g.lvl->area_type == 0 &&
                      fabsf(g.cam_x) < 0.01f && fabsf(g.cam_max_x - 896.0f) < 0.01f &&
                      fabsf(g.p.x - 58.0f) < 0.01f && g.pipe_scene == 8 && g.p.power == 1 &&
                      g.cell[cell_ix(68, 5)] == CT_SOLID && g.cell[cell_ix(68, 6)] == CT_SOLID);
            for (int f = 0; f < 140 && g.pipe_scene == 8; f++) game_tick(&g, in);
            tun_stand = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 &&
                         fabsf(g.p.y - 146.0f) < 0.01f && g.p.x >= 3 * 16 + 6 && g.p.x <= 3 * 16 + 14);
            if (tun_stand) {
                g.p.x = 68.0f * 16.0f - 20.0f; g.p.y = 100.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
                g.p.xs_speed = 8; g.p.facing = 1; g.p.state = 0; g.p.on_ground = 0;
                memset(&in, 0, sizeof(in)); in.right = true;
                int trig = 0;
                for (int f = 0; f < 130; f++) {
                    game_tick(&g, in);
                    if (g.pipe_scene == 5 || g.pipe_scene == 6) { trig = 1; break; }
                }
                for (int f = 0; f < 320 && g.pipe_scene != 8; f++) game_tick(&g, in);
                in.right = false;
                tun_exit = (trig && g.lvl && g.lvl->grid_off == LEVELS[31].grid_off &&
                            g.world == 8 && g.level == 4 && g.level_index == 31 &&
                            fabsf(g.cam_x - 4096.0f) < 0.01f && fabsf(g.p.x - 4154.0f) < 0.01f &&
                            g.pipe_scene == 8 && g.p.power == 1 && g.p.behind_bg == 1);
                for (int f = 0; f < 140 && g.pipe_scene == 8; f++) game_tick(&g, in);
                int ep266 = 0;
                for (int k = 0; k < g.n_enter_pipes; k++)
                    if (g.enter_pipes[k].col == 266 && g.enter_pipes[k].row == 9 && g.enter_pipes[k].page == 1)
                        ep266 = 1;
                tun_final = (g.pipe_scene == 0 && g.p.on_ground == 1 && g.p.behind_bg == 0 &&
                             fabsf(g.p.y - 146.0f) < 0.01f && g.p.x >= 259 * 16 + 6 && g.p.x <= 259 * 16 + 14 &&
                             g.has_axe && g.cell[cell_ix(301, 6)] == CT_AXE &&
                             g.cell[cell_ix(288, 8)] == CT_BRIDGE && g.cell[cell_ix(300, 8)] == CT_BRIDGE &&
                             g.cell[cell_ix(277, 11)] == CT_EMPTY && g.cell[cell_ix(282, 11)] == CT_SOLID &&
                             g.cell[cell_ix(259, 9)] == CT_PIPE && ep266);
            }
        }
        int ok = list_ok && cases_ok && blk_ok && blk_land && blk_pipe && blk_page &&
                 tun_ok && tun_stand && tun_exit && tun_final;
        printf("TEST 8-4 pipe route: list=%d(bad=%d) traps/fwd=%d(bad=%d) blk=%d land=%d pipe=%d page=%d "
               "tunnel=%d stand=%d exit=%d final=%d ok=%d\n",
               list_ok, bad_list, cases_ok, bad_case, blk_ok, blk_land, blk_pipe, blk_page,
               tun_ok, tun_stand, tun_exit, tun_final, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 8-4 underwater tunnel enemy stream (E_WaterArea3, area pointer 2):
     *   E_WaterArea3 bytes (original code 4766-4769):
     *     47 9b | cb 07 | fa 1d | 86 9b | 3a 87 | 56 07 | 88 1b | 07 9d | 2e 65 f0 | ff
     *   -> page 1: x=320 y=112 $1b, x=448 y=176 $07, x=496 y=160 $1d;
     *      page 2: x=640 y=96 $1b; page 3: x=816 y=160 $07, x=848 y=96 $07,
     *      x=896 y=128 $1b; page 4: x=1024 y=112 $1d; link -> area 101 page 16.
     *   Port records: 5 firebars (3 short CW $1b at 324/116, 644/100, 900/132 and 2 short
     *   CCW $1d at 500/164, 1028/116 after the InitShortFirebar +4 offset) and 3 Bloobers
     *   at x 448/816/848 (sprite top y = data y + 8: 184/168/104). ---- */
    {
        Game g; GameInput in; memset(&in, 0, sizeof(in));
        game_init(&g); game_start(&g, 0, 8, 4); step(&g, in, 125);
        g.p.power = 1; g.p.crouch = 0; g.p.state = 0;
        g.p.x = (float)(228 * 16 + 7); g.p.y = (float)(HUD_H + 6 * 16) - 30.0f;
        g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
        g.cam_x = g.p.x - 112.0f;
        step(&g, in, 2);
        in.down = true; step(&g, in, 2); in.down = false;
        int enter_ok = (g.pipe_scene == 4 && g.pipe_area == 2 && g.pipe_page == 0);
        step(&g, in, 60);
        int in_tunnel = (enter_ok && g.lvl && g.lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off &&
                         g.lvl->en_start == WATER_TUNNEL_LEVEL.en_start && g.lvl->en_count == 8);
        /* RendTerr (original code 3217-3224): AreaType 0 (water) in World 8 fills the terrain with
         * the castle wall metatile $62 instead of TerrainMetatiles[0] ($69).  The tunnel grid
         * must therefore be 676 green castle bricks ($62) plus water ($87 x558, $86 surface x4)
         * and pipes ($10..$15, $6b/$6c) - no $69 cells.  The firebar pivots stay at the original
         * open-water coordinates (RendTerr never placed blocks there; verified in FCEUX). */
        int terr_ok = (in_tunnel != 0);
        if (terr_ok) {
            const uint8_t *tg = LEVEL_GRID + WATER_TUNNEL_LEVEL.grid_off;
            int n62 = 0, n69 = 0, n87 = 0, n86 = 0;
            for (int i = 0; i < 96 * 13; i++) {
                if (tg[i] == 0x62) n62++;
                else if (tg[i] == 0x69) n69++;
                else if (tg[i] == 0x87) n87++;
                else if (tg[i] == 0x86) n86++;
            }
            terr_ok = (n62 == 676 && n69 == 0 && n87 == 558 && n86 == 4 &&
                       tg[0 * 13 + 0] == 0x62 && tg[39 * 13 + 1] == 0x62 &&
                       tg[20 * 13 + 5] == 0x87 && tg[3 * 13 + 9] == 0x12 && tg[3 * 13 + 10] == 0x14);
        }
        static const uint8_t TW[8][4] = {
            {64, 1, 112, 21}, {192, 1, 176, 8}, {240, 1, 160, 13}, {128, 2, 96, 21},
            {48, 3, 160, 8}, {80, 3, 96, 8}, {128, 3, 128, 21}, {0, 4, 112, 13}
        };
        int sp_ok = (g.nspawns == 8);
        if (sp_ok) {
            for (int k = 0; k < 8; k++) {
                const EnemyDef *d = &g.spawns[k];
                if (d->xlo != TW[k][0] || d->xhi != TW[k][1] || d->y != TW[k][2] || d->type != TW[k][3])
                    sp_ok = 0;
            }
        }
        for (int f = 0; f < 140 && g.pipe_scene == 8; f++) game_tick(&g, in);
        int stand_ok = (g.pipe_scene == 0 && g.p.on_ground == 1);
        int seen = 0, params_ok = 1;
        static const float CAMS[5] = { 30.0f, 230.0f, 420.0f, 620.0f, 760.0f };
        for (int ci = 0; ci < 5; ci++) {
            g.cam_x = CAMS[ci];
            g.p.x = CAMS[ci] + 8.0f;
            g.p.invuln = 100000;
            game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++) {
                Enemy *e = &g.enemies[i];
                if (!e->active) continue;
                if (game_is_firebar(e->type)) {
                    int want_bit = 0, want_dir = 0, want_speed = 0x28;
                    float wx = 0, wy = 0;
                    if (e->type == EN_FIREBAR_1B) {
                        if (fabsf(e->x - 324.0f) < 0.01f && fabsf(e->y - 116.0f) < 0.01f) { want_bit = 1; wx = 324; wy = 116; }
                        else if (fabsf(e->x - 644.0f) < 0.01f && fabsf(e->y - 100.0f) < 0.01f) { want_bit = 8; wx = 644; wy = 100; }
                        else if (fabsf(e->x - 900.0f) < 0.01f && fabsf(e->y - 132.0f) < 0.01f) { want_bit = 64; wx = 900; wy = 132; }
                    } else if (e->type == EN_FIREBAR) {
                        if (fabsf(e->x - 500.0f) < 0.01f && fabsf(e->y - 164.0f) < 0.01f) { want_bit = 2; wx = 500; wy = 164; }
                        else if (fabsf(e->x - 1028.0f) < 0.01f && fabsf(e->y - 116.0f) < 0.01f) { want_bit = 128; wx = 1028; wy = 116; }
                        want_dir = 0x10;
                    }
                    if (want_bit) {
                        seen |= want_bit;
                        if (e->fb_speed != want_speed || e->fb_dir != want_dir || e->fb_long != 0 ||
                            fabsf(e->x - wx) > 0.01f || fabsf(e->y - wy) > 0.01f) params_ok = 0;
                    }
                } else if (e->type == EN_BLOOBER) {
                    if (fabsf(e->x - 448.0f) < 8.0f && fabsf(e->y - 184.0f) < 8.0f) seen |= 4;
                    else if (fabsf(e->x - 816.0f) < 8.0f && fabsf(e->y - 168.0f) < 8.0f) seen |= 16;
                    else if (fabsf(e->x - 848.0f) < 8.0f && fabsf(e->y - 104.0f) < 8.0f) seen |= 32;
                }
            }
        }
        int ok = in_tunnel && terr_ok && sp_ok && stand_ok && seen == 0xff && params_ok;
        printf("TEST 8-4 water tunnel enemies: tunnel=%d terrain=$62=%d spawns=%d seen=0x%02x params=%d ok=%d\n",
               in_tunnel, terr_ok, g.nspawns, seen, params_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Vertical pipe entry only when Mario stands centred on the pipe top.  Original
     * HandlePipeEntry (12270) checks the two foot metatiles: left probe (Player_X_Position+3)
     * must be the pipe top-left metatile $10 and right probe (+12) the top-right metatile $11,
     * i.e. original X_Position in [x0+4, x0+12]; the port hit box is shifted by +2
     * (p.x = X+2) so p.x must be in [x0+6, x0+14].  Off-centre positions (even with both feet
     * on the pipe top) must not enter.  Verified against the original ROM (block buffer with
     * $10/$11 patched in): X offsets 4..12 enter, 3 and 13 do not. ---------------------- */
    {
        static const float offs[9] = { -2.0f, 2.0f, 5.0f, 6.0f, 10.0f, 14.0f, 15.0f, 18.0f, 24.0f };
        static const int   want[9] = { 0,     0,    0,    1,    1,     1,     0,     0,     0 };
        int bad = 0, got = 0;
        for (int k = 0; k < 2; k++) {
            int col = k ? 103 : 57;              /* 1-1 fourth pipe / 1-2 first pipe */
            float top = k ? 160.0f : 144.0f;
            for (int i = 0; i < 9; i++) {
                GameInput pi; memset(&pi, 0, sizeof(pi));
                game_init(&g);
                game_start(&g, 1, 1, k ? 2 : 1);
                step(&g, pi, 125);
                memset(g.enemies, 0, sizeof(g.enemies));
                g.p.power = 0; g.p.crouch = 0;
                g.p.x = (float)(col * TS) + offs[i];
                g.p.y = top - 16.0f;             /* small Mario feet on the pipe top */
                g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
                g.cam_x = g.p.x - 112.0f;
                step(&g, pi, 2);
                pi.down = true; step(&g, pi, 2); pi.down = false;
                int entered = (g.pipe_scene == 4);
                if (entered) got |= 1 << (k * 9 + i);
                if (entered != want[i]) bad++;
            }
        }
        printf("TEST pipe centering: 1-1(57) & 1-2(103) enter only at offsets 6..14: bad=%d mask=%03x\n", bad, got);
        if (bad == 0) pass++; else fail++;
    }

    /* ---- power-up grows out of the block (GrowThePowerUp): big Mario bumps the power-up
     *      ? block (col 21, row 7, top y = 144) -> fire flower starts at the block's X and
     *      top, rises 17 pixels one pixel every 4th frame (FrameCounter & 3 == 0), is hidden
     *      for the first 5 steps (y = 140 when first drawn, 4 px poking above the block),
     *      then emerges behind the block and ends flush with its top (y = 128) ------- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.power = 1; g.p.crouch = 0;
    g.p.x = 21.0f * TS + 2.0f; g.p.y = 208.0f - 30.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 200.0f;
    step(&g, in, 2);
    in.a = true;
    for (int f = 0; f < 30 && !g.items[0].active; f++) game_tick(&g, in);
    in.a = false;
    Item *fi = &g.items[0];
    /* the rise may already have made its first step on the spawn tick itself (tick & 3 == 0) */
    int fl_spawn_ok = (fi->active && fi->kind == ITEM_FLOWER && fabsf(fi->x - 336.0f) < 0.01f &&
                       ((fabsf(fi->y - 145.0f) < 0.01f && fi->emerge == ITEM_EMERGE_STEPS) ||
                        (fabsf(fi->y - 144.0f) < 0.01f && fi->emerge == ITEM_EMERGE_STEPS - 1)));
    int fl_start_emerge = fi->emerge;
    int fl_cadence_ok = 1, fl_steps = 0, fl_vis_y = -1, fl_prev_y = fi->y;
    for (int f = 0; f < 90 && fi->emerge > 0; f++) {
        int before = fi->emerge;
        game_tick(&g, in);
        if (fi->emerge != before) {
            /* every rise happens on a frame with tick & 3 == 0 and is exactly 1 px down */
            if ((g.tick & 3) != 0 || fabsf((fl_prev_y - fi->y) - 1.0f) > 0.01f) fl_cadence_ok = 0;
            fl_prev_y = fi->y; fl_steps++;
        }
        if (ITEM_EMERGE_STEPS - fi->emerge == ITEM_EMERGE_HIDDEN) fl_vis_y = (int)fi->y;
    }
    int fl_done_ok = (fi->emerge == 0 && fi->active && fl_steps == fl_start_emerge && fl_cadence_ok &&
                      fl_vis_y == 140 && fabsf(fi->x - 336.0f) < 0.01f && fabsf(fi->y - 128.0f) < 0.01f &&
                      fi->vx == 0.0f);
    step(&g, in, 60);
    int fl_still_ok = (fi->active && fi->emerge == 0 && fabsf(fi->x - 336.0f) < 0.01f &&
                       fabsf(fi->y - 128.0f) < 0.01f && fi->vx == 0.0f);
    printf("TEST item emerge flower: spawn=%d steps=%d cadence=%d first_y=%d done=%d still=%d y=%.0f\n",
           fl_spawn_ok, fl_steps, fl_cadence_ok, fl_vis_y, fl_done_ok, fl_still_ok, fi->y);
    if (fl_spawn_ok && fl_done_ok && fl_still_ok) pass++; else fail++;

    /* small Mario bumps the same block -> mushroom rolls off to the right at 1 px/frame */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.x = 21.0f * TS + 2.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 200.0f;
    step(&g, in, 2);
    in.a = true;
    for (int f = 0; f < 30 && !g.items[0].active; f++) game_tick(&g, in);
    in.a = false;
    fi = &g.items[0];
    int mu_kind_ok = (fi->active && fi->kind == ITEM_MUSHROOM);
    for (int f = 0; f < 120 && fi->emerge > 0; f++) game_tick(&g, in);
    /* the step that finishes the emerge sets vx but does not move the item yet */
    int mu_out_ok = (fi->emerge == 0 && fabsf(fi->x - 336.0f) < 0.01f && fabsf(fi->y - 128.0f) < 0.01f && fi->vx == 1.0f);
    step(&g, in, 20);
    int mu_roll_ok = (fabsf(fi->x - 356.0f) < 0.01f && fabsf(fi->y - 128.0f) < 0.01f);
    printf("TEST item emerge mushroom: kind=%d out=%d roll=%d x=%.0f y=%.0f vx=%.2f\n",
           mu_kind_ok, mu_out_ok, mu_roll_ok, fi->x, fi->y, fi->vx);
    if (mu_kind_ok && mu_out_ok && mu_roll_ok) pass++; else fail++;

    /* ---- stomp bounce (HandleStompedShellE -> SBnce: Player_Y_Speed = $fc): stomping a koopa
     *      keeps the horizontal speed (Mario bounces forward over the enemy and lands past
     *      it, not bouncing on it again), rises ~20 px without A, and while A is held the
     *      low held-jump gravity (JumpSwimSub) gives the high ~62 px bounce -------------- */
    for (int variant = 0; variant < 2; variant++) {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        Enemy *ke = &g.enemies[0];
        memset(ke, 0, sizeof(*ke));
        ke->active = true; ke->type = EN_KOOPA_GREEN; ke->x = 96.0f; ke->y = 208.0f - 24.0f; ke->w = 14; ke->h = 24;
        ke->vx = -0.5f; ke->dir = -1; ke->on_ground = 1; ke->pal = 1;
        g.cam_x = 0.0f;
        g.p.x = 100.0f; g.p.y = 184.0f - 6.0f - 16.0f; g.p.vx = 1.55f; g.p.vy = 1.0f; g.p.on_ground = 0; g.p.facing = 1;
        in.right = true; in.a = (variant == 1);
        int stomps = 0, stomp_f = -1, land_f = -1;
        float vx_at_stomp = 0.0f, feet_at_stomp = 0.0f, min_feet = 1000.0f, prev_vy = 1.0f;
        float shell_x = 0.0f, shell_w = 0.0f;
        for (int f = 0; f < 90; f++) {
            game_tick(&g, in);
            float feet = g.p.y + 16.0f;
            if (g.p.vy < -4.0f && prev_vy > 0.0f) {
                stomps++;
                if (stomp_f < 0) {
                    stomp_f = f; vx_at_stomp = g.p.vx; feet_at_stomp = feet;
                    shell_x = ke->x; shell_w = (float)ke->w;
                }
            }
            if (stomp_f >= 0) {
                if (feet < min_feet) min_feet = feet;
                if (land_f < 0 && f > stomp_f + 2 && g.p.on_ground) land_f = f;
            }
            prev_vy = g.p.vy;
        }
        float rise = feet_at_stomp - min_feet;
        int ok = (stomps == 1 && ke->state == 3 && vx_at_stomp >= 1.5f && land_f > stomp_f &&
                  g.p.x >= shell_x + shell_w && g.mode == GM_PLAY &&
                  (variant == 0 ? (rise >= 18.0f && rise <= 23.0f) : (rise >= 55.0f && rise <= 68.0f)));
        printf("TEST stomp bounce (A=%d): stomps=%d rise=%.1f air=%d vx=%.2f land_x=%.1f shell=%.0f+%.0f mode=%d ok=%d\n",
               variant, stomps, rise, land_f - stomp_f, vx_at_stomp, g.p.x, shell_x, shell_w, g.mode, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- flagpole: jumping onto the pole, Mario slides down to Player_Y_Position $9e (feet
     *      190, just above the base block) and WAITS there until the flag has come all the
     *      way down (FlagpoleRoutine: the flag descends 2 px/frame to Y = $ab = 171 and only
     *      then GiveFPScr starts PlayerEndLevel); afterwards he shimmies off the pole to the
     *      right (+14 px, 24 frames, +4 px), drops to the ground and walks to the castle while
     *      the flag stays at the bottom.  A low grab (feet >= 194) skips the flag animation. */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2750.0f;
        /* original X = 3158 (p.x = flag_x - 8): right probe X+13 = 3171 is in the pole column
         * 198 (3168..3183) and the X low nibble is 6, so the side probes grab the shaft $25 */
        g.p.x = g.flag_x - 8.0f; g.p.y = 80.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 0;
        g.time_left = 300; g.timer_ticks = 0;
        step(&g, in, 1);
        int grabbed = (g.flag_phase == 1 && g.flag_y == 49.0f);
        float x_hang = g.p.x;
        int wait_frames = 0, feet_stop = 0, flag_at_release = 0, waiting_on_pole = 0;
        int face_on_pole = (g.p.facing == 1); /* hanging on the left side of the pole: faces right */
        for (int f = 0; f < 200 && g.flag_phase == 1; f++) {
            game_tick(&g, in);
            wait_frames++;
            float feet = g.p.y + 16.0f;
            if (g.flag_phase == 1) {
                feet_stop = (int)feet;
                if (feet >= 190.0f && g.flag_y < 170.0f) waiting_on_pole++;
                if (g.p.facing != 1) face_on_pole = 0;
            } else {
                flag_at_release = (int)g.flag_y;
            }
        }
        int face_release = (g.p.facing == 1); /* frame of GiveFPScr: not turned yet */
        int released_ok = (g.flag_phase == 2 && flag_at_release == 171 && wait_frames == 62 &&
                           feet_stop >= 190 && feet_stop <= 191 && waiting_on_pole >= 10 &&
                           fabsf(g.p.x - x_hang) < 0.01f);
        float hop1_x = 0.0f, hop2_x = 0.0f, land_feet = 0.0f, walk_x0 = 0.0f;
        int hang_frames = -1, landed_f = -1, walk_f = -1;
        /* Facing (original PlayerFacingDir: 1 = right, 2 = left): ClimbingSub stores
         * Left_Right_Buttons EOR 3 while shimmying, and PlayerEndLevel forces Right, so the
         * +14 px shimmy to the right side of the pole turns Mario to face the pole (left).
         * He hangs there facing left, still faces left during the +4 px slip off the pole,
         * and only the first frame back on his feet (OnGroundStateSub takes the forced Right)
         * turns him to face right for the run to the castle.  Checked frame by frame in the
         * original ROM: sub 5 frames 2..31 have PlayerFacingDir = 2, frame 32 onward = 1. */
        int face_left_hold = 1, face_left_fall = 1, face_turn_ok = 1;
        for (int f = 1; f <= 120; f++) {
            game_tick(&g, in);
            if (f == 1) hop1_x = g.p.x;
            if (f > 1 && hop2_x == 0.0f && g.p.x > hop1_x + 0.1f) { hop2_x = g.p.x; hang_frames = f - 2; }
            if (f <= 25 && g.p.facing != -1) face_left_hold = 0; /* right of the pole, facing it */
            if (landed_f < 0 && g.p.on_ground) {
                landed_f = f; land_feet = g.p.y + 16.0f; walk_x0 = g.p.x;
                if (g.p.facing != 1) face_turn_ok = 0;
            } else if (landed_f < 0) {
                if (f > 25 && g.p.facing != -1) face_left_fall = 0;
            } else if (g.p.facing != 1) face_turn_ok = 0;
            if (landed_f >= 0 && g.p.x > walk_x0 + 5.0f) { walk_f = f; break; }
        }
        int flag_stays = (fabsf(g.flag_y - 171.0f) < 0.01f);
        int hop_ok = (fabsf(hop1_x - (x_hang + 14.0f)) < 0.01f && fabsf(hop2_x - (x_hang + 18.0f)) < 0.01f &&
                      hang_frames == 23 && landed_f > 25 && fabsf(land_feet - 208.0f) < 0.01f && walk_f > landed_f);
        int facing_ok = face_on_pole && face_release && face_left_hold && face_left_fall && face_turn_ok;
        printf("TEST flagpole wait: grabbed=%d frames=%d feet=%d wait_pole=%d flag_at_release=%d released=%d hop=+%.0f/+%.0f hold=%d land_f=%d walk=%d flag_stays=%d facing=%d (pole=%d rel=%d hold=%d slip=%d turn=%d)\n",
               grabbed, wait_frames, feet_stop, waiting_on_pole, flag_at_release, released_ok,
               hop1_x - x_hang, hop2_x - x_hang, hang_frames, landed_f, walk_f > landed_f, flag_stays,
               facing_ok, face_on_pole, face_release, face_left_hold, face_left_fall, face_turn_ok);
        if (grabbed && released_ok && hop_ok && flag_stays && facing_ok) pass++; else fail++;

        /* low grab (jumping only 9..14 px: Player_Y_Position $a2..$a7, feet >= 194): the side
         * probes reach the shaft $25 in row 9.  PlayerBGCollision runs in GameRoutines
         * (sub 8, PlayerCtrlRoutine) and FlagpoleRoutine later in the same GameCoreRoutine
         * frame, so on the grab frame itself sub 4 -> GiveFPScr -> sub 5: the 100 points are
         * awarded at once, the flag stays at the top (Y = 48) and the floatey number stays at
         * Y = $b0 = 176.  On the ground (Y = 176) the probe would hit the base block $61 and
         * cannot grab. */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2750.0f;
        g.p.x = g.flag_x - 8.0f; g.p.y = 181.0f; g.p.vx = 0.0f; g.p.vy = -2.0f; g.p.on_ground = 0;
        g.time_left = 300; g.timer_ticks = 0;
        int low_s0 = g.score[0];
        step(&g, in, 1);
        int low_grabbed = (g.flag_phase == 2 && g.flag_y == 48.0f &&
                           g.flag_fnum_y == 176.0f && g.flag_score_idx == 4 && g.flag_bonus == 100);
        int low_paid = (g.score[0] == low_s0 + 100);
        step(&g, in, 60);
        int low_ok = (fabsf(g.flag_y - 48.0f) < 0.01f && fabsf(g.flag_fnum_y - 176.0f) < 0.01f &&
                      g.score[0] == low_s0 + 100);
        printf("TEST flagpole low grab: grabbed=%d paid=%d flag_up=%d number_stays=%d\n",
               low_grabbed, low_paid, low_ok, fabsf(g.flag_fnum_y - 176.0f) < 0.01f);
        if (low_grabbed && low_paid && low_ok) pass++; else fail++;

        /* Flagpole floatey number and score by height (FlagpoleCollision, FlagpoleRoutine,
         * FlagpoleGfxHandler): FlagpoleScore is looked up in FlagpoleYPosData { $18, $22, $50,
         * $68, $90 } (ChkFlagpoleYPosLoop starts at index 4 and walks down to 1; index 0 when
         * Player_Y_Position is below $22):  Y < $22 -> 5000,  $22..$4f -> 2000,  $50..$67 ->
         * 800,  $68..$8f -> 400,  >= $90 -> 100.  The points are not added at the touch:
         * FlagpoleRoutine awards them (GiveFPScr) when the flag has slid down to Y >= $aa
         * (170), the same frame sub 4 switches to sub 5 (PlayerEndLevel).  The floatey number
         * starts at Y = $b0 (176), rises 2 px on every frame the flag descends 2 px (after
         * the 1 px / -2 px grab frame) and freezes once GiveFPScr fires: 176 - 2 - 2*61 = 52
         * after the 62-frame slide, then stays there.  Checked for small and big Mario at
         * both sides of every threshold. */
        {
            static const int TEST_Y[10] = { 0x17, 0x18, 0x21, 0x22, 0x4f, 0x50, 0x67, 0x68, 0x8f, 0x90 };
            static const int TEST_IDX[10] = { 0, 0, 0, 1, 1, 2, 2, 3, 3, 4 };
            static const int TEST_PTS[5] = { 5000, 2000, 800, 400, 100 };
            int cases_ok = 1, big_cases_ok = 1;
            for (int big = 0; big < 2; big++) {
                for (int t = 0; t < 10; t++) {
                    start_game(&g, 1);
                    memset(&in, 0, sizeof(in));
                    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
                    g.cam_x = 2750.0f;
                    int h = big ? 30 : 16;
                    g.p.power = big;
                    g.p.x = g.flag_x - 8.0f;
                    g.p.y = (float)(TEST_Y[t] + 32 - h);
                    g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
                    g.time_left = 300; g.timer_ticks = 0;
                    int s0 = g.score[0];
                    int idx = TEST_IDX[t];
                    step(&g, in, 1);
                    int grabbed = (g.flag_phase == 1 && fabsf(g.flag_y - 49.0f) < 0.01f &&
                                   fabsf(g.flag_fnum_y - 174.0f) < 0.01f);
                    int state_ok = (g.flag_score_idx == idx && g.flag_bonus == TEST_PTS[idx] &&
                                    g.score[0] == s0);
                    int ticks = 0, fnum_ok = 1;
                    for (int f = 0; f < 200 && g.flag_phase == 1; f++) {
                        game_tick(&g, in);
                        ticks++;
                        if (g.flag_phase == 1) {
                            if (fabsf(g.flag_y - (49.0f + 2.0f * (float)ticks)) > 0.01f ||
                                fabsf(g.flag_fnum_y - (174.0f - 2.0f * (float)ticks)) > 0.01f)
                                fnum_ok = 0;
                        }
                    }
                    int paid_ok = (g.flag_phase == 2 && ticks == 62 &&
                                   fabsf(g.flag_y - 171.0f) < 0.01f &&
                                   fabsf(g.flag_fnum_y - 52.0f) < 0.01f &&
                                   g.score[0] == s0 + TEST_PTS[idx]);
                    step(&g, in, 40);
                    int stays_ok = (fabsf(g.flag_fnum_y - 52.0f) < 0.01f &&
                                    fabsf(g.flag_y - 171.0f) < 0.01f &&
                                    g.score[0] == s0 + TEST_PTS[idx]);
                    if (!(grabbed && state_ok && fnum_ok && paid_ok && stays_ok)) {
                        if (big) big_cases_ok = 0; else cases_ok = 0;
                        printf("TEST flagpole score popup (%s Y=$%02x): grabbed=%d state=%d fnum=%d paid=%d(t=%d y=%.0f n=%.0f sc=%d) stays=%d idx=%d bonus=%d\n",
                               big ? "big" : "small", TEST_Y[t], grabbed, state_ok, fnum_ok, paid_ok,
                               ticks, g.flag_y, g.flag_fnum_y, g.score[0] - s0, stays_ok,
                               g.flag_score_idx, g.flag_bonus);
                    }
                }
            }
            printf("TEST flagpole score popup: small=%d big=%d (10 heights $17..$90 -> 5000/2000/800/400/100; number 176->52, score paid at GiveFPScr)\n",
                   cases_ok, big_cases_ok);
            if (cases_ok && big_cases_ok) pass++; else fail++;
        }
    }

    /* ---- shrink after damage (ForceInjury -> PlayerInjuryBlink, subroutine $0a): big Mario
     *      hit by an enemy becomes small at once (the feet stay), is frozen for 15 frames
     *      (TimerControl $ff..$f1), then controllable again for frames 16..54 while the
     *      change-size animation (alternating small/big swim frames, chosen in the renderer
     *      from state_timer 40..1) plays; 55 frames in total, then normal play returns while
     *      Mario stays invulnerable/blinking for 221 frames (InjuryTimer 8 * 21); the level
     *      timer is halted during the whole routine ---- */
    start_game(&g, 1);
    memset(&in, 0, sizeof(in));
    g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
    g.p.power = 1; g.p.crouch = 0;
    g.p.x = 100.0f; g.p.y = 178.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
    g.time_left = 400; g.timer_ticks = 0;
    Enemy *se = &g.enemies[0];
    memset(se, 0, sizeof(*se));
    se->active = true; se->type = EN_GOOMBA; se->x = 104.0f; se->y = 208.0f - 16.0f; se->w = 14; se->h = 16;
    se->vx = 0.0f; se->dir = 1; se->on_ground = 1; se->pal = 1;
    in.right = true; /* held the whole time: must be ignored while frozen */
    game_tick(&g, in); /* hit frame d=0 */
    se->active = false;
    int sh_hit_ok = (g.p.power == 0 && g.p.state == 1 && g.p.state_timer == 55 && g.p.invuln == 221 &&
                     fabsf((g.p.y + 16.0f) - 208.0f) < 0.01f);
    float x_hit = g.p.x;
    int sh_frozen_ok = 1, sh_control_ok = 1, sh_resume_d = -1, sh_end_d = -1;
    int ticks_at_hit = g.timer_ticks; /* one timer tick happened on the hit frame itself */
    for (int d = 1; d <= 230; d++) {
        game_tick(&g, in);
        if (d <= 15) {
            if (fabsf(g.p.x - x_hit) > 0.01f || g.p.state != 1 || g.p.state_timer != 55 - d) sh_frozen_ok = 0;
            if (g.timer_ticks != ticks_at_hit) sh_control_ok = 0;
        }
        if (d >= 16 && d <= 54) {
            if (g.p.state != 1 || g.p.vx <= 0.0f || g.p.state_timer != 55 - d) sh_control_ok = 0;
            if (sh_resume_d < 0 && g.p.x > x_hit + 0.05f) sh_resume_d = d;
            if (g.timer_ticks != ticks_at_hit) sh_control_ok = 0; /* level timer halted while shrinking */
        }
        if (d == 55) {
            if (g.p.state != 0) sh_control_ok = 0; else sh_end_d = d;
        }
    }
    int sh_inv_ok = (g.p.invuln == 0);
    printf("TEST shrink sequence: hit=%d frozen=%d control=%d resume_d=%d end_d=%d invuln_left=%d state=%d\n",
           sh_hit_ok, sh_frozen_ok, sh_control_ok, sh_resume_d, sh_end_d, g.p.invuln, g.p.state);
    if (sh_hit_ok && sh_frozen_ok && sh_control_ok && sh_resume_d == 16 && sh_end_d == 55 && sh_inv_ok) pass++; else fail++;

    /* ---- EnemiesCollision (enemy vs enemy): walking enemies that touch each other turn
     *      around and walk apart instead of passing through each other; a walking enemy turns
     *      away from a resting shell; a sliding shell knocks a goomba out (upside-down, +100);
     *      two sliding shells knock each other out; the flying paratroopa itself does not turn
     *      but the goomba it touches does --------------------------------------------- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        Enemy *a = &g.enemies[0], *b = &g.enemies[1];
        memset(a, 0, sizeof(*a)); memset(b, 0, sizeof(*b));
        a->active = true; a->type = EN_GOOMBA; a->x = 96.0f; a->y = 208.0f - 16.0f; a->w = 14; a->h = 16;
        a->vx = 0.5f; a->dir = 1; a->on_ground = 1; a->pal = 1;
        b->active = true; b->type = EN_KOOPA_GREEN; b->x = 126.0f; b->y = 208.0f - 24.0f; b->w = 14; b->h = 24;
        b->vx = -0.5f; b->dir = -1; b->on_ground = 1; b->pal = 1;
        float min_gap = 999.0f;
        int flipped_at = -1, reflip = 0, went_through = 0;
        for (int f = 0; f < 100; f++) {
            game_tick(&g, in);
            float gap = b->x - a->x;
            if (!(a->vx < 0.0f && b->vx > 0.0f) && gap < min_gap) min_gap = gap;
            if (flipped_at < 0 && a->vx < 0.0f && b->vx > 0.0f) flipped_at = f;
            else if (flipped_at >= 0 && !(a->vx < 0.0f && b->vx > 0.0f)) reflip = 1;
            if (gap < -8.0f) went_through = 1;
            if (f == flipped_at) { /* on the flip tick the pair latch (bit 0 on slot 1) is set */
                if (!(b->collide_bits & 1u)) reflip = 1;
            }
        }
        int pair_ok = (flipped_at >= 0 && !reflip && !went_through && b->x - a->x > 40.0f &&
                       a->state == 0 && b->state == 0 && a->active && b->active);
        printf("TEST enemy collide: flipped_f=%d reflip=%d through=%d final_gap=%.1f vx_a=%.2f vx_b=%.2f dir_a=%d dir_b=%d\n",
               flipped_at, reflip, went_through, b->x - a->x, a->vx, b->vx, a->dir, b->dir);
        if (pair_ok) pass++; else fail++;

        /* goomba walks into a resting shell: goomba turns around, shell does not move */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        a = &g.enemies[0]; b = &g.enemies[1];
        memset(a, 0, sizeof(*a)); memset(b, 0, sizeof(*b));
        a->active = true; a->type = EN_GOOMBA; a->x = 96.0f; a->y = 208.0f - 16.0f; a->w = 14; a->h = 16;
        a->vx = 0.5f; a->dir = 1; a->on_ground = 1; a->pal = 1;
        b->active = true; b->type = EN_KOOPA_RED; b->state = 3; b->x = 136.0f; b->y = 208.0f - 14.0f; b->w = 14; b->h = 14;
        b->vx = 0.0f; b->dir = 1; b->on_ground = 1; b->pal = 2; b->timer = 300;
        float shell_x = b->x;
        int turned = 0;
        for (int f = 0; f < 120; f++) {
            game_tick(&g, in);
            if (a->vx < 0.0f) turned = 1;
        }
        int shell_ok = (turned && b->state == 3 && fabsf(b->x - shell_x) < 0.01f && a->x < shell_x - 25.0f);
        printf("TEST enemy vs shell: turned=%d shell_state=%d shell_moved=%.1f goomba_x=%.1f\n",
               turned, b->state, b->x - shell_x, a->x);
        if (shell_ok) pass++; else fail++;

        /* sliding shell runs into a goomba: goomba is flipped (+100), shell keeps sliding */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        a = &g.enemies[0]; b = &g.enemies[1];
        memset(a, 0, sizeof(*a)); memset(b, 0, sizeof(*b));
        a->active = true; a->type = EN_GOOMBA; a->x = 150.0f; a->y = 208.0f - 16.0f; a->w = 14; a->h = 16;
        a->vx = 0.0f; a->dir = 1; a->on_ground = 1; a->pal = 1;
        b->active = true; b->type = EN_KOOPA_GREEN; b->state = 4; b->x = 96.0f; b->y = 208.0f - 14.0f; b->w = 14; b->h = 14;
        b->vx = 3.2f; b->dir = 1; b->on_ground = 1; b->pal = 1; b->timer = 300;
        int hit_f = -1, shell_kept = 0;
        for (int f = 0; f < 40; f++) {
            game_tick(&g, in);
            if (hit_f < 0 && a->upside == 1) {
                hit_f = f;
                shell_kept = (b->active && b->state == 4 && b->vx == 3.2f && g.score[0] == 100);
            }
            if (b->state != 4) shell_kept = 0;
        }
        printf("TEST sliding shell kill: hit_f=%d goomba_upside=%d goomba_active=%d score=%d shell_kept=%d\n",
               hit_f, a->upside, a->active, g.score[0], shell_kept);
        if (hit_f >= 0 && shell_kept && g.score[0] == 100) pass++; else fail++;

        /* two sliding shells collide: both are knocked out (+200 each) */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        a = &g.enemies[0]; b = &g.enemies[1];
        memset(a, 0, sizeof(*a)); memset(b, 0, sizeof(*b));
        a->active = true; a->type = EN_KOOPA_GREEN; a->state = 4; a->x = 96.0f; a->y = 208.0f - 14.0f; a->w = 14; a->h = 14;
        a->vx = 3.2f; a->dir = 1; a->on_ground = 1; a->pal = 1; a->timer = 300;
        b->active = true; b->type = EN_KOOPA_GREEN; b->state = 4; b->x = 140.0f; b->y = 208.0f - 14.0f; b->w = 14; b->h = 14;
        b->vx = -3.2f; b->dir = -1; b->on_ground = 1; b->pal = 1; b->timer = 300;
        int both_upside = 0;
        for (int f = 0; f < 30; f++) {
            game_tick(&g, in);
            if (a->upside == 1 && b->upside == 1) both_upside = 1;
        }
        printf("TEST sliding shells collide: both_upside=%d score=%d\n", both_upside, g.score[0]);
        if (both_upside && g.score[0] == 400) pass++; else fail++;

        /* flying paratroopa (slot 1) touches a goomba (slot 0): goomba turns, paratroopa keeps
         * its own direction */
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 20.0f; g.p.y = 192.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        a = &g.enemies[0]; b = &g.enemies[1];
        memset(a, 0, sizeof(*a)); memset(b, 0, sizeof(*b));
        a->active = true; a->type = EN_GOOMBA; a->x = 100.0f; a->y = 208.0f - 16.0f; a->w = 14; a->h = 16;
        a->vx = 0.5f; a->dir = 1; a->on_ground = 1; a->pal = 1;
        b->active = true; b->type = EN_PARATROOPA; b->state = 0; b->x = 110.0f; b->y = 196.0f; b->w = 14; b->h = 24;
        b->vx = -0.5f; b->dir = -1; b->pal = 1; b->flying = true; b->base_y = 240.0f; b->timer = 0;
        int goomba_turned = 0, para_turned = 0;
        for (int f = 0; f < 30; f++) {
            game_tick(&g, in);
            if (a->vx < 0.0f) goomba_turned = 1;
            if (b->vx > 0.0f) para_turned = 1;
        }
        printf("TEST enemy collide paratroopa: goomba_turned=%d para_turned=%d para_state=%d\n",
               goomba_turned, para_turned, b->state);
        if (goomba_turned && !para_turned && b->state == 0) pass++; else fail++;
    }

    /* ---- time-running-out event (RunGameTimer): counting 100 -> 99 queues TimeRunningOutMusic.
     *      The 168-frame jingle plays once (hurry_up = true, hurry_timer = 168 -> 0), then the
     *      area music resumes in its fast variant (NoteLengthTblAdder = 8).  Nothing happens at
     *      101 -> 100, and the hurry-up state stays for the rest of the level. --------------- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 60.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1; g.cam_x = 0.0f;
        g.time_left = 101; g.timer_ticks = 0; g.hurry_up = false; g.hurry_timer = 0;
        int m_start = game_music_track(&g);
        int f_100 = -1, f_99 = -1, f_end = -1, early_bad = 0, trig_ok = 0, resume_ok = 0, dec_ok = 1;
        for (int f = 0; f < 280; f++) {
            game_tick(&g, in);
            if (g.time_left == 100 && f_100 < 0) f_100 = f;
            if (g.time_left == 99 && f_99 < 0) {
                f_99 = f;
                trig_ok = (g.hurry_up && g.hurry_timer == HURRY_JINGLE_TICKS &&
                           game_music_track(&g) == MUSIC_TIME_RUNNING_OUT);
            } else if (f_99 < 0) {
                if (g.hurry_up || g.hurry_timer != 0) early_bad = 1; /* 101 -> 100: still normal */
            }
            if (f_99 >= 0 && f > f_99 && f_end < 0) {
                if (g.hurry_timer != HURRY_JINGLE_TICKS - (f - f_99)) dec_ok = 0;
                if (g.hurry_timer == 0) {
                    f_end = f;
                    resume_ok = (f_end - f_99 == HURRY_JINGLE_TICKS && g.hurry_up &&
                                 game_music_track(&g) == MUSIC_GROUND_FAST);
                }
            }
        }
        int hurt_ok = (m_start == MUSIC_GROUND && f_100 >= 0 && f_99 > f_100 && !early_bad && trig_ok &&
                       dec_ok && f_end > f_99 && resume_ok && g.hurry_up && g.hurry_timer == 0 &&
                       game_music_track(&g) == MUSIC_GROUND_FAST);
        printf("TEST hurry-up 100->99: start=%d f100=%d f99=%d jingle=%d trig=%d early_bad=%d dec=%d resume=%d track=%d ok=%d\n",
               m_start, f_100, f_99, f_end - f_99, trig_ok, early_bad, dec_ok, resume_ok,
               game_music_track(&g), hurt_ok);
        if (hurt_ok) pass++; else fail++;
    }

    /* ---- music selection (game_music_track): area themes, star power, pipe-intro scene (only
     *      scenes 1..3; the bonus room pipe scenes keep the area music), the jingle and the
     *      fast hurry-up variants ------------------------------------------------------------ */
    {
        int sel_ok = 1;
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        if (game_music_track(&g) != MUSIC_GROUND) sel_ok = 0;
        g.hurry_up = true; g.hurry_timer = 0;
        if (game_music_track(&g) != MUSIC_GROUND_FAST) sel_ok = 0;
        g.p.star_timer = 50;
        if (game_music_track(&g) != MUSIC_STAR_FAST) sel_ok = 0;
        g.p.star_timer = 0; g.hurry_timer = 40;
        if (game_music_track(&g) != MUSIC_TIME_RUNNING_OUT) sel_ok = 0;
        g.p.star_timer = 50; /* star music preempts a jingle that is still playing */
        if (game_music_track(&g) != MUSIC_STAR_FAST) sel_ok = 0;
        g.p.star_timer = 0; g.hurry_timer = 0;
        g.pipe_scene = 4; /* sinking into the bonus-room pipe: still 1-1 ground music */
        if (game_music_track(&g) != MUSIC_GROUND_FAST) sel_ok = 0;
        g.pipe_scene = 1; /* pipe-intro scene before 1-2 */
        if (game_music_track(&g) != MUSIC_PIPE_INTRO) sel_ok = 0;
        g.pipe_scene = 0; g.hurry_up = false; g.p.star_timer = 50;
        if (game_music_track(&g) != MUSIC_STAR) sel_ok = 0;
        g.p.star_timer = 0;
        g.mode = GM_INTRO;
        if (game_music_track(&g) != MUSIC_NONE) sel_ok = 0;
        start_game(&g, 2); /* 1-2 underground */
        g.hurry_up = false; g.hurry_timer = 0;
        if (game_music_track(&g) != MUSIC_UNDERGROUND) sel_ok = 0;
        g.hurry_up = true;
        if (game_music_track(&g) != MUSIC_UNDERGROUND_FAST) sel_ok = 0;
        start_game(&g, 4); /* 1-4 castle */
        g.hurry_up = false; g.hurry_timer = 0;
        if (game_music_track(&g) != MUSIC_CASTLE) sel_ok = 0;
        g.hurry_up = true;
        if (game_music_track(&g) != MUSIC_CASTLE_FAST) sel_ok = 0;
        printf("TEST music selection: ok=%d\n", sel_ok);
        if (sel_ok) pass++; else fail++;
    }

    /* ---- hurry-up across area changes: the fast tempo survives the bonus room and the return
     *      to 1-1 (ground music restarts from its top) and the 1-2 exit pipe into the ending
     *      area; a jingle still playing when the area changes is cut (LoadAreaMusic clears the
     *      event music buffer); death and starting a level clear the hurry-up state. -------- */
    {
        start_game(&g, 1);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 922.0f; g.p.y = 144.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 800.0f; g.time_left = 99; g.timer_ticks = 0;
        g.hurry_up = true; g.hurry_timer = 0;
        step(&g, in, 2);
        in.down = true; step(&g, in, 2); in.down = false;
        int sink_track = game_music_track(&g);
        int to_bonus = 0;
        for (int f = 0; f < 80 && !to_bonus; f++) {
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) to_bonus = 1;
        }
        int bonus_track = game_music_track(&g);
        int bonus_hurry = (g.hurry_up && g.hurry_timer == 0 && g.time_left == 99);
        step(&g, in, 40);
        g.p.x = 180.0f; g.p.y = 208.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        in.right = true;
        int back = 0;
        for (int f = 0; f < 400 && !back; f++) {
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == LEVELS[0].grid_off) back = 1;
        }
        in.right = false;
        int back_track = game_music_track(&g);
        /* the timer kept running in the bonus room, so time_left is below 99 now */
        int back_hurry = (g.hurry_up && g.hurry_timer == 0 && g.time_left < 100 && g.pipe_scene == 8);
        /* sink into the pipe again while the jingle is still playing: the area change cuts it */
        g.pipe_scene = 0; g.p.x = 922.0f; g.p.y = 144.0f - 16.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = 800.0f; g.hurry_up = true; g.hurry_timer = 100;
        step(&g, in, 2);
        in.down = true; step(&g, in, 2); in.down = false;
        int to_bonus2 = 0;
        for (int f = 0; f < 80 && !to_bonus2; f++) {
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == BONUS_LEVEL.grid_off) to_bonus2 = 1;
        }
        int cut_ok = (to_bonus2 && g.hurry_up && g.hurry_timer == 0 &&
                      game_music_track(&g) == MUSIC_UNDERGROUND_FAST);
        /* pit death clears the hurry-up state (and a jingle still playing) */
        g.mode = GM_PLAY; g.pipe_scene = 0; g.p.y = 300.0f; g.p.vy = 0; g.p.on_ground = 0;
        g.hurry_up = true; g.hurry_timer = 50;
        game_tick(&g, in);
        int death_ok = (g.mode == GM_DEAD && !g.hurry_up && g.hurry_timer == 0);
        /* restarting a level / a new game clears it too */
        game_begin_level(&g, 1, 1);
        g.mode = GM_PLAY; g.hurry_up = true; g.hurry_timer = 50;
        game_begin_level(&g, 1, 1);
        int begin_ok = (!g.hurry_up && g.hurry_timer == 0);
        g.hurry_up = true; g.hurry_timer = 50;
        game_start(&g, 1, 1, 1);
        int start_ok = (!g.hurry_up && g.hurry_timer == 0);
        /* 1-2 exit pipe into the flagpole ending area (ground data at page 11): the ground
         * fast music plays, the hurry state is kept and a still-running TimeRunningOutMusic
         * jingle is cut by the area change */
        start_game(&g, 2);
        memset(&in, 0, sizeof(in));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.hurry_up = true; g.hurry_timer = 120; g.time_left = 99; g.timer_ticks = 0;
        g.p.x = (float)(g.exit_pipe_col * TS) - 4.0f; g.p.y = 160.0f - 16.0f; g.p.vy = 0; g.p.on_ground = 1;
        g.cam_x = g.p.x - 120.0f;
        in.right = true;
        for (int f = 0; f < 120 && g.p.x < 2700.0f; f++) game_tick(&g, in);
        int ending_ok = (g.p.x > 2700.0f && g.has_flag && g.pipe_scene == 8 && g.warp_room == 0 &&
                         g.hurry_up && g.hurry_timer == 0 && g.time_left == 99 &&
                         game_music_track(&g) == MUSIC_GROUND_FAST);
        printf("TEST hurry area changes: sink=%d bonus=%d/%d back=%d/%d cut=%d death=%d begin=%d start=%d ending=%d\n",
               sink_track, bonus_track, bonus_hurry, back_track, back_hurry, cut_ok, death_ok, begin_ok, start_ok, ending_ok);
        if (sink_track == MUSIC_GROUND_FAST && bonus_track == MUSIC_UNDERGROUND_FAST && bonus_hurry &&
            back_track == MUSIC_GROUND_FAST && back_hurry && cut_ok && death_ok && begin_ok && start_ok && ending_ok)
            pass++;
        else
            fail++;
    }

    /* ---- vines & cloud bonus areas (original: Setup_Vine, VineObjectHandler, HandleClimbing /
     *      ClimbingSub, Vine_AutoClimb, PlayerEntrance/VineEntr, RightPlatform, CloudExit).
     *      World 2-1's vine block (col 83, row 3) leads to the day cloud area (43): the block
     *      turns into the used block $c4 without a power-up or points, the two-piece vine
     *      grows the full 96 px (2 px per 4 frames, top 80 -> -16, visible from y=0 down to
     *      the block) writing climbable $26 cells at (83,2), (83,1) and (83,0); standing on
     *      the block at the right X grabs the vine, the shimmy steps (+14 then +4 after 24
     *      frames) let go of it, Up climbs to the status bar (Y < 32) where Vine_AutoClimb
     *      forces the player 28 px above the screen top and into the cloud area. ---- */
    {
        start_world(&g, 2, 1);
        memset(&in, 0, sizeof(in));
        int col = 83, row = 3;
        int s0 = g.score[0], items0 = 0;
        for (int i = 0; i < MAX_ITEMS; i++) if (g.items[i].active) items0++;
        bump_block_at(&g, col, row);
        int hit_ok = (g.cell[cell_ix(col, row)] == CT_USED && g.grid[cell_ix(col, row)] == 0xC4 &&
                      g.vine_flag == 2 && g.vine_height == 0 && g.vine_top == 80.0f &&
                      g.vine_block_col == col && g.vine_dest_area == 43);
        int n_items = 0;
        for (int i = 0; i < MAX_ITEMS; i++) if (g.items[i].active) n_items++;
        int no_pow = (n_items == items0 && g.score[0] == s0);
        int f32 = 0;
        while (g.vine_height < 32 && f32 < 200) { game_tick(&g, in); f32++; }
        int row2_ok = (g.vine_height == 32 && g.cell[cell_ix(col, 2)] == CT_CLIMB &&
                       g.cell[cell_ix(col, 1)] != CT_CLIMB && f32 >= 62 && f32 <= 65);
        int f33 = 0;
        while (g.vine_height < 33 && f33 < 8) { game_tick(&g, in); f33++; }
        int row1_ok = (g.vine_height == 33 && g.cell[cell_ix(col, 1)] == CT_CLIMB &&
                       g.cell[cell_ix(col, 0)] != CT_CLIMB);
        int f49 = 0;
        while (g.vine_height < 49 && f49 < 100) { game_tick(&g, in); f49++; }
        int row0_ok = (g.vine_height == 49 && g.vine_top == 31.0f && g.cell[cell_ix(col, 0)] == CT_CLIMB);
        int f96 = 0;
        while (g.vine_height < 96 && f96 < 200) { game_tick(&g, in); f96++; }
        step(&g, in, 30);
        int stop_ok = (g.vine_height == 96 && g.vine_top == -16.0f && g.vine_flag == 2 &&
                       g.cell[cell_ix(col, 2)] == CT_CLIMB && g.cell[cell_ix(col, 1)] == CT_CLIMB &&
                       g.cell[cell_ix(col, 0)] == CT_CLIMB);
        /* grab: stand on the block at orig X = 1334 (low nibble 6) */
        g.p.x = 1336.0f; g.p.y = 64.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
        g.p.facing = 1; g.p.state = 0; g.p.prev_a = 0; g.cam_x = 1224.0f;
        game_tick(&g, in);
        int grab_ok = (g.p.climb == 1 && g.p.x == 1323.0f && g.p.climb_auto == 0 && g.p.facing == 1);
        /* shimmy 1: Right -> +14 px around the vine, facing turns left, snapped to col*16+9 */
        in.right = true; game_tick(&g, in);
        int shim1_ok = (g.p.climb == 1 && g.p.x == 1337.0f && g.p.facing == -1 && g.p.climb_side_timer == 24);
        game_tick(&g, in); /* timer still running: no second shimmy */
        int shim_wait_ok = (g.p.climb == 1 && g.p.x == 1337.0f && g.p.climb_side_timer == 23);
        in.right = false; game_tick(&g, in); /* releasing clears ClimbSideTimer */
        int shim_rel_ok = (g.p.climb == 1 && g.p.climb_side_timer == 0);
        in.right = true; game_tick(&g, in); /* shimmy 2: +4 px -> X low nibble 11, grip lost */
        in.right = false;
        int letgo_ok = (g.p.climb == 0 && g.p.x == 1341.0f && g.p.on_ground == 0);
        /* grab again and climb: Up moves 0.875 px/frame; below Y=32 Vine_AutoClimb takes over */
        step(&g, in, 30); /* falls back onto the block */
        g.p.x = 1336.0f; g.p.y = 64.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
        g.p.facing = 1; g.p.state = 0; g.cam_x = 1224.0f;
        game_tick(&g, in);
        int grab2_ok = (g.p.climb == 1 && g.p.x == 1323.0f && g.p.climb_auto == 0);
        in.up = true;
        int upf = 0;
        while (g.p.climb_auto == 0 && upf < 60) { game_tick(&g, in); upf++; }
        int auto_ok = (g.p.climb_auto == 1 && g.p.climb == 1 && g.p.y < 48.0f && g.p.y >= 47.0f &&
                       g.p.x == 1323.0f && upf >= 17 && upf <= 21);
        int entered = 0, prev_time = g.time_left, score_b = g.score[0];
        for (int f = 0; f < 200; f++) {
            prev_time = g.time_left;
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == CLOUD_LEVEL_DAY.grid_off) { entered = 1; break; }
        }
        in.up = false;
        int cloud_in_ok = (entered && g.cloud_override == 1 && g.cloud_area == 43 && g.lvl->cloud == 1 &&
                           g.world == 2 && g.level == 1 && g.pipe_scene == 10 && g.alt_entrance == 2 &&
                           g.p.x == 58.0f && g.p.y == 256.0f && g.p.behind_bg == 1 && g.p.climb == 1 &&
                           g.cam_x == 0.0f && g.vine_flag == 2 && g.vine_height == 0 && g.vine_top == 240.0f &&
                           g.time_left == prev_time && g.score[0] == score_b &&
                           game_music_track(&g) == MUSIC_STAR);
        printf("TEST vine main: hit=%d nopow=%d f32=%d row2=%d row1=%d f49=%d row0=%d f96=%d stop=%d grab=%d shim1=%d wait=%d rel=%d letgo=%d grab2=%d upf=%d auto=%d cloudin=%d\n",
               hit_ok, no_pow, f32, row2_ok, row1_ok, f49, row0_ok, f96, stop_ok, grab_ok, shim1_ok, shim_wait_ok, shim_rel_ok,
               letgo_ok, grab2_ok, upf, auto_ok, cloud_in_ok);
        if (hit_ok && no_pow && row2_ok && row1_ok && row0_ok && stop_ok && grab_ok && shim1_ok && shim_wait_ok &&
            shim_rel_ok && letgo_ok && grab2_ok && auto_ok && cloud_in_ok)
            pass++;
        else
            fail++;

        /* --- cloud entrance (scene 10): 192 frames of vine growth, auto-climb to Y=152,
         *     shimmy +14 (snap X=71), 24 frames, shimmy +4 (X=75 >= 72) -> PlayerRdy, drop onto
         *     the cloud floor at X=75 / box top 176 (hit box 77,192) --- */
        int wait_frames = 0, wait_still = 1;
        while (g.vine_height < 96 && wait_frames < 260) {
            game_tick(&g, in);
            wait_frames++;
            if (g.vine_height < 96 && (g.p.y != 256.0f || g.p.x != 58.0f || g.pipe_scene != 10)) wait_still = 0;
        }
        int grow_ok = (g.vine_height == 96 && g.vine_top == 144.0f && wait_frames >= 190 && wait_frames <= 194 && wait_still);
        int climbf = 0;
        while (g.p.y > 168.0f && climbf < 160) { game_tick(&g, in); climbf++; }
        int climb_ok = (g.p.y == 168.0f && g.p.x == 58.0f && g.pipe_scene == 10 && g.p.behind_bg == 1 &&
                        climbf >= 98 && climbf <= 103);
        game_tick(&g, in);
        int shim1c_ok = (g.p.x == 73.0f && g.p.facing == -1 && g.p.climb_side_timer == 24 && g.pipe_scene == 10 && g.p.y == 168.0f);
        int shimf = 0;
        while (g.pipe_scene == 10 && shimf < 60) { game_tick(&g, in); shimf++; }
        int rdy_ok = (g.pipe_scene == 0 && g.p.climb == 0 && g.p.x == 77.0f && g.p.facing == 1 &&
                      g.p.behind_bg == 0 && g.alt_entrance == 0 && g.p.on_ground == 0 && g.p.y == 168.0f &&
                      shimf >= 23 && shimf <= 26);
        int fallf = 0;
        while (!g.p.on_ground && fallf < 40) { game_tick(&g, in); fallf++; }
        int land_ok = (g.p.on_ground == 1 && g.p.x == 77.0f && g.p.y == 192.0f && g.p.ride == 0);
        int cells_ok = (g.cell[cell_ix(4, 8)] == CT_CLIMB && g.cell[cell_ix(4, 9)] == CT_CLIMB &&
                        g.cell[cell_ix(4, 10)] == CT_CLIMB && g.cell[cell_ix(4, 11)] != CT_CLIMB &&
                        g.cell[cell_ix(4, 12)] == CT_CLIMB && g.cell[cell_ix(4, 7)] != CT_CLIMB &&
                        game_cell_solid(&g, 3, 11) && !game_cell_solid(&g, 4, 11) && game_cell_solid(&g, 5, 11));
        int plat_ok = (g.platforms[0].active && g.platforms[0].mode == 2 && g.platforms[0].x == 256.0f &&
                       g.platforms[0].y == 160.0f && g.platforms[0].moving == 0);
        step(&g, in, 20);
        int plat_rest_ok = (g.platforms[0].x == 256.0f && g.platforms[0].moving == 0 && g.p.x == 77.0f);
        int coin_ok = (g.grid[cell_ix(16, 4)] == 0xC2 && g.cell[cell_ix(16, 4)] == CT_COIN && game_tile_at(&g, 20, 4) == 0xC2);
        printf("TEST cloud entrance: wait=%d grow=%d climb=%d shim1=%d rdy=%d(%d) land=%d cells=%d plat=%d rest=%d coin=%d\n",
               wait_frames, grow_ok, climb_ok, shim1c_ok, rdy_ok, shimf, land_ok, cells_ok, plat_ok, plat_rest_ok, coin_ok);
        if (grow_ok && climb_ok && shim1c_ok && rdy_ok && land_ok && cells_ok && plat_ok && plat_rest_ok && coin_ok)
            pass++;
        else
            fail++;

        /* --- cloud platform (RightPlatform $2a): stands still until the player lands on it,
         *     then moves right 1 px/frame and carries the player; jumping above it collects
         *     the row-4 coins of the cloud area --- */
        g.platforms[0].x = 256.0f; g.platforms[0].base_x = 256.0f; g.platforms[0].prev_x = 256.0f; g.platforms[0].moving = 0;
        g.p.x = 250.0f; g.p.y = 120.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 0; g.p.ride = 0; g.p.state = 0;
        g.p.prev_a = 0; g.p.crouch = 0; g.cam_x = 140.0f;
        int lf = 0;
        while (g.platforms[0].moving == 0 && lf < 60) { game_tick(&g, in); lf++; }
        int ride_ok = (g.platforms[0].moving == 1 && g.p.ride == 1 && g.p.on_ground == 1 && g.p.y == 144.0f &&
                       g.platforms[0].x == 257.0f && g.p.x == 251.0f);
        float px0 = g.p.x, plx0 = g.platforms[0].x;
        step(&g, in, 6);
        int carry_ok = (g.p.x == px0 + 6.0f && g.platforms[0].x == plx0 + 6.0f && g.p.y == 144.0f && g.p.ride == 1);
        int c0 = g.coins[0], sc0 = g.score[0];
        in.a = true;
        game_tick(&g, in); /* jump frame: the platform carries the player 1 px, then he leaves it */
        float pxj = g.p.x;
        step(&g, in, 15);
        in.a = false;
        int jump_coin_ok = (g.coins[0] == c0 + 1 && g.score[0] == sc0 + 200 &&
                            g.cell[cell_ix(16, 4)] == CT_EMPTY && g.p.ride == 0 && g.p.on_ground == 0);
        step(&g, in, 40); /* falls back to the cloud floor; the platform moved on */
        int after_jump_ok = (g.p.on_ground == 1 && g.p.y == 192.0f && g.p.ride == 0 && g.p.x == pxj);
        printf("TEST cloud platform: ride=%d carry=%d jumpcoin=%d after=%d coins=%d score=%d platx=%.0f px=%.0f py=%.0f\n",
               ride_ok, carry_ok, jump_coin_ok, after_jump_ok, g.coins[0] - c0, g.score[0] - sc0, g.platforms[0].x, g.p.x, g.p.y);
        if (ride_ok && carry_ok && jump_coin_ok && after_jump_ok) pass++; else fail++;

        /* --- cloud platform underside (ProcLPlatCollisions + PlatformSideCollisions): Mario
         * stands on the cloud floor under the RightPlatform ($2a at x=256, y=160; bounding box
         * 48x13 -> bottom 173) and jumps straight up.  In the original the platform collides
         * from below too: when the player's box top (small Mario: feet - 12) rises into the
         * platform's bottom the jump is killed (Player_Y_Speed = 1 -> port vy = 1), so he
         * bonks the cloud at y = 173 - 16 + 12 = 169 and falls back instead of passing through
         * it and landing on top. ---- */
        g.platforms[0].active = true; g.platforms[0].mode = 2; g.platforms[0].small = 0;
        g.platforms[0].x = 256.0f; g.platforms[0].base_x = 256.0f; g.platforms[0].prev_x = 256.0f;
        g.platforms[0].y = 160.0f; g.platforms[0].base_y = 160.0f; g.platforms[0].w = 48;
        g.platforms[0].moving = 0;
        g.cam_x = 140.0f;
        g.p.x = 270.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
        g.p.state = 0; g.p.prev_a = 0; g.p.crouch = 0;
        in.a = false;
        step(&g, in, 2);
        int us_min_y = 1000, us_hit = 0, us_rode = 0;
        in.a = true;
        for (int f = 1; f <= 45; f++) {
            game_tick(&g, in);
            if ((int)floorf(g.p.y) < us_min_y) us_min_y = (int)floorf(g.p.y);
            if (g.p.ride > 0) us_rode = 1;
            if (g.p.y <= 170.0f && g.p.vy > 0.0f) us_hit = 1;
            if (f == 12) in.a = false;
        }
        int us_ok = (us_min_y == 169 && us_hit && !us_rode && g.p.on_ground == 1 && g.p.y == 192.0f &&
                     g.p.ride == 0 && g.platforms[0].x == 256.0f && g.platforms[0].moving == 0);
        printf("TEST cloud platform underside: min_y=%d hit=%d rode=%d rest=(%.0f,%.0f ground=%d) platx=%.0f ok=%d\n",
               us_min_y, us_hit, us_rode, g.p.x, g.p.y, g.p.on_ground, g.platforms[0].x, us_ok);
        if (us_ok) pass++; else fail++;

        /* --- scroll lock + CloudExit: riding the platform to the locked right screen edge
         *     (camera stops at 992, the player is held at cam + 239) leaves the player behind;
         *     he falls out of the cloud sky (box top >= 768) and drops back into 2-1 at page 10
         *     (X = 10*256 + 40 = 2600, Y = 0 -> hit box 2602,16) --- */
        g.platforms[0].x = 1100.0f; g.platforms[0].base_x = 1100.0f; g.platforms[0].prev_x = 1100.0f; g.platforms[0].moving = 1;
        g.cam_x = 900.0f;
        g.p.x = 1120.0f; g.p.y = 100.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 0; g.p.ride = 0; g.p.state = 0; g.p.prev_a = 0;
        int lf2 = 0;
        while (g.p.ride == 0 && lf2 < 40) { game_tick(&g, in); lf2++; }
        int landed2 = (g.p.ride == 1 && g.p.y == 144.0f);
        int lost = 0, fr = 0;
        for (; fr < 300; fr++) {
            game_tick(&g, in);
            if (g.p.ride == 0) { lost = 1; break; }
        }
        int lock_ok = (lost && landed2 && g.cam_x == 992.0f && g.p.x == 1233.0f &&
                       g.platforms[0].x >= 1244.0f && g.platforms[0].x <= 1247.0f);
        int back = 0, prev_t2 = g.time_left, sc_cloud = g.score[0];
        for (int f = 0; f < 400; f++) {
            prev_t2 = g.time_left;
            game_tick(&g, in);
            if (g.lvl && g.lvl->grid_off == LEVELS[4].grid_off) { back = 1; break; }
        }
        int back_ok = (back && g.cloud_override == 0 && g.cloud_area == 0 && g.world == 2 && g.level == 1 &&
                       g.cam_x == 2560.0f && g.alt_entrance == 3 && g.p.x == 2602.0f && g.p.y == 16.0f &&
                       g.p.on_ground == 0 && g.vine_flag == 0 && g.vine_height == 0 &&
                       g.time_left == prev_t2 && g.score[0] == sc_cloud && game_music_track(&g) == MUSIC_GROUND);
        step(&g, in, 60);
        int back_land_ok = (g.p.on_ground == 1 && g.p.y == 192.0f && g.p.x == 2602.0f);
        printf("TEST cloud exit: lock=%d(x%.0f px%.0f fr=%d) back=%d land=%d world=%d-%d mode=%d\n",
               lock_ok, g.cam_x, g.p.x, fr, back_ok, back_land_ok, g.world, g.level, g.mode);
        if (lock_ok && back_ok && back_land_ok) pass++; else fail++;
    }

    /* ---- night cloud area: World 3-1's vine block (col 131, row 3) leads to area 52
     *      (background colour control 6 -> black backdrop, scroll lock at 1248, music
     *      Star_Cloud = MUSIC_STAR, fast after the hurry-up jingle) ---- */
    {
        start_world(&g, 3, 1);
        memset(&in, 0, sizeof(in));
        int col = 131, row = 3;
        bump_block_at(&g, col, row);
        int hit_ok = (g.cell[cell_ix(col, row)] == CT_USED && g.grid[cell_ix(col, row)] == 0xC4 &&
                      g.vine_dest_area == 52 && g.vine_flag == 2 && g.vine_top == 80.0f);
        int f = 0;
        while (g.vine_height < 96 && f < 300) { game_tick(&g, in); f++; }
        int grow_ok = (g.vine_height == 96 && g.vine_top == -16.0f && g.vine_flag == 2 &&
                       g.cell[cell_ix(col, 2)] == CT_CLIMB && g.cell[cell_ix(col, 1)] == CT_CLIMB &&
                       g.cell[cell_ix(col, 0)] == CT_CLIMB);
        g.p.x = (float)(col * TS + 9); g.p.y = 64.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.ride = 0;
        g.p.facing = 1; g.p.state = 0; g.cam_x = (float)(col * TS - 104);
        game_tick(&g, in);
        int grab_ok = (g.p.climb == 1 && g.p.x == (float)(col * TS - 5));
        in.up = true;
        int entered = 0;
        for (int k = 0; k < 260; k++) { game_tick(&g, in); if (g.lvl && g.lvl->grid_off == CLOUD_LEVEL_NIGHT.grid_off) { entered = 1; break; } }
        in.up = false;
        int night_in_ok = (entered && g.cloud_override == 1 && g.cloud_area == 52 && g.lvl->cloud == 1 &&
                           g.lvl->bgctrl == 6 && g.bg_ctrl == 6 && g.world == 3 && g.level == 1 &&
                           g.cam_max_x == 1248.0f && g.pipe_scene == 10 && g.p.x == 58.0f && g.p.y == 256.0f &&
                           game_music_track(&g) == MUSIC_STAR);
        int k2 = 0;
        while (g.pipe_scene == 10 && k2 < 500) { game_tick(&g, in); k2++; }
        int landf = 0;
        while (!g.p.on_ground && landf < 40) { game_tick(&g, in); landf++; }
        int night_land_ok = (g.pipe_scene == 0 && g.p.x == 77.0f && g.p.y == 192.0f && g.p.on_ground == 1 && k2 >= 305 && k2 <= 325);
        int night_cells = (g.cell[cell_ix(4, 8)] == CT_CLIMB && g.cell[cell_ix(4, 9)] == CT_CLIMB &&
                           g.cell[cell_ix(4, 10)] == CT_CLIMB && g.cell[cell_ix(4, 11)] != CT_CLIMB &&
                           game_cell_solid(&g, 82, 11) && !game_cell_solid(&g, 83, 11) &&
                           g.grid[cell_ix(53, 3)] == 0xC2 && g.cell[cell_ix(53, 3)] == CT_COIN &&
                           g.grid[cell_ix(67, 4)] == 0x88 && g.cell[cell_ix(67, 4)] == CT_SOLID);
        int plat_ok = (g.platforms[0].active && g.platforms[0].mode == 2 && g.platforms[0].x == 256.0f && g.platforms[0].y == 160.0f);
        g.hurry_up = true; g.hurry_timer = 0;
        int fast_ok = (game_music_track(&g) == MUSIC_STAR_FAST);
        printf("TEST cloud night: hit=%d grow=%d grab=%d in=%d frames=%d land=%d cells=%d plat=%d fast=%d\n",
               hit_ok, grow_ok, grab_ok, night_in_ok, k2, night_land_ok, night_cells, plat_ok, fast_ok);
        if (hit_ok && grow_ok && grab_ok && night_in_ok && night_land_ok && night_cells && plat_ok && fast_ok)
            pass++;
        else
            fail++;
    }

    /* ---- pause (original PauseRoutine 851 + PlayPause 15054): a fresh Start press on pad 1
     *      freezes the whole game - FrameCounter (tick), timers, player and enemies - until
     *      Start is pressed again.  GamePauseTimer reloads $2b = 43 and ignores Start while it
     *      runs; a held Start counts once; each toggle starts the 42-frame pause blip
     *      (pause_snd, SND_PAUSE). ---- */
    {
        start_world(&g, 1, 1);
        memset(&in, 0, sizeof(in));
        Enemy *go = place_goomba(&g, 300.0f);
        go->vx = -0.5f; /* walks left like a spawned Goomba (place_goomba leaves vx = 0) */
        in.right = true;
        step(&g, in, 40);
        float x0 = g.p.x, gox0 = go->x;
        int tick0 = g.tick, tim0 = g.time_left, ttk0 = g.timer_ticks, sf0 = g.stat_frames, ic0 = g.interval_ctrl;
        in.start = true; /* press Start: pause */
        game_tick(&g, in);
        int p1_ok = (g.paused == 1 && g.pause_timer == PAUSE_TIMER_TICKS && g.pause_snd == PAUSE_BLIP_TICKS &&
                     g.tick == tick0 && g.stat_frames == sf0);
        /* Start held + Right held for 70 frames: everything stays frozen, the 43-frame timer
         * runs out but the held Start produces no new press, so the game does not unpause */
        step(&g, in, 70);
        int held_ok = (g.paused == 1 && g.tick == tick0 && g.stat_frames == sf0 && g.p.x == x0 &&
                       go->x == gox0 && g.time_left == tim0 && g.timer_ticks == ttk0 && g.interval_ctrl == ic0 &&
                       g.pause_snd == 0 && g.pause_timer == 0);
        in.start = false;
        step(&g, in, 5); /* releasing Start keeps the game paused */
        int still_ok = (g.paused == 1 && g.tick == tick0 && g.p.x == x0 && g.stat_frames == sf0);
        in.start = true; game_tick(&g, in); /* fresh press: unpause */
        int unp_ok = (g.paused == 0 && g.pause_timer == PAUSE_TIMER_TICKS && g.pause_snd == PAUSE_BLIP_TICKS &&
                      g.tick == tick0 + 1);
        in.start = false;
        step(&g, in, 4);
        int resume_ok = (g.paused == 0 && g.tick == tick0 + 5 && g.stat_frames == sf0 + 5 && g.p.x > x0 &&
                         go->x < gox0 && g.pause_snd == PAUSE_BLIP_TICKS - 4 && g.pause_timer == PAUSE_TIMER_TICKS - 4);
        /* Start pressed again while the 43-frame timer is still running is ignored */
        in.start = true; game_tick(&g, in);
        int ignore_ok = (g.paused == 0 && g.pause_snd == PAUSE_BLIP_TICKS - 5);
        in.start = false;
        step(&g, in, 50); /* timer expires (39 more frames), game keeps running; blip ends */
        int blip_ok = (g.pause_snd == 0 && g.pause_timer == 0 && g.paused == 0);
        /* hold Start through the timer again: one toggle only (pause), never an auto-unpause */
        in.start = true;
        step(&g, in, 100);
        int hold_ok = (g.paused == 1 && g.tick == tick0 + 56);
        in.start = false;
        step(&g, in, 2);
        in.start = true; game_tick(&g, in); /* unpause */
        in.start = false;
        step(&g, in, 50);
        printf("TEST pause: p1=%d held=%d still=%d unp=%d resume=%d ignore=%d blip=%d hold=%d paused=%d timer=%d snd=%d tick=%d\n",
               p1_ok, held_ok, still_ok, unp_ok, resume_ok, ignore_ok, blip_ok, hold_ok, g.paused, g.pause_timer, g.pause_snd, g.tick);
        if (p1_ok && held_ok && still_ok && unp_ok && resume_ok && ignore_ok && blip_ok && hold_ok) pass++; else fail++;

        /* pause in the other states: during the death animation (GM_DEAD, the original death
         * routine still runs in task 3) the mode timer freezes too; a scripted pipe transition
         * (pipe_scene, inside GM_PLAY) freezes its timer and the sinking player; the title and
         * WORLD cards cannot be paused. */
        g.mode = GM_DEAD; g.mode_timer = 100; g.paused = 0; g.pause_timer = 0; g.pause_snd = 0;
        memset(&in, 0, sizeof(in));
        in.start = true; game_tick(&g, in); in.start = false;
        int dead1 = (g.paused == 1 && g.mode == GM_DEAD && g.mode_timer == 100);
        step(&g, in, 50); /* also lets the 43-frame pause timer expire */
        int dead2 = (g.paused == 1 && g.mode == GM_DEAD && g.mode_timer == 100 && g.pause_timer == 0);
        in.start = true; game_tick(&g, in); in.start = false;
        step(&g, in, 5); /* the unpause frame itself already runs the death animation again */
        int dead3 = (g.paused == 0 && g.mode == GM_DEAD && g.mode_timer == 94);
        /* pipe scene 4: sinking into a pipe (pipe_timer counts down every frame) */
        g.mode = GM_PLAY; g.paused = 0; g.pause_timer = 0; g.pause_snd = 0;
        g.pipe_scene = 4; g.pipe_timer = 30;
        float py0 = g.p.y;
        in.start = true; game_tick(&g, in); in.start = false;
        step(&g, in, 50);
        int pipe1 = (g.paused == 1 && g.pipe_timer == 30 && g.p.y == py0 && g.pause_timer == 0);
        in.start = true; game_tick(&g, in); in.start = false;
        step(&g, in, 3);
        int pipe2 = (g.paused == 0 && g.pipe_timer == 26 && g.p.y == py0 + 4.0f && g.pipe_scene == 4);
        g.pipe_scene = 0; g.pipe_timer = 0;
        /* title screen: Start starts the game (not a pause); intro card: Start does nothing */
        game_return_to_title(&g);
        memset(&in, 0, sizeof(in));
        in.start = true; game_tick(&g, in); in.start = false;
        int title_ok = (g.mode == GM_INTRO && g.paused == 0);
        in.start = true; game_tick(&g, in); in.start = false; /* GM_INTRO: not pauseable */
        in.start = false; step(&g, in, 110); /* GM_INTRO -> GM_PLAY */
        int intro_ok = (g.mode == GM_PLAY && g.paused == 0 && g.pause_timer == 0);
        /* a new game / life clears the pause state */
        g.paused = 1; g.pause_timer = 20; g.pause_snd = 10;
        game_begin_level(&g, 1, 1);
        int clear_ok = (g.paused == 0 && g.pause_timer == 0 && g.pause_snd == 0);
        printf("TEST pause modes: dead=%d/%d/%d pipe=%d/%d title=%d intro=%d clear=%d\n",
               dead1, dead2, dead3, pipe1, pipe2, title_ok, intro_ok, clear_ok);
        if (dead1 && dead2 && dead3 && pipe1 && pipe2 && title_ok && intro_ok && clear_ok) pass++; else fail++;
    }

    /* ---- 1-4 / 6-4 hard mode enemy data (SecondaryHardMode) + bare pivot blocks ---- */
    {
        Game g; memset(&g, 0, sizeof(g));
        game_init(&g); game_start(&g, 1, 1, 4); step(&g, in, 125);
        int podo_norm = 0, fb_norm = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type == EN_PODOBOO) podo_norm++;
            if (game_is_firebar(g.spawns[i].type)) fb_norm++;
        }
        /* The 4 $c4 "used" blocks of 1-4 whose firebars are hard-mode-only (enemy data bit 6):
         * they are in the original level layout and stay bare in normal 1-4. */
        static const int piv[4][2] = {{23,4},{37,4},{80,2},{92,7}};
        int piv_ok = 1;
        for (int k = 0; k < 4; k++)
            if (game_tile_at(&g, piv[k][0], piv[k][1]) != 0xC4 || !game_cell_solid(&g, piv[k][0], piv[k][1])) piv_ok = 0;
        /* 6-4 is the same castle area as 1-4, but world 6 sets SecondaryHardMode */
        game_start(&g, 1, 6, 4); step(&g, in, 125);
        int podo_64 = 0, fb_64 = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type == EN_PODOBOO) podo_64++;
            if (game_is_firebar(g.spawns[i].type)) fb_64++;
        }
        /* PrimaryHardMode (--hard / dev menu item HARD MODE): hard-mode objects in 1-4 as well */
        game_init(&g); g.hard_mode = true; game_start(&g, 1, 1, 4); step(&g, in, 125);
        int podo_hard = 0, fb_hard = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type == EN_PODOBOO) podo_hard++;
            if (game_is_firebar(g.spawns[i].type)) fb_hard++;
        }
        /* 5-3 and 5-4 are the first worlds/levels with SecondaryHardMode: 5-4 has normal + hard
         * Podoboos/firebars; 2-2 only gets its hard objects with PrimaryHardMode. */
        game_init(&g); game_start(&g, 1, 2, 2); step(&g, in, 125);
        int n22_norm = g.nspawns;
        game_init(&g); g.hard_mode = true; game_start(&g, 1, 2, 2); step(&g, in, 125);
        int n22_hard = g.nspawns;
        int ok = (podo_norm == 0 && fb_norm == 7 && piv_ok && podo_64 == 3 && fb_64 == 11 &&
                  podo_hard == 3 && fb_hard == 11 && n22_hard == n22_norm + 7);
        printf("TEST 1-4/6-4 hard data: 1-4 p=%d fb=%d piv=%d; 6-4 p=%d fb=%d; 1-4 hard p=%d fb=%d; 2-2 %d->%d ok=%d\n",
               podo_norm, fb_norm, piv_ok, podo_64, fb_64, podo_hard, fb_hard, n22_norm, n22_hard, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Podoboo (1-4 with PrimaryHardMode): InitPodoboo, 21-frame interval timer, LFSR launch
     *      values, exact ImposeGravity flight, flip when falling, damage, star protection ---- */
    {
        Game g; memset(&g, 0, sizeof(g));
        game_init(&g); g.hard_mode = true; game_start(&g, 1, 1, 4); step(&g, in, 125);
        Enemy *pd = NULL;
        /* camera 200: right edge + 48 = 504 reaches the first hard Podoboo at x = 432 */
        g.p.star_timer = 600;
        for (int f = 0; f < 12 && !pd; f++) {
            hover_cam(&g, 200.0f, 260.0f);
            game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++)
                if (g.enemies[i].active && g.enemies[i].type == EN_PODOBOO) pd = &g.enemies[i];
        }
        int init_ok = 0, launch_ok = 0, model_ok = 0, apex_ok = 0, flip_ok = 0, alive_ok = 0;
        int dbg_wait = -1, dbg_force = 0, dbg_timer = 0, dbg_speed = 0; float dbg_y = 0.0f;
        if (pd) {
            init_ok = (pd->y == 258.0f && pd->y_high == 2 && pd->y_pos == 2 && pd->timer == 1 &&
                       pd->y_speed == 0 && fabsf(pd->x - 432.0f) < 0.01f);
            int wait = 0;
            /* while EnemyIntervalTimer is 1 the Podoboo only sinks under gravity (Y_Speed >= 0);
             * the launch sets Y_Speed = -7 (negative) */
            while (pd->y_speed >= 0 && wait < 30) {
                hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in); wait++;
            }
            /* the launch tick already added the first frame of gravity (+$1c to Y_MoveForce) */
            int force0 = (pd->y_force - 0x1c) & 0xff;
            dbg_wait = wait; dbg_force = force0; dbg_timer = pd->timer; dbg_y = pd->y; dbg_speed = pd->y_speed;
            (void)dbg_timer; (void)dbg_y; (void)dbg_speed;
            launch_ok = (pd->y_speed < 0 && wait >= 1 && wait <= 21 && force0 >= 0x80 &&
                         pd->timer == ((force0 & 0x0f) | 6) && pd->timer >= 6 && pd->timer <= 21 &&
                         pd->y < 258.0f && pd->y > 240.0f);
            /* reference model of the original ImposeGravitySprObj (down force $1c, max 3) */
            int md = pd->y_dummy, mf = pd->y_force, ms = pd->y_speed, mp = pd->y_pos, mh = pd->y_high;
            int apex = (int)pd->y, flipped = 0, prev_s = ms;
            model_ok = launch_ok;
            for (int f = 0; f < 120 && pd->active; f++) {
                hover_cam(&g, 200.0f, 260.0f);
                game_tick(&g, in);
                int s = md + mf; md = s & 0xff; int c = (s >> 8) & 1;
                int ys = (ms & 0xff) + mp + c; mp = ys & 0xff; mh += ((ms < 0) ? -1 : 0) + (ys >> 8);
                int fs = mf + 0x1c; mf = fs & 0xff;
                int ns = (ms + ((fs >> 8) & 1)) & 0xff;
                int nss = (ns >= 0x80) ? ns - 256 : ns;
                if (nss >= 3 && mf >= 0x80) { ns = 3; mf = 0; }
                ms = (ns >= 0x80) ? ns - 256 : ns;
                int my = (mh - 1) * 256 + mp;
                if (pd->y_speed != ms || pd->y_force != mf || pd->y_dummy != md ||
                    pd->y_pos != mp || pd->y_high != mh || (int)pd->y != my) model_ok = 0;
                if ((int)pd->y < apex) apex = (int)pd->y;
                if (prev_s < 0 && pd->y_speed >= 0) flipped = 1;
                prev_s = pd->y_speed;
            }
            /* FCEUX (1-4, SecondaryHardMode forced on): a Podoboo launched with Y_MoveForce
             * $80..$ff rises from Y=258 to an apex between Y~60 and Y~115; the bubble sprite
             * then flips while Y_Speed >= 0 (measured original apex: Y=89 with force $f8) */
            apex_ok = (apex >= 50 && apex <= 120);
            flip_ok = (flipped && pd->y_speed >= 0);
            alive_ok = pd->active;
        }
        int pode_ok = init_ok && launch_ok && model_ok && apex_ok && flip_ok && alive_ok;
        printf("TEST Podoboo flight: init=%d launch=%d(wait=%d f0=%02x) model=%d apex=%d flip=%d alive=%d ok=%d\n",
               init_ok, launch_ok, dbg_wait, dbg_force, model_ok, apex_ok, flip_ok, alive_ok, pode_ok);
        if (pode_ok) pass++; else fail++;

        /* star Mario passes through a Podoboo without hurting or killing it */
        int star_ok = 0;
        if (pd && pd->active) {
            g.p.star_timer = 300; g.p.invuln = 0; g.p.dead = 0; g.p.state = 0; g.p.power = 0;
            for (int f = 0; f < 3; f++) {
                g.p.x = pd->x + 4.0f; g.p.y = pd->y + 12.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0;
                g.p.star_timer = 300; g.cam_x = 200.0f;
                game_tick(&g, in);
            }
            star_ok = (!g.p.dead && g.mode == GM_PLAY && pd->active && pd->state == 0 && pd->type == EN_PODOBOO);
        }
        printf("TEST Podoboo star: untouched=%d\n", star_ok);
        if (star_ok) pass++; else fail++;

        /* normal small Mario touching the Podoboo hitbox ([X+3,X+13] x [Y+14,Y+20]) dies */
        int hurt_ok = 0;
        if (pd && pd->active) {
            game_init(&g); g.hard_mode = true; game_start(&g, 1, 1, 4); step(&g, in, 125);
            g.p.star_timer = 600;
            Enemy *p2 = NULL;
            for (int f = 0; f < 40 && !p2; f++) {
                hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in);
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active && g.enemies[i].type == EN_PODOBOO) p2 = &g.enemies[i];
            }
            if (p2) {
                g.p.star_timer = 0; g.p.invuln = 0; g.p.power = 0; g.p.dead = 0; g.p.state = 0; g.p.crouch = 0;
                for (int f = 0; f < 4 && !g.p.dead; f++) {
                    g.p.x = p2->x + 4.0f; g.p.y = p2->y + 12.0f; g.p.vx = 0; g.p.vy = 0; g.p.on_ground = 0;
                    g.cam_x = 200.0f;
                    game_tick(&g, in);
                }
                hurt_ok = (g.p.dead == 1 && g.mode == GM_DEAD && p2->active);
            }
        }
        printf("TEST Podoboo hurt: died=%d\n", hurt_ok);
        if (hurt_ok) pass++; else fail++;
    }

    /* ---- Bowser flame / Podoboo vs fireballs: FireballEnemyCollision (11060) sets d7 of
     *      Fireball_State on any hit, then HandleEnemyFBallCol leaves Podoboo ($0c) and every
     *      identifier >= $15 (BowserFlame $15) untouched: the fireball blows up silently while
     *      the flame / Podoboo flies on.  Flame box = BoundBoxCtrl $08 (RunBowserFlame ->
     *      GetEnemyBoundBox): [X+6, X+10] x [Y+4, Y+8]; Podoboo = SmallBBox $09:
     *      [X+3, X+13] x [Y+14, Y+20]. ---- */
    {
        Game g; memset(&g, 0, sizeof(g));
        game_init(&g); game_start(&g, 0, 1, 4); memset(&in, 0, sizeof(in)); step(&g, in, 125);
        hover_cam(&g, 2032.0f, 2082.0f);
        for (int k = 0; k < 24; k++) { hover_cam(&g, 2032.0f, 2082.0f); game_tick(&g, in); }
        Enemy *bow = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER) bow = &g.enemies[i];
        Enemy *fl = NULL;
        if (bow) {
            /* two forced mouth events (open, then close): a flame spawns from the mouth */
            hover_cam(&g, 2032.0f, 2082.0f); bow->bow_fire = 1; game_tick(&g, in); game_tick(&g, in);
            hover_cam(&g, 2032.0f, 2082.0f); bow->bow_fire = 1; game_tick(&g, in); game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER_FIRE) fl = &g.enemies[i];
        }
        int hit_ok = 0, hit_keep_ok = 0, hit_expl_ok = 0, miss_ok = 0;
        if (fl) {
            int score0 = g.score[0], kills0 = g.stat_enemies_killed;
            Fireball *f = &g.fireballs[0];
            /* 1) fireball flying into the flame's front box: [2094, 2102] x [100.25, 108.25] meets
             *    the moved flame box [2097, 2101] x [104, 108] (flame at 2093 -> 2091) */
            fl->x = 2093.0f; fl->y = 100.0f; fl->base_y = 100.0f; fl->anim = 0;
            memset(&g.fireballs, 0, sizeof(g.fireballs));
            f->active = true; f->x = 2093.0f; f->y = 100.0f; f->vx = 1.0f; f->vy = 0.0f; f->timer = 200;
            hover_cam(&g, 2032.0f, 2040.0f); game_tick(&g, in);
            float fl_x1 = fl->x;
            hit_ok = (f->explode == 6 && f->active && f->x == 2094.0f && f->vx == 0.0f && f->vy == 0.0f);
            /* the fireball's 6-frame explosion runs out (6..1) and removes it; the flame keeps
             * flying left at 1 + 1.25 px/frame, untouched, nothing scores or hurts Mario */
            for (int k = 0; k < 5; k++) { hover_cam(&g, 2032.0f, 2040.0f); game_tick(&g, in); }
            int exp5 = (f->explode == 1 && f->active);
            hover_cam(&g, 2032.0f, 2040.0f); game_tick(&g, in);
            hit_expl_ok = (exp5 && f->explode == 0 && !f->active);
            hit_keep_ok = (fl->active && fl->type == EN_BOWSER_FIRE && fl->state == 0 &&
                           fabsf(fl_x1 - 2091.0f) < 0.01f && fl->x < fl_x1 - 5.0f &&
                           g.score[0] == score0 && g.stat_enemies_killed == kills0 && !g.p.dead);
            /* 2) fireball only reaching the rear of the 24-px sprite (old 24x8 box) but right of
             *    the BoundBoxCtrl $08 box [X+6, X+10]: after the tick the flame box is
             *    [2097, 2101] x [104, 108], the fireball [2105, 2113] x [100.25, 108.25]
             *    (inside the old [2091, 2115] x [100, 108] sprite box) -> a miss, it flies on */
            fl->x = 2093.0f; fl->y = 100.0f; fl->base_y = 100.0f; fl->anim = 0;
            memset(&g.fireballs, 0, sizeof(g.fireballs));
            f->active = true; f->x = 2103.0f; f->y = 100.0f; f->vx = 2.0f; f->vy = 0.0f; f->timer = 200;
            hover_cam(&g, 2032.0f, 2040.0f); game_tick(&g, in);
            miss_ok = (f->explode == 0 && f->active && f->vx == 2.0f && fabsf(f->x - 2105.0f) < 0.01f &&
                       fl->active && fabsf(fl->x - 2091.0f) < 0.01f &&
                       g.score[0] == score0 && g.stat_enemies_killed == kills0 && !g.p.dead);
        }
        int flame_ok = hit_ok && hit_keep_ok && hit_expl_ok && miss_ok;
        printf("TEST fireball vs Bowser flame: hit=%d expl=%d flame_keeps_flying=%d miss_tail=%d ok=%d\n",
               hit_ok, hit_expl_ok, hit_keep_ok, miss_ok, flame_ok);
        if (flame_ok) pass++; else fail++;
    }
    {
        Game g; memset(&g, 0, sizeof(g));
        game_init(&g); g.hard_mode = true; game_start(&g, 1, 1, 4); step(&g, in, 125);
        Enemy *pd = NULL;
        g.p.star_timer = 600;
        for (int f = 0; f < 40 && !pd; f++) {
            hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in);
            for (int i = 0; i < MAX_ENEMIES; i++)
                if (g.enemies[i].active && g.enemies[i].type == EN_PODOBOO) pd = &g.enemies[i];
        }
        int hit_ok = 0, expl_ok = 0, alive_ok = 0;
        if (pd) {
            for (int f = 0; f < 30 && pd->y_speed >= 0; f++) { hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in); }
            int rising = (pd->y_speed < 0);
            int score0 = g.score[0], kills0 = g.stat_enemies_killed;
            float v = (float)pd->y_speed, px = pd->x, py = pd->y;
            Fireball *f = &g.fireballs[0];
            memset(&g.fireballs, 0, sizeof(g.fireballs));
            /* the Podoboo rises v px this tick: its next box is [x+3, x+13] x [y+v+14, y+v+20];
             * the fireball's next box is [x+4, x+12] x [y+v+11.25, y+v+19.25] */
            f->active = true; f->x = px + 4.0f; f->y = py + v + 11.0f; f->vx = 0.0f; f->vy = 0.0f; f->timer = 100;
            hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in);
            hit_ok = (rising && f->explode == 6 && f->active && pd->active && pd->type == EN_PODOBOO &&
                      pd->state == 0 && pd->y < py && g.score[0] == score0 && g.stat_enemies_killed == kills0 && !g.p.dead);
            for (int k = 0; k < 5; k++) { hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in); }
            int exp5 = (f->explode == 1 && f->active);
            hover_cam(&g, 200.0f, 260.0f); game_tick(&g, in);
            expl_ok = (exp5 && f->explode == 0 && !f->active);
            alive_ok = (pd->active && pd->type == EN_PODOBOO && pd->y < py && pd->y_speed < 0);
        }
        int ok = hit_ok && expl_ok && alive_ok;
        printf("TEST fireball vs Podoboo: hit=%d expl=%d podoboo_keeps_flying=%d ok=%d\n", hit_ok, expl_ok, alive_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- HurtBowser (11142): in worlds 1-7 the fake Bowser turns into BowserIdentities[world]
     *      (Goomba, Green Koopa, Buzzy Beetle, Spiny, Lakitu, Bloober, Hammer Bro) and falls;
     *      only world 8 keeps Bowser (the real dragon dies, then KillAllEnemies) ---- */
    {
        static const uint8_t expect[8] = { EN_GOOMBA, EN_KOOPA_GREEN, EN_BUZZY, EN_SPINY,
                                           EN_LAKITU, EN_BLOOBER, EN_HAMMER, EN_BOWSER };
        static const int bx[8] = { 2160, 2160, 2160, 2672, 2160, 2160, 3184, 4720 };
        int trans_ok = 1, fall_ok = 1, detail_bad = 0;
        for (int w = 1; w <= 8; w++) {
            Game g; memset(&g, 0, sizeof(g));
            game_init(&g); game_start(&g, 1, w, 4); step(&g, in, 125);
            float cam = (float)bx[w - 1] - 128.0f, px = cam + 50.0f;
            Enemy *bow = NULL;
            for (int f = 0; f < 40 && !bow; f++) {
                hover_cam(&g, cam, px); game_tick(&g, in);
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER && g.enemies[i].state == 0) bow = &g.enemies[i];
            }
            if (!bow) { trans_ok = 0; fall_ok = 0; detail_bad = w; continue; }
            int score0 = g.score[0], kills0 = g.stat_enemies_killed;
            for (int n = 0; n < 5 && bow->state == 0; n++) {
                hover_cam(&g, cam, px);
                bow->x = bow->base_x;
                memset(&g.fireballs[0], 0, sizeof(g.fireballs[0]));
                g.fireballs[0].active = true; g.fireballs[0].x = bow->x + 4.0f; g.fireballs[0].y = bow->y + 6.0f;
                g.fireballs[0].vx = 0.0f; g.fireballs[0].vy = 0.0f; g.fireballs[0].timer = 200;
                game_tick(&g, in);
            }
            int t_ok = (bow->type == expect[w - 1] && bow->state == 2 && bow->upside == 1 &&
                        bow->hit_points == 0 && bow->vx == 0.0f && bow->vy < 0.0f &&
                        g.score[0] == score0 + 5000 && g.stat_enemies_killed == kills0 + 1 &&
                        (bow->type != EN_PODOBOO && !game_is_firebar(bow->type)));
            if (!t_ok) { trans_ok = 0; detail_bad = w; }
            float y0 = bow->y;
            int f = 0;
            for (; f < 400 && bow->active; f++) { hover_cam(&g, cam, px); game_tick(&g, in); }
            if (!(f > 5 && f < 400 && bow->y > y0)) { fall_ok = 0; detail_bad = w; }
        }
        int ok = trans_ok && fall_ok;
        printf("TEST Bowser fire->enemy: types=%d fall=%d bad_world=%d ok=%d\n",
               trans_ok, fall_ok, detail_bad, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- PrimaryHardMode persistence: B on the world-8 ending (GM_VICTORY) sets it, title keeps it ---- */
    {
        Game g; memset(&g, 0, sizeof(g));
        game_init(&g);
        int off0 = !g.hard_mode;
        g.mode = GM_VICTORY; g.mode_timer = 100;
        memset(&in, 0, sizeof(in)); in.b = true; game_tick(&g, in); in.b = false;
        int via_b = (g.mode == GM_TITLE && g.hard_mode);
        game_start(&g, 1, 1, 1);
        int kept = g.hard_mode;
        game_return_to_title(&g);
        int title_kept = g.hard_mode;
        int ok = off0 && via_b && kept && title_kept;
        printf("TEST PrimaryHardMode: off=%d b_on_victory=%d new_game=%d title=%d ok=%d\n",
               off0, via_b, kept, title_kept, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- secret Continue on GAME OVER: hold Jump (A) and press Start restarts at the
     *      beginning of the current world with 3 lives (score kept, power reset); a plain
     *      Start still returns to the title screen. ---- */
    {
        Game g; GameInput in2; memset(&in2, 0, sizeof(in2));
        game_init(&g);
        g.mode = GM_GAMEOVER; g.mode_timer = 100;
        g.world = 5; g.level = 2; g.score[0] = 1234; g.lives[0] = 0; g.lives[1] = 0; g.p.power = 2;
        in2.start = true; in2.a = true;
        game_tick(&g, in2);
        int cont_ok = (g.mode == GM_INTRO && g.world == 5 && g.level == 1 && g.level_index == 16 &&
                       g.mode_timer == 110 && g.lives[0] == 3 && g.lives[1] == 3 &&
                       g.score[0] == 1234 && g.p.power == 0);
        game_init(&g);
        g.mode = GM_GAMEOVER; g.mode_timer = 100; g.world = 3;
        memset(&in2, 0, sizeof(in2)); in2.start = true;
        game_tick(&g, in2);
        int plain_ok = (g.mode == GM_TITLE);
        int ok = cont_ok && plain_ok;
        printf("TEST continue: hold_jump+start=%d world=%d-%d lives=%d power=%d; plain_start_title=%d ok=%d\n",
               cont_ok, g.world, g.level, g.lives[0], g.p.power, plain_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- jumpspring (JumpspringObject $32): Enemy ID $18..$1a, metatiles $67/$68; the 7
     *      springs of the original levels are built from the ENT_JUMP_SPRING records ----
     *      data: 2-1 col188; 3-1 col126; 5-2 col25; 6-3 col38+116; 7-1 col151; 8-2 col44.
     *      Both metatiles are non-solid; only the $67/$68 cells of the spring columns are used. */
    {
        static const struct { int w, l, n, c0, c1; } EXP[6] = {
            { 2, 1, 1, 188, -1 }, { 3, 1, 1, 126, -1 }, { 5, 2, 1, 25, -1 },
            { 6, 3, 2, 38, 116 }, { 7, 1, 1, 151, -1 }, { 8, 2, 1, 44, -1 },
        };
        GameInput none; memset(&none, 0, sizeof(none));
        int data_ok = 1, grid_ok = 1, nonsolid_ok = 1, wall_ok = 1, total = 0;
        for (int k = 0; k < 6; k++) {
            Game g; memset(&g, 0, sizeof(g)); game_init(&g);
            start_world(&g, EXP[k].w, EXP[k].l);
            if (g.nsprings != EXP[k].n) data_ok = 0;
            for (int i = 0; i < g.nsprings && i < 2; i++) {
                int ec = (i == 0) ? EXP[k].c0 : EXP[k].c1;
                const Spring *sp = &g.springs[i];
                if (!sp->active || sp->col != ec || fabsf(sp->x - (float)(ec * TS)) > 0.01f || sp->fixed_y != 176)
                    data_ok = 0;
                if (g.grid[cell_ix(ec, 9)] != 0x67 || g.grid[cell_ix(ec, 10)] != 0x68) grid_ok = 0;
                if (game_cell_solid(&g, ec, 9) || game_cell_solid(&g, ec, 10)) nonsolid_ok = 0;
                total++;
            }
            if (EXP[k].w == 2 && EXP[k].l == 1) {
                /* the 10-tile wall to the right of the 2-1 spring (cols 190-191, rows 1..10)
                 * is solid, the gap column 189 is empty above the ground */
                if (!game_cell_solid(&g, 190, 1) || !game_cell_solid(&g, 190, 10) ||
                    !game_cell_solid(&g, 191, 5) || game_cell_solid(&g, 189, 10)) wall_ok = 0;
            }
            /* idle spring: no frame/timer state left over */
            if (g.js_anim != 0 || g.js_timer != 0 || g.js_spring != 0 || g.js_draw_anim != 0) data_ok = 0;
        }
        int ok = data_ok && grid_ok && nonsolid_ok && wall_ok;
        printf("TEST jumpspring data: springs=%d data=%d grid=%d nonsolid=%d wall=%d ok=%d\n",
               total, data_ok, grid_ok, nonsolid_ok, wall_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- jumpspring bounce (JumpspringHandler 6628 + ChkForLandJumpSpring 12248): landing
     *      on $67 (feet low nibble < 5) snaps the feet to the metatile top (176) and in the
     *      same frame handler anim 1 pushes the player +2 px and draws frame $19 at 176+8.
     *      JumpspringTimer (3 after landing; reloaded with 4 when it expires, DecTimers runs
     *      every frame before the logic): anim 1/2/3 last 4 frames each, anim 4 launches on
     *      its first frame (y == 3 -> BounceJS: Player_Y_Speed = JumpspringForce $f9, anim 0).
     *      Push per frame: y&2 clear (+2) for anim 1-2 (y = 0,1), set (-2) for anim 3-4
     *      (y = 2,3); drawn Y = 176 + {$08,$10,$08,$00}[y]; after launch the idle frame $18
     *      at 176 is drawn.  Without a fresh A press the launch speed is SPRING_VEL_LO
     *      (-8.2, apex feet ~121.4, far below the wall top y=48) and the player falls back
     *      onto the spring.  Big Mario snaps to 176 - 30 = 146 (+2 = 148, feet 178). ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        start_world(&g, 2, 1);
        GameInput none; memset(&none, 0, sizeof(none));
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2860.0f; g.p.x = 3010.0f; g.p.y = 150.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 0; g.p.power = 0; g.p.state = 0; g.p.crouch = 0; g.p.invuln = 0;
        int n = -1;
        for (int f = 0; f < 20 && n < 0; f++) {
            game_tick(&g, none);
            if (g.js_anim != 0) n = f;
        }
        int land_ok = (n == 5 && fabsf(g.p.y - 162.0f) < 0.01f && g.p.on_ground && g.p.vy == 0.0f &&
                       g.js_anim == 1 && g.js_timer == 3 && g.js_spring == 1 && !g.js_force_hi &&
                       g.js_draw_anim == 1 && g.js_draw_y == 184);
        static const float EY[12] = { 164, 166, 168, 170, 172, 174, 176, 174, 172, 170, 168, 166 };
        static const int EA[12] = { 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 0 }; /* js_anim after the tick */
        static const int ET[12] = { 2, 1, 4, 3, 2, 1, 4, 3, 2, 1, 4, 3 }; /* js_timer after the tick */
        static const int ED[12] = { 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 0 }; /* js_draw_anim shown */
        static const int DY[12] = { 184, 184, 184, 192, 192, 192, 192, 184, 184, 184, 184, 176 };
        int seq_ok = 1, launch_ok = 1;
        for (int k = 0; k < 12 && seq_ok; k++) {
            game_tick(&g, none);
            if (fabsf(g.p.y - EY[k]) > 0.01f || g.js_anim != EA[k] || g.js_timer != ET[k] ||
                g.js_draw_anim != ED[k] || g.js_draw_y != DY[k]) seq_ok = 0;
            if (k < 11 && (fabsf(g.p.vy) > 0.001f || !g.p.on_ground)) seq_ok = 0;
            if (k == 11)
                launch_ok = (fabsf(g.p.vy + 8.2f) < 0.01f && !g.p.on_ground && g.p.ride == 0 &&
                             g.p.jump_hold == 0);
        }
        /* next tick: plain gravity 0.52 (never the held-jump gravity), y 166 - 7.68 = 158.32 */
        game_tick(&g, none);
        int fly_ok = (fabsf(g.p.vy + 7.68f) < 0.01f && fabsf(g.p.y - 158.32f) < 0.01f && !g.p.on_ground);
        float min_feet = g.p.y + 16.0f;
        int reland = 0;
        for (int f = 0; f < 120; f++) {
            game_tick(&g, none);
            if (g.p.y + 16.0f < min_feet) min_feet = g.p.y + 16.0f;
            if (g.js_anim != 0) { reland = f + 1; break; }
        }
        int arc_ok = (fabsf(min_feet - 121.40f) < 0.6f && reland > 0);
        Game gb; memset(&gb, 0, sizeof(gb)); game_init(&gb);
        start_world(&gb, 2, 1);
        gb.nspawns = 0; memset(gb.enemies, 0, sizeof(gb.enemies));
        gb.cam_x = 2860.0f; gb.p.x = 3010.0f; gb.p.y = 140.0f; gb.p.vx = 0.0f; gb.p.vy = 0.0f;
        gb.p.on_ground = 0; gb.p.power = 1; gb.p.state = 0; gb.p.crouch = 0;
        for (int f = 0; f < 20 && gb.js_anim == 0; f++) game_tick(&gb, none);
        int big_ok = (gb.js_anim == 1 && fabsf(gb.p.y - 148.0f) < 0.01f &&
                      fabsf(gb.p.y + 30.0f - 178.0f) < 0.01f);
        int ok = land_ok && seq_ok && launch_ok && fly_ok && arc_ok && big_ok;
        printf("TEST jumpspring bounce: land=%d seq=%d launch=%d fly=%d apex_feet=%.2f reland=%d big=%d ok=%d\n",
               land_ok, seq_ok, launch_ok, fly_ok, min_feet, reland, big_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- jumpspring in 2-1: run right into the spring, jump on it, no A press during the
     *      compression -> low launch (-8.2) cannot clear the 10-tile wall (top y=48): the player
     *      bumps its left side at x = 190*16 - 12 = 3028 and falls back to the ground there. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        start_world(&g, 2, 1);
        GameInput none; memset(&none, 0, sizeof(none));
        g.cam_x = 2860.0f; g.p.x = 2940.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.power = 0; g.p.state = 0;
        int jump_hold = 0, jumped = 0, landed = -1, launched = -1, late_boost = 0;
        float max_x = 0.0f, launch_vy = 0.0f, min_feet = 1e9f;
        for (int f = 0; f < 420; f++) {
            GameInput ai; memset(&ai, 0, sizeof(ai));
            ai.right = 1; ai.b = 1;
            if (g.p.on_ground && g.js_anim == 0 && !jumped && g.p.x >= 2995.0f) { jump_hold = 16; jumped = 1; }
            if (jump_hold > 0) { ai.a = 1; jump_hold--; }
            game_tick(&g, ai);
            if (g.p.y + 16.0f < min_feet) min_feet = g.p.y + 16.0f;
            if (landed < 0 && g.js_anim != 0) landed = f;
            if (landed >= 0 && launched < 0 && g.js_anim == 0 && g.p.vy < -5.0f) {
                launched = f; launch_vy = g.p.vy;
            }
            if (launched >= 0 && g.js_force_hi) late_boost = 1;
            if (launched >= 0 && g.p.x > max_x) max_x = g.p.x;
        }
        int ok = (landed >= 0 && launched > landed && !late_boost && fabsf(launch_vy + 8.2f) < 0.01f &&
                  min_feet > 100.0f && g.p.on_ground && fabsf(g.p.y - 192.0f) < 0.01f &&
                  fabsf(g.p.x - 3028.0f) < 0.5f && max_x <= 3029.0f &&
                  g.flag_phase == 0 && g.world == 2 && g.level == 1 && !g.p.dead);
        printf("TEST jumpspring low bounce: landed=%d launched=%d vy=%.2f apex_feet=%.2f ground_x=%.2f maxx=%.2f flag=%d ok=%d\n",
               landed, launched, launch_vy, min_feet, g.p.x, max_x, g.flag_phase, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- jumpspring in 2-1 with the A boost: a fresh A press while JumpspringAnimCtrl has
     *      y >= 1 (anim >= 2, i.e. from the second compression frame on) sets JumpspringForce
     *      $f4 (SPRING_VEL_HI -13.6).  The run right -> jump onto the spring -> fresh A during
     *      the compression -> high launch clears the wall (feet apex ~10.9 < wall top 48),
     *      lands on the wall top, runs off and reaches the flagpole at col 200: 2-1 finishes
     *      and the next area (2-2) starts. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        start_world(&g, 2, 1);
        GameInput none; memset(&none, 0, sizeof(none));
        g.cam_x = 2860.0f; g.p.x = 2940.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.power = 0; g.p.state = 0;
        int jump_hold = 0, jumped = 0, boosted = 0, boost_frame = -1, landed = -1, launched = -1;
        int on_wall = -1, flag_frame = -1, finish = -1, force_hi = 0;
        int flag_jump = 0, flag_jumped = 0;
        float min_feet = 1e9f, launch_vy = 0.0f;
        for (int f = 0; f < 1000; f++) {
            GameInput ai; memset(&ai, 0, sizeof(ai));
            ai.right = 1; ai.b = 1;
            if (g.mode == GM_PLAY && g.world == 2 && g.level == 1) {
                if (g.p.on_ground && g.js_anim == 0 && !jumped && g.p.x >= 2995.0f) { jump_hold = 16; jumped = 1; }
                if (jump_hold > 0) { ai.a = 1; jump_hold--; }
                if (g.js_anim >= 2 && !boosted) { ai.a = 1; boosted = 1; boost_frame = f; }
                /* after running off the wall onto the ground: jump at the flagpole base block */
                if (g.flag_phase == 0) {
                    if (flag_jump > 0) { ai.a = 1; flag_jump--; }
                    else if (g.p.on_ground && g.p.x >= g.flag_x - 12.5f && !flag_jumped) {
                        flag_jump = 22; ai.a = 1; flag_jumped = 1;
                    }
                }
            }
            game_tick(&g, ai);
            if (g.p.y + 16.0f < min_feet) min_feet = g.p.y + 16.0f;
            if (landed < 0 && g.js_anim != 0) landed = f;
            if (landed >= 0 && launched < 0 && g.js_anim == 0 && g.p.vy < -10.0f) {
                launched = f; launch_vy = g.p.vy; force_hi = g.js_force_hi;
            }
            if (g.mode == GM_PLAY && g.world == 2 && g.level == 1) {
                if (on_wall < 0 && g.p.on_ground && g.p.y <= 33.0f && g.p.x > 3040.0f && g.p.x < 3072.0f)
                    on_wall = f;
                if (flag_frame < 0 && g.flag_phase > 0) flag_frame = f;
            } else if (finish < 0) { finish = f; break; }
            if (g.p.dead) break;
        }
        int ok = (landed >= 0 && boosted && boost_frame > landed - 1 && launched > boost_frame &&
                  fabsf(launch_vy + 13.6f) < 0.01f && force_hi &&
                  min_feet <= 16.0f && on_wall > launched && flag_frame > on_wall && finish > flag_frame &&
                  g.world == 2 && g.level == 2);
        printf("TEST jumpspring 2-1 boost: landed=%d boost=%d launched=%d(vy=%.2f) apex_feet=%.2f wall_top=%d flag=%d finish=%d now=%d-%d ok=%d\n",
               landed, boost_frame, launched, launch_vy, min_feet, on_wall, flag_frame, finish,
               g.world, g.level, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 2-1 GreenParatroopaJump ($0e, EN_PARATROOPA_JUMP): the three enemy records at
     *      x = 2416/2704/2736 are hopping green paratroopas (InitJumpGPTroopa 8868,
     *      MoveJumpingEnemy 9371, EnemyJump 12661), not flying paratroopas.  They hop along
     *      the ground to the left at -0.5 px/frame, and once the camera moves on they are
     *      erased by OffscreenBoundsCheck like any normal enemy: none may linger at the left
     *      screen edge and walk back into the flagpole/castle scene after the flag is grabbed. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        GameInput none; memset(&none, 0, sizeof(none));
        game_start(&g, 1, 2, 1);
        step(&g, none, 125); /* skip the intro card but keep the enemy spawn stream */
        filter_spawns(&g, EN_PARATROOPA_JUMP, EN_PARATROOPA_JUMP);
        g.cam_x = 2358.0f; g.p.x = 2470.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.on_ground = 1; g.p.power = 0; g.p.state = 0;
        game_tick(&g, none);                                   /* slot 0 (x=2416) spawns */
        Enemy *e0 = &g.enemies[0];
        int sp0 = e0->active && e0->type == EN_PARATROOPA_JUMP && e0->w == 14 && e0->h == 24 &&
                  fabsf(e0->x - 2415.5f) < 0.01f && fabsf(e0->y - 184.0f) < 0.01f &&
                  e0->vx == -0.5f && e0->dir == -1;
        g.cam_x = 2450.0f; g.p.x = 2562.0f;
        game_tick(&g, none);                                   /* x=2704/2736 spawn too */
        Enemy *jp[3] = { NULL, NULL, NULL };
        int found = 0;
        for (int i = 0; i < MAX_ENEMIES && found < 3; i++) {
            Enemy *e = &g.enemies[i];
            if (e->active && e->type == EN_PARATROOPA_JUMP) jp[found++] = e;
        }
        static const float JPSPAWN[3] = { 2415.0f, 2703.5f, 2735.5f };
        int spawn_ok = (sp0 && found == 3 && jp[0] && fabsf(jp[0]->x - JPSPAWN[0]) < 0.01f);
        for (int k = 1; k < 3; k++) {
            Enemy *e = jp[k];
            if (!(e && e->active && e->w == 14 && e->h == 24 &&
                  fabsf(e->x - JPSPAWN[k]) < 0.01f &&
                  fabsf(e->y - 184.0f) < 0.01f && e->vx == -0.5f && e->dir == -1))
                spawn_ok = 0;
        }
        float base_x[3], min_y[3] = { 999.0f, 999.0f, 999.0f };
        for (int k = 0; k < 3; k++) base_x[k] = jp[k] ? jp[k]->x : 0.0f;
        int left_ok = 1;
        for (int f = 0; f < 100; f++) {
            game_tick(&g, none);
            for (int k = 0; k < 3; k++) {
                Enemy *e = jp[k];
                if (!e) { left_ok = 0; continue; }
                if (!e->active || e->vx != -0.5f || e->x > base_x[k] + 0.01f) left_ok = 0;
                if (e->y < min_y[k]) min_y[k] = e->y;
            }
        }
        int hop_ok = left_ok;
        for (int k = 0; k < 3; k++) {
            if (!(jp[k] && jp[k]->active && fabsf(jp[k]->x - (base_x[k] - 50.0f)) < 0.01f &&
                  min_y[k] < 160.0f))
                hop_ok = 0;
        }
        /* flagpole scene: the paratroopas are far behind the camera and must be erased; the
         * whole 2-1 flag sequence must play out with no enemy left active. */
        g.p.x = g.flag_x - 20.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        g.cam_x = g.flag_x - 120.0f;
        int flag_hold = 0, flag_enemies = 0, saw_phase = 0, jp_gone = 0;
        for (int f = 0; f < 900 && !(g.world == 2 && g.level == 2); f++) {
            GameInput ai = flag_walk_jump(&g, &flag_hold);
            game_tick(&g, ai);
            if (g.flag_phase > 0) {
                saw_phase = 1;
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active) flag_enemies++;
            }
            if (f == 2) {
                jp_gone = 1;
                for (int k = 0; k < 3; k++) if (jp[k] && jp[k]->active) jp_gone = 0;
            }
        }
        int finish_ok = (g.world == 2 && g.level == 2);
        int ok = spawn_ok && hop_ok && jp_gone && saw_phase && flag_enemies == 0 && finish_ok;
        printf("TEST 2-1 jumping paratroopas: spawn=%d(type=%d) hop=%d(miny=%.0f/%.0f/%.0f) "
               "gone=%d flag_enemies=%d finish=%d(%d-%d) ok=%d\n",
               spawn_ok, EN_PARATROOPA_JUMP, hop_ok, min_y[0], min_y[1], min_y[2],
               jp_gone, flag_enemies, finish_ok, g.world, g.level, ok);
        if (ok) pass++; else fail++;
    }

    /* ============================ underwater areas (2-2 / 7-2) ============================ */
    GameInput none; memset(&none, 0, sizeof(none));

    /* ---- 2-2 start: the player drops in from the top-left corner (PlayerEntranceCtrl 0:
     *      X = $28, Y = 0) and sinks to the sea floor with the original water physics.  The
     *      trace matches the FCEUX recording of the original frame for frame: the first frames
     *      use VerticalForce $18 while Y < $14, then $28, and at Y = 52 the state is
     *      Y_Speed 3, Y_MoveForce 200, YMF_Dummy 240.  Landing snaps the box top to Y = 176. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        game_start(&g, 1, 2, 2);
        int play_f = -1, land_f = -1, saw_vf18 = 0, saw_vf40 = 0, trace_ok = 0;
        for (int f = 0; f < 400; f++) {
            game_tick(&g, none);
            if (g.mode == GM_PLAY) {
                if (play_f < 0) play_f = f;
                int Y = water_y(&g);
                if (g.p.v_force == 0x18) saw_vf18 = 1;
                if (g.p.v_force == 0x28) saw_vf40 = 1;
                if (Y == 52 && g.p.ys_speed == 3 && g.p.ys_force == 200 && g.p.ys_dummy == 240 &&
                    g.p.v_force == 40 && g.p.v_force_down == 40 && g.p.pstate == 1) trace_ok = 1;
                if (g.p.pstate == 0) { land_f = f; break; }
            }
        }
        int ok = (g.lvl && g.lvl->area_type == 0 && g.lvl->grid_off == LEVELS[5].grid_off &&
                  g.world == 2 && g.level == 2 && play_f >= 0 && land_f > play_f &&
                  saw_vf18 && saw_vf40 && trace_ok &&
                  fabsf(g.p.y - 192.0f) < 0.01f && g.p.on_ground && g.p.ys_speed == 0 && g.p.ys_force == 0 &&
                  g.p.pstate == 0 && game_music_track(&g) == MUSIC_WATER);
        g.hurry_up = true;
        ok = ok && game_music_track(&g) == MUSIC_WATER_FAST;
        printf("TEST water 2-2 start: play_f=%d land_f=%d trace=%d vf18=%d vf40=%d y=%.0f pstate=%d music=1 ok=%d\n",
               play_f, land_f, trace_ok, saw_vf18, saw_vf40, g.p.y, g.p.pstate, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- underwater physics: sea floor walking (friction $98, cap 1.0 px/frame), the stroke
     *      tables from the floor (InitJS numbers identical to the FCEUX trace), sinking when A
     *      is released, the single-stroke apex Y=153 while A stays held, and repeated taps. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        int guard = 0;
        while (g.p.pstate != 0 && guard++ < 300) game_tick(&g, none);
        int landed0 = (g.p.pstate == 0 && fabsf(g.p.y - 192.0f) < 0.01f && g.p.on_ground == 1);
        GameInput r = none; r.right = true;
        game_tick(&g, r);
        int f0 = (g.p.xs_speed == 1 && g.p.xs_force == 48 && g.p.xs_abs == 1 && g.p.moving_dir == 1 &&
                  fabsf(g.p.vx - 1.0f / 16.0f) < 0.001f);
        game_tick(&g, r);
        int f1 = (g.p.xs_speed == 1 && g.p.xs_force == 200 && g.p.xs_abs == 1);
        game_tick(&g, r);
        int f2 = (g.p.xs_speed == 2 && g.p.xs_force == 96 && g.p.xs_abs == 2);
        step(&g, r, 45);
        int cap = (g.p.xs_speed == 16 && g.p.xs_abs == 16 && fabsf(g.p.vx - 1.0f) < 0.001f);
        float x0 = g.p.x;
        step(&g, r, 40);
        int dist = (fabsf(g.p.x - (x0 + 40.0f)) < 0.01f);
        int stop_f = -1;
        for (int f = 0; f < 30; f++) { game_tick(&g, none); if (g.p.xs_speed == 0) { stop_f = f; break; } }
        int stop_ok = (stop_f >= 0 && g.p.xs_abs == 0);
        /* stroke from the sea floor: one tick with A: InitJS (tables y = 5), gravity applied */
        water_place(&g, 100.0f, 176, 0);
        GameInput a = none; a.a = true;
        game_tick(&g, a);
        int st0 = (g.p.swim_timer == 32 && g.p.swim_origin == 176 && g.p.pstate == 1 &&
                   g.p.ys_speed == -2 && g.p.v_force == 13 && g.p.v_force_down == 10 &&
                   g.p.ys_force == 141 && g.p.ys_dummy == 128 && water_y(&g) == 174);
        game_tick(&g, a); /* A still held: the weak upward force stays */
        int st1 = (g.p.swim_timer == 31 && g.p.v_force == 13 && water_y(&g) == 173 &&
                   g.p.ys_force == 154 && g.p.ys_dummy == 13);
        game_tick(&g, none); /* A released: DumpFall restores the falling force $0a */
        int st2 = (g.p.v_force == 10 && water_y(&g) == 171 && g.p.ys_force == 164 && g.p.ys_dummy == 167);
        int sink_f = -1;
        for (int f = 0; f < 200; f++) { game_tick(&g, none); if (g.p.pstate == 0) { sink_f = f; break; } }
        int sink_ok = (sink_f > 0 && fabsf(g.p.y - 192.0f) < 0.01f && g.p.ys_speed == 0 && g.p.ys_force == 0 &&
                       g.p.on_ground == 1);
        /* holding A continuously gives a single stroke: apex Y = 153 (FCEUX trace), then the
         * player sinks back and lands on the floor again */
        water_place(&g, 100.0f, 176, 0);
        int minY = 999, end_ps = -1;
        for (int f = 0; f < 100; f++) {
            game_tick(&g, a);
            int Y = water_y(&g);
            if (Y < minY) minY = Y;
            end_ps = g.p.pstate;
        }
        int hold_ok = (minY == 153 && end_ps == 0 && fabsf(g.p.y - 192.0f) < 0.01f);
        /* tapping A every 12 frames swims upward stroke by stroke (2 frames held each tap) */
        water_place(&g, 100.0f, 176, 0);
        int tap_min = 999;
        for (int f = 0; f < 120; f++) {
            GameInput ai = none;
            if ((f % 12) < 2) ai.a = true;
            game_tick(&g, ai);
            int Y = water_y(&g);
            if (Y < tap_min) tap_min = Y;
        }
        int tap_ok = (tap_min <= 40 && g.p.pstate == 1);
        int ok = landed0 && f0 && f1 && f2 && cap && dist && stop_ok && st0 && st1 && st2 && sink_ok && hold_ok && tap_ok;
        printf("TEST water physics strokes: land=%d f012=%d%d%d cap=%d dist=%d stop=%d(%d) st=%d%d%d sink=%d(%d) hold=%d(apex=%d) taps=%d(min=%d) ok=%d\n",
               landed0, f0, f1, f2, cap, dist, stop_ok, stop_f, st0, st1, st2, sink_ok, sink_f, hold_ok, minY, tap_ok, tap_min, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- horizontal swimming in open water: max 1.5 px/frame ($18 = 24, friction $98; the
     *      2.5 branch needs |vx| >= $19 which the slow cap never reaches), and no friction when
     *      no direction is held while swimming (the speed is preserved); the surface: below
     *      Y < $14 ProcSwim forces VerticalForce $18 and the player never swims out of the top. */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 300.0f;
        water_place(&g, 340.0f, 30, 1);
        GameInput r = none; r.right = true;
        step(&g, r, 45);
        int swimcap = (g.p.xs_speed == 24 && g.p.xs_abs == 24 && fabsf(g.p.vx - 1.5f) < 0.001f &&
                       g.p.moving_dir == 1 && g.p.pstate == 1 && g.p.x > 368.0f);
        float xr = g.p.x;
        step(&g, none, 10); /* no direction held: ImposeFriction is skipped in JumpSwimSub */
        int coast = (g.p.xs_speed == 24 && fabsf(g.p.x - (xr + 15.0f)) < 0.01f && g.p.pstate == 1);
        /* press left: decelerates (doubled friction $130/256 because facing != moving dir) and
         * turns around to the leftward cap -24 */
        water_place(&g, 340.0f, 60, 1);
        g.p.xs_speed = 24; g.p.xs_abs = 24; g.p.moving_dir = 1; g.p.facing = 1;
        GameInput l = none; l.left = true;
        int turned = 0;
        for (int f = 0; f < 70; f++) { game_tick(&g, l); if (g.p.xs_speed == -24 && g.p.moving_dir == 2 && g.p.facing == -1) { turned = 1; break; } }
        /* surface: strokes brought the player up; below Y < 20 the extra force $18 applies */
        water_place(&g, 400.0f, 40, 1);
        int minY = 999, vf_at_top = 0;
        for (int f = 0; f < 180; f++) {
            GameInput ai = none;
            if ((f % 12) < 2) ai.a = true;
            game_tick(&g, ai);
            int Y = water_y(&g);
            if (Y < 20 && g.p.v_force == 0x18) vf_at_top = 1;
            if (Y < minY) minY = Y;
        }
        int surface_ok = (vf_at_top && minY >= -2 && minY <= 12);
        int ok = swimcap && coast && turned && surface_ok;
        printf("TEST water swim horizontal/coast: cap=%d coast=%d turned=%d surface=%d(minY=%d) ok=%d\n",
               swimcap, coast, turned, surface_ok, minY, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- water block collision: the head probe (small: X+8, Y+18) bumps a solid metatile from
     *      below (Sfx_Bump, Y_Speed = 1, the player stays below the block), collects a coin
     *      metatile without stopping, the sea weed column $22 is solid (the sea floor walk from
     *      X=40 is blocked at col 11: original X 162 -> port p.x 164) and is passed by swimming
     *      over it. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 400.0f;
        g.grid[30 * 13 + 5] = 0x69; g.cell[30 * 13 + 5] = CT_SOLID;
        water_place(&g, 480.0f, 130, 1);
        GameInput a = none; a.a = true;
        int minY = 999, bump_f = -1, bumped = 0;
        for (int f = 0; f < 30; f++) {
            game_tick(&g, a);
            int Y = water_y(&g);
            if (Y < minY) minY = Y;
            if (g.last_sfx == SND_BUMP && g.last_sfx_tick == g.tick && bump_f < 0) {
                bump_f = f; bumped = (g.p.ys_speed == 1);
            }
        }
        int solid_ok = (bump_f >= 0 && bumped && minY == 109 && g.p.ys_speed >= 0);
        /* coin metatile (0xc3): collected on the head probe, the ascent not stopped; the erased
         * cell becomes the water blank metatile $87 (four solid $26 tiles, as RemoveCoin_Axe
         * writes BlockGfxData offset 4 in AreaType 0), not an empty cell that would expose the
         * light backdrop $22 as a 16x16 square. */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 400.0f;
        g.grid[30 * 13 + 5] = 0xc3; g.cell[30 * 13 + 5] = CT_COIN;
        water_place(&g, 480.0f, 130, 1);
        int cmin = 999;
        for (int f = 0; f < 30; f++) {
            game_tick(&g, a);
            int Y = water_y(&g);
            if (Y < cmin) cmin = Y;
        }
        int coin_ok = (g.coins[0] == 1 && g.cell[30 * 13 + 5] == CT_EMPTY && g.grid[30 * 13 + 5] == 0x87 && cmin <= 108);
        /* sea floor walk from the start position: blocked by the sea weed column 11 */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        int cb_seen = 0;
        GameInput r = none; r.right = true;
        float maxx = 0.0f;
        for (int f = 0; f < 220; f++) {
            game_tick(&g, r);
            if (g.p.x > maxx) maxx = g.p.x;
            if ((g.p.collision_bits & 1) == 0) cb_seen = 1;
        }
        int weed_ok = (fabsf(g.p.x - 164.0f) < 0.01f && maxx <= 164.01f && cb_seen && g.p.pstate == 0);
        /* swimming over the sea weed (Y about 76..100 passes rows 5/6 where col 11 is open) */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        water_place(&g, 150.0f, 100, 1);
        for (int f = 0; f < 80; f++) {
            GameInput ai = none; ai.right = true;
            if ((f % 12) < 2) ai.a = true;
            game_tick(&g, ai);
        }
        int over_ok = (g.p.x > 235.0f && g.p.pstate == 1);
        int ok = solid_ok && coin_ok && weed_ok && over_ok;
        printf("TEST water blocks/seaweed: solid=%d(f=%d minY=%d) coin=%d(min=%d coins=%d) weed=%d(x=%.0f max=%.0f cb=%d) over=%d(x=%.0f) ok=%d\n",
               solid_ok, bump_f, minY, coin_ok, cmin, g.coins[0], weed_ok, g.p.x, maxx, cb_seen, over_ok, g.p.x, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- whirlpools (2-2: Hole_Empty objects -> left extent 1040/2080/2496, lengths
     *      96/160/128): pull 1 px towards the centre on odd frames only, extra gravity $10
     *      with the vertical speed clamped at 1, the stronger stroke tables (index 6: force
     *      $04/down $09, speed -1) while inside, and the pit under the first whirlpool. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        GameInput a = none; a.a = true;
        int data_ok = (g.nwhirl == 3 &&
                       fabsf(g.whirlpools[0].left - 1040.0f) < 0.01f && g.whirlpools[0].len == 96 &&
                       fabsf(g.whirlpools[1].left - 2080.0f) < 0.01f && g.whirlpools[1].len == 160 &&
                       fabsf(g.whirlpools[2].left - 2496.0f) < 0.01f && g.whirlpools[2].len == 128);
        g.cam_x = 1000.0f;
        water_place(&g, 1104.0f, 110, 1); /* original X 1102 > centre 1088 */
        int pull_l = 1, flag_ok = 1, odd_n = 0, ycap_ok = 1, ys_max = 0;
        for (int f = 0; f < 20; f++) {
            float bx = g.p.x;
            int odd = (g.tick + 1) & 1;
            game_tick(&g, none);
            float dx = g.p.x - bx;
            if (odd) { odd_n++; if (dx != -1.0f) pull_l = 0; }
            else if (dx != 0.0f) pull_l = 0;
            if (g.p.whirlpool_flag != 1) flag_ok = 0;
            if (g.p.ys_speed > 1) ycap_ok = 0;
            if (g.p.ys_speed > ys_max) ys_max = g.p.ys_speed;
        }
        int right_ok = (pull_l && odd_n == 10 && fabsf(g.p.x - 1094.0f) < 0.01f && flag_ok && ycap_ok && ys_max == 1);
        /* left of the centre: pulled right (collision bit 0 set) */
        water_place(&g, 1052.0f, 110, 1); /* original X 1050 < 1088 */
        int pull_r = 1;
        for (int f = 0; f < 10; f++) {
            float bx = g.p.x;
            int odd = (g.tick + 1) & 1;
            game_tick(&g, none);
            float dx = g.p.x - bx;
            if (odd && dx != 1.0f) pull_r = 0;
            if (!odd && dx != 0.0f) pull_r = 0;
        }
        int left_ok = (pull_r && fabsf(g.p.x - 1057.0f) < 0.01f);
        /* stroke inside the whirlpool uses the stronger tables (y = 6) */
        water_place(&g, 1052.0f, 110, 1);
        game_tick(&g, none);
        int pre_flag = (g.p.whirlpool_flag == 1);
        game_tick(&g, a);
        int st_in = (pre_flag && g.p.v_force == 4 && g.p.v_force_down == 9 && g.p.ys_speed == -1 &&
                     g.p.ys_force == 20 && g.p.ys_dummy == 4 && water_y(&g) == 108 &&
                     g.p.swim_timer == 32 && g.p.whirlpool_flag == 1 && fabsf(g.p.x - 1053.0f) < 0.01f);
        game_tick(&g, none);
        int rel_in = (g.p.v_force == 9 && g.p.ys_force == 45 && g.p.ys_dummy == 53 && water_y(&g) == 106);
        /* outside: normal falling reaches Y_Speed 3 before landing; inside the whirlpool the
         * vertical speed never exceeds 1 and the first hole swallows the player (pit death) */
        g.cam_x = 900.0f;
        water_place(&g, 900.0f, 40, 1);
        int maxys = 0, landed_out = 0;
        for (int f = 0; f < 200; f++) {
            game_tick(&g, none);
            if (g.p.ys_speed > maxys) maxys = g.p.ys_speed;
            if (g.p.pstate == 0) { landed_out = 1; break; }
        }
        int out_ok = (landed_out && maxys >= 3 && water_y(&g) == 176 && g.p.whirlpool_flag == 0);
        water_place(&g, 1044.0f, 40, 1); /* inside [1040, 1136], over the wall strip col 65 */
        int in_maxys = 0, died = 0, death_f = -1;
        for (int f = 0; f < 260; f++) {
            game_tick(&g, none);
            if (g.p.pstate == 1 && g.p.ys_speed > in_maxys) in_maxys = g.p.ys_speed;
            if (g.mode == GM_DEAD) { died = 1; death_f = f; break; }
        }
        int in_ok = (in_maxys == 1 && died && death_f > 0);
        int ok = data_ok && right_ok && left_ok && st_in && rel_in && out_ok && in_ok;
        printf("TEST whirlpool: data=%d right=%d(x=%.0f) left=%d stroke=%d rel=%d out=%d(maxys=%d) in=%d(maxys=%d died=%d@%d) ok=%d\n",
               data_ok, right_ok, g.p.x, left_ok, st_in, rel_in, out_ok, maxys, in_ok, in_maxys, died, death_f, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Bloober (2-2 enemy stream: 6 bloobers, id 7 -> EN_BLOOBER; +8 through
     *      CheckpointEnemyID): spawn 352/184, SmallBBox, palette 3, moving left; the swimming
     *      cycle every 8 frames (force/speed 1 -> 2 -> 1 -> 0, then counter 2, timer 2), the
     *      float-down 1 px on every other frame while deflated and EnemyIntervalTimer (21-frame
     *      units) runs out, then the counter resets and it swims up again. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        game_start(&g, 1, 2, 2); step(&g, none, 125);
        /* E_WaterArea2 stream order: the hard-mode-only record at x=1232 (page 4, $d6 $c7)
         * precedes the normal record at x=1136 ($78 $07); ProcessEnemyData blocks on 1232 until
         * ScreenRight+48 reaches it, so the 1136 record is already behind the screen boundary
         * and gets skipped (original: 2-2 spawns 6 Bloobers, 7-2 spawns 13 = 6 normal + 7 hard).
         * Verified in FCEUX. */
        int nbloob = 0, has1136 = 0;
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type != EN_BLOOBER) continue;
            nbloob++;
            if (((int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8)) == 1136) has1136 = 1;
        }
        int spawns_ok = (nbloob == 6 && !has1136 && g.nspawns == 6);
        memset(g.enemies, 0, sizeof(g.enemies));
        g.nspawns = 1; g.spawns[0].xlo = 352 & 0xff; g.spawns[0].xhi = 352 >> 8; g.spawns[0].y = 176;
        g.spawns[0].type = EN_BLOOBER; g.spawns[0].hard = 0;
        memset(g.spawn_done, 0, sizeof(g.spawn_done));
        g.cam_x = 60.0f;
        game_tick(&g, none);
        Enemy *e = NULL;
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].x == 352.0f) e = &g.enemies[i];
        int init_ok = (e && e->type == EN_BLOOBER && e->state == 0 && fabsf(e->y - 184.0f) < 0.01f && e->w == 16 && e->h == 24 &&
                       e->pal == 3 && e->dir == -1);
        int swim_ok = 0, float_ok = 0, reset_ok = 0;
        float endx = 0;
        if (init_ok) {
            water_place(&g, 300.0f, 140, 1);
            e->x = 400.0f; e->y = 170.0f; e->blo_speed = 0; e->blo_counter = 0; e->y_force = 0; e->timer = 0; e->dir = -1;
            while ((g.tick & 7) != 7) game_tick(&g, none);
            /* 32 frames: four 8-frame steps of the swimming cycle */
            static const int E_SPD[4] = { 1, 2, 1, 0 };
            static const int E_CNT[4] = { 0, 1, 1, 2 };
            swim_ok = 1;
            for (int f = 0; f < 25; f++) {
                float bx = e->x, by = e->y;
                game_tick(&g, none);
                int step = f / 8;
                if (e->blo_speed != E_SPD[step] || e->y_force != E_SPD[step] || e->blo_counter != E_CNT[step]) swim_ok = 0;
                if (fabsf(fabsf(e->x - bx) - (float)E_SPD[step]) > 0.01f) swim_ok = 0;
                if (fabsf((e->y - by) + (float)E_SPD[step]) > 0.01f) swim_ok = 0; /* Y -= MoveForce */
            }
            if (e->blo_counter != 2 || e->timer != 2 || e->blo_speed != 0) swim_ok = 0;
            /* deflated: floats down on every even tick; the interval timer counts down and the
             * counter resets to 0 once the timer has expired (player well above the bloober) */
            float_ok = 1;
            int timer_hit0 = 0, ys_up = 0;
            for (int f = 0; f < 160; f++) {
                float by = e->y;
                int even = ((g.tick + 1) & 1) == 0;
                game_tick(&g, none);
                float dy = e->y - by;
                if (e->blo_counter == 2) {
                    if (dy != ((even) ? 1.0f : 0.0f)) float_ok = 0;
                    if (dy > 0) ys_up++;
                    if (e->timer == 0) timer_hit0++;
                } else {
                    if (e->blo_counter == 0 && e->timer == 0) { reset_ok = 1; break; }
                }
            }
            if (ys_up < 10 || timer_hit0 == 0) float_ok = 0;
            endx = e->x;
        }
        int ok = spawns_ok && init_ok && swim_ok && float_ok && reset_ok;
        printf("TEST Bloober: spawns=%d init=%d swim=%d float=%d reset=%d x=%.0f ok=%d\n",
               spawns_ok, init_ok, swim_ok, float_ok, reset_ok, endx, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- $17 frenzy (BulletBillCheepCheep) in water: the AreaFrenzy objects at col 80 (928)
     *      and 96 (1184) set EnemyFrenzyBuffer; one swimming cheep cheep appears every 32
     *      frames 32 px beyond the right screen edge in the first free slot 0..2, Y from
     *      Enemy17YPosData+8 through BitMFilter; slots 0/1 only move left ($0a = 0.25 px/frame,
     *      $0b = 0.5 px/frame), slot 2 also bobs vertically; with three cheeps on screen nothing
     *      spawns; the stop object at col 192 (2720) clears the frenzy buffer. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        int trig_ok = (g.nfrenzy == 3 && fabsf(g.frenzy_trig[0].trigger_x - 928.0f) < 0.01f &&
                       fabsf(g.frenzy_trig[1].trigger_x - 1184.0f) < 0.01f &&
                       fabsf(g.frenzy_trig[2].trigger_x - 2720.0f) < 0.01f && g.frenzy_buf == 0);
        g.cam_x = 1200.0f;
        int sp_f[3] = { -1, -1, -1 };
        int pos_ok = 1, slot3 = 0, fmt_ok = 1, y_fixed_ok = 1, moves_ok = 1;
        for (int f = 0; f < 100; f++) {
            game_tick(&g, none);
            if (f == 0 && g.frenzy_buf != 23) fmt_ok = 0;
            for (int i = 0; i < 3; i++) {
                Enemy *e = &g.enemies[i];
                if (e->active && sp_f[i] < 0) {
                    sp_f[i] = f;
                    static const int Y17[8] = { 0x48, 0x38, 0x98, 0x58, 0x28, 0x68, 0xa8, 0x78 };
                    int y_ok = 0;
                    for (int k = 0; k < 8; k++) if (e->cheep_orig_y == Y17[k]) y_ok = 1;
                    if (e->type != EN_CHEEP || (e->cheep_id != 0x0a && e->cheep_id != 0x0b) ||
                        e->pal != (e->cheep_id == 0x0b ? 2 : 1) || fabsf(e->x - 1487.0f) > 1.01f ||
                        fabsf(e->cheep_orig_y - e->y) > 1.01f || !y_ok) pos_ok = 0;
                }
            }
            for (int i = 3; i < MAX_ENEMIES; i++) if (g.enemies[i].active) slot3 = 1;
        }
        int timing_ok = (sp_f[0] == 0 && sp_f[1] == 32 && sp_f[2] == 64 && !slot3);
        /* positions after 100 frames: expected borrow counts from the force accumulators
         * ($40/$80 per frame -> 0.25 / 0.5 px/frame); slots 0/1 never move vertically, slot 2
         * bobs ($20 per frame -> 1 px every 8 frames) */
        for (int i = 0; i < 3; i++) {
            Enemy *e = &g.enemies[i];
            if (!e->active) { pos_ok = 0; continue; }
            int n = 100 - sp_f[i];
            int data = (e->cheep_id == 0x0b) ? 0x80 : 0x40;
            int d = 0, mv = 0;
            for (int k = 0; k < n; k++) { d -= data; if (d < 0) { d += 256; mv++; } }

            if (fabsf(e->x - (1487.0f - (float)mv)) > 0.01f) moves_ok = 0;
            if (i < 2) {
                if (fabsf(e->y - e->cheep_orig_y) > 0.01f) y_fixed_ok = 0;
            } else {
                int dd = 0, vm = 0;
                for (int k = 0; k < n; k++) {
                    if (e->cheep_flag < 0x10) { dd -= 0x20; if (dd < 0) { dd += 256; vm--; } }
                    else { dd += 0x20; if (dd >= 256) { dd -= 256; vm++; } }
                }

                if (fabsf(e->y - (e->cheep_orig_y + (float)vm)) > 0.01f) moves_ok = 0;
            }
        }
        int vert_ok = y_fixed_ok && (g.enemies[2].cheep_orig_y != g.enemies[2].y);
        /* controlled check of the two horizontal speeds and of the vertical bobbing in slot 2 */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 1800.0f;
        water_place(&g, 1900.0f, 100, 1);
        Enemy *c0 = &g.enemies[2];
        c0->active = true; c0->type = EN_CHEEP; c0->cheep_id = 0x0a; c0->x = 2000.0f; c0->y = 120.0f;
        c0->w = 16; c0->h = 24; c0->cheep_flag = 0x10; c0->cheep_orig_y = 120; c0->anim = 0; c0->y_dummy = 0;
        c0->state = 0; c0->pal = 1;
        for (int f = 0; f < 40; f++) game_tick(&g, none);
        int slow_ok = (fabsf(c0->x - 1990.0f) < 0.01f);  /* $0a: borrow every 4 frames -> 10 px */
        int down_ok = (fabsf(c0->y - 125.0f) < 0.01f);   /* flag $10: +1 px at frames 8,16,.. -> +5 */
        c0->cheep_id = 0x0b; c0->pal = 2; c0->x = 2000.0f; c0->y = 60.0f; c0->cheep_orig_y = 60;
        c0->cheep_flag = 0x00; c0->anim = 0; c0->y_dummy = 0;
        for (int f = 0; f < 40; f++) game_tick(&g, none);
        int fast_ok = (fabsf(c0->x - 1980.0f) < 0.01f);  /* $0b: borrow every 2 frames -> 20 px */
        int up_ok = (fabsf(c0->y - 55.0f) < 0.01f);      /* flag $00: -1 px at frames 1,9,.. -> -5 */
        c0->active = false;
        /* slots 0..2 full: no more cheeps; freeing slot 0 spawns a new one with a new Y */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 1200.0f;
        step(&g, none, 70);
        int three_ok = (g.enemies[0].active && g.enemies[1].active && g.enemies[2].active && !g.enemies[3].active);
        float used_y[3];
        for (int i = 0; i < 3; i++) used_y[i] = g.enemies[i].cheep_orig_y;
        g.enemies[0].active = false;
        int respawn_ok = 0; float y4 = 0;
        for (int f = 0; f < 60 && !respawn_ok; f++) {
            game_tick(&g, none);
            if (g.enemies[0].active) { respawn_ok = 1; y4 = g.enemies[0].cheep_orig_y; }
        }
        int ydistinct = (respawn_ok && fabsf(y4 - used_y[0]) > 0.1f && fabsf(y4 - used_y[1]) > 0.1f &&
                         fabsf(y4 - used_y[2]) > 0.1f);
        /* stop frenzy at col 192: cam 2725 fires the trigger -> buffer cleared */
        g.cam_x = 2725.0f;
        game_tick(&g, none);
        int stop_ok = (g.frenzy_buf == 0 && g.frenzy_trig[2].done == 1);
        int ok = trig_ok && fmt_ok && pos_ok && timing_ok && vert_ok && moves_ok && slow_ok && down_ok &&
                 fast_ok && up_ok && three_ok && respawn_ok && ydistinct && stop_ok;
        printf("TEST cheep frenzy: trig=%d fmt=%d pos=%d timing=%d vert=%d moves=%d slow=%d down=%d fast=%d up=%d three=%d respawn=%d ynew=%d stop=%d ok=%d\n",
               trig_ok, fmt_ok, pos_ok, timing_ok, vert_ok, moves_ok, slow_ok, down_ok, fast_ok, up_ok,
               three_ok, respawn_ok, ydistinct, stop_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- water enemy contact: any touch hurts (no stomping): small Mario dies, Super Mario
     *      shrinks, star Mario knocks the bloober out (200 points, flipped); a fireball
     *      defeats a bloober with the SmallBBox hit box and explodes. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_BLOOBER; e->x = 300.0f; e->y = 160.0f; e->w = 16; e->h = 24;
        e->pal = 3; e->state = 0; e->dir = -1;
        water_place(&g, 294.0f, 150, 1);
        game_tick(&g, none);
        int dead_ok = (g.mode == GM_DEAD && g.p.dead == 1);
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        e = &g.enemies[0];
        e->active = true; e->type = EN_BLOOBER; e->x = 300.0f; e->y = 160.0f; e->w = 16; e->h = 24;
        e->pal = 3; e->state = 0; e->dir = -1;
        g.p.power = 1;
        water_place(&g, 294.0f, 150, 1);
        game_tick(&g, none);
        int shrink_ok = (g.mode == GM_PLAY && g.p.power == 0 && g.p.state == 1 && g.p.invuln > 0 && !g.p.dead);
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        e = &g.enemies[0];
        e->active = true; e->type = EN_BLOOBER; e->x = 300.0f; e->y = 160.0f; e->w = 16; e->h = 24;
        e->pal = 3; e->state = 0; e->dir = -1;
        water_place(&g, 294.0f, 150, 1);
        g.p.star_timer = 100;
        game_tick(&g, none);
        int star_ok = (g.mode == GM_PLAY && !g.p.dead && e->active && e->state == 2 && e->upside == 1 &&
                       g.score[0] >= 200 && g.p.star_timer > 0);
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        e = &g.enemies[0];
        e->active = true; e->type = EN_BLOOBER; e->x = 300.0f; e->y = 160.0f; e->w = 16; e->h = 24;
        e->pal = 3; e->state = 0; e->dir = -1;
        g.p.power = 2;
        water_place(&g, 200.0f, 100, 1);
        Fireball *fb = &g.fireballs[0];
        fb->active = true; fb->x = 296.0f; fb->y = 172.0f; fb->vx = 0.0f; fb->vy = 0.0f; fb->timer = 50; fb->bounces = 0; fb->explode = 0;
        game_tick(&g, none);
        int fire_ok = (e->state == 2 && e->upside == 1 && g.score[0] >= 200 && g.fireballs[0].explode > 0);
        int ok = dead_ok && shrink_ok && star_ok && fire_ok;
        printf("TEST water enemy contact: dead=%d shrink=%d star=%d fireball=%d ok=%d\n", dead_ok, shrink_ok, star_ok, fire_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 2-2 end: standing on the corridor floor (col 188, Y 112) facing right, the side
     *      probe hits the water pipe bottom metatile $6c in col 189 -> PipeDwnS (behind the
     *      background, pipe sound, ChangeAreaTimer = 52); SideExitPipeEntry walks right at
     *      0.5 px/frame (X_Speed $08) to the 16-px boundary (port x 3026), the timer runs out
     *      52 frames after the trigger and the flagpole ending area loads at entrance page 11
     *      (1-1 data at cam 2816, rise scene); after emerging the staircase is climbed and
     *      the flagpole ending leads to World 2-3.  Not on the floor the pipe only blocks. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 2832.0f;
        water_place(&g, 3011.0f, 112, 0);
        GameInput r = none; r.right = true;
        int trig = -1, end_rel = -1, trig_ok = 0, reached_stop = 0;
        for (int f = 0; f < 400; f++) {
            game_tick(&g, r);
            if (trig < 0 && g.pipe_scene == 11) {
                trig = f;
                trig_ok = (g.pipe_timer == 52 && fabsf(g.water_pipe_stop_x - 3026.0f) < 0.01f &&
                           g.water_pipe_col == 189 && g.p.behind_bg == 1 && g.last_sfx == SND_PIPE &&
                           g.last_sfx_tick == g.tick && fabsf(g.p.x - 3013.0f) < 0.01f && g.p.pstate == 0);
            }
            if (trig >= 0 && g.pipe_scene == 11 && fabsf(g.p.x - 3026.0f) < 0.01f && g.p.xs_speed == 0)
                reached_stop = 1;
            if (trig >= 0 && end_rel < 0 && g.lvl && g.lvl->grid_off == LEVELS[0].grid_off) {
                end_rel = f - trig;
                break;
            }
        }
        int stop_x_ok = reached_stop;
        int end_ok = (end_rel == 52 && g.cam_x == 2816.0f && fabsf(g.p.x - 2874.0f) < 0.01f &&
                      fabsf(g.p.y - 256.0f) < 0.01f && g.pipe_scene == 8 && g.p.behind_bg == 1 &&
                      g.world == 2 && g.level == 2 && g.lvl->area_type == 1);
        /* EntrMode2: rises 1 px/frame until the feet are back on the pipe (feet 176 -> p.y 160) */
        int rise_f = -1;
        for (int f = 0; f < 120; f++) {
            game_tick(&g, none);
            if (g.pipe_scene == 0) { rise_f = f + 1; break; }
        }
        int rise_ok = (rise_f == 96 && fabsf(g.p.y - 160.0f) < 0.01f && g.p.on_ground == 1 && g.p.behind_bg == 0);
        /* walk/jump up the flagpole staircase and finish the ending: next area is 2-3 */
        int jump_hold = 0, stall = 0, flag_f = -1, finish_f = -1, play_f = -1;
        float lastx = g.p.x;
        for (int f = 0; f < 1600; f++) {
            GameInput ai = none;
            if (g.world == 2 && g.level == 2) {
                if (g.mode == GM_PLAY) {
                    ai.right = true;
                    if (jump_hold > 0) { ai.a = true; jump_hold--; }
                    else if (g.p.on_ground && stall > 6) { jump_hold = 22; ai.a = true; stall = 0; }
                    if (fabsf(g.p.x - lastx) < 0.05f) stall++; else stall = 0;
                    lastx = g.p.x;
                }
            } else {
                if (finish_f < 0) finish_f = f;
                if (g.mode == GM_PLAY) { play_f = f; break; }
            }
            game_tick(&g, ai);
            if (flag_f < 0 && g.flag_phase > 0) flag_f = f;
        }
        int next_ok = (flag_f > 0 && finish_f > flag_f && g.world == 2 && g.level == 3 &&
                       g.lvl && g.lvl->grid_off == LEVELS[6].grid_off && play_f > finish_f);
        int next_w = g.world, next_l = g.level;
        /* not on the floor (swimming at Y = 90): the pipe side blocks, no pipe entry */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 2832.0f;
        water_place(&g, 3014.0f, 90, 1);
        for (int f = 0; f < 30; f++) game_tick(&g, r);
        int block_ok = (g.pipe_scene == 0 && g.p.behind_bg == 0 && g.p.x <= 3014.01f);
        /* on the floor but facing left: no entry either */
        memset(&g, 0, sizeof(g)); water_fresh(&g);
        g.cam_x = 2832.0f;
        water_place(&g, 3013.0f, 112, 0);
        g.p.facing = -1;
        for (int f = 0; f < 10; f++) game_tick(&g, none);
        int face_ok = (g.pipe_scene == 0 && g.p.behind_bg == 0);
        int ok = trig_ok && end_rel == 52 && stop_x_ok && end_ok && rise_ok && next_ok && block_ok && face_ok;
        printf("TEST water pipe 2-2 -> ending -> 2-3: trig=%d(%d) end_dt=%d stop=%d end=%d rise=%d flag=%d next=%d block=%d face=%d -> %d-%d ok=%d\n",
               trig_ok, trig, end_rel, stop_x_ok, end_ok, rise_ok, flag_f, next_ok, block_ok, face_ok, next_w, next_l, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 7-2: same water area data as 2-2 (three whirlpools, three frenzy objects, 6 normal
     *      + 7 hard-mode bloobers = 13 because world 7 sets SecondaryHardMode; the normal page-4
     *      record x=1136/y=128 is skipped by the original stream order behind the hard record
     *      x=1232, as in 2-2), water music; the water pipe ending leads to World 7-3. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); game_init(&g);
        game_start(&g, 1, 7, 2); step(&g, none, 125);
        /* exact original spawn positions (data x,data y) from E_WaterArea2, FCEUX check; the
         * seven hard-mode ones (400/112, 832/112, 1232/96, 1440/176, 2400/128, 2768/176,
         * 2864/176) are only present because world 7 sets SecondaryHardMode (tested below). */
        static const int B72[13][2] = {
            {352, 176}, {400, 112}, {736, 144}, {832, 112}, {880, 160}, {1232, 96},
            {1328, 128}, {1440, 176}, {1504, 48}, {1680, 176}, {2400, 128}, {2768, 176},
            {2864, 176}
        };
        int nbloob = 0, badpos = 0, used[13] = {0};
        for (int i = 0; i < g.nspawns; i++) {
            if (g.spawns[i].type != EN_BLOOBER) continue;
            nbloob++;
            int sx = (int)g.spawns[i].xlo | ((int)g.spawns[i].xhi << 8);
            int found = -1;
            for (int k = 0; k < 13; k++)
                if (!used[k] && B72[k][0] == sx && B72[k][1] == (int)g.spawns[i].y) { found = k; break; }
            if (found < 0) badpos++; else used[found] = 1;
        }
        int data_ok = (g.lvl && g.lvl->area_type == 0 && g.lvl->grid_off == LEVELS[25].grid_off &&
                       g.nwhirl == 3 && g.whirlpools[0].len == 96 && g.whirlpools[1].len == 160 &&
                       g.whirlpools[2].len == 128 && g.nfrenzy == 3 && g.nspawns == 13 &&
                       nbloob == 13 && badpos == 0 &&
                       game_music_track(&g) == MUSIC_WATER && g.p.pstate == 1 && g.p.v_force_down == 40);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 2832.0f;
        water_place(&g, 3011.0f, 112, 0);
        GameInput r = none; r.right = true;
        int trig = -1, end_rel = -1;
        for (int f = 0; f < 200; f++) {
            game_tick(&g, r);
            if (trig < 0 && g.pipe_scene == 11) trig = f;
            if (trig >= 0 && g.lvl && g.lvl->grid_off == LEVELS[0].grid_off) { end_rel = f - trig; break; }
        }
        int end_ok = (trig >= 0 && end_rel == 52 && g.world == 7 && g.level == 2);
        /* walk to the flagpole (teleported to the staircase top) and finish: next is 7-3 */
        for (int f = 0; f < 120 && g.pipe_scene == 8; f++) game_tick(&g, none);
        g.cam_x = 2750.0f;
        g.p.x = g.flag_x - 24.0f; g.p.y = 192.0f; g.p.on_ground = 1; g.p.state = 0; g.p.pstate = 0; g.p.vx = 0; g.p.vy = 0;
        int flag_ok = 0, play_ok = 0, w72_hold = 0;
        for (int f = 0; f < 1500; f++) {
            GameInput w72_ai = flag_walk_jump(&g, &w72_hold);
            game_tick(&g, w72_ai);
            if (g.flag_phase > 0) flag_ok = 1;
            if (g.world == 7 && g.level == 3 && g.mode == GM_PLAY) { play_ok = 1; break; }
        }
        int next_ok = (flag_ok && play_ok && g.lvl && g.lvl->grid_off == LEVELS[26].grid_off && g.lvl->area_type == 1);
        int ok = data_ok && end_ok && next_ok;
        printf("TEST 7-2 water -> ending -> 7-3: data=%d(nbloob=%d badpos=%d) end=%d(dt=%d) next=%d now=%d-%d ok=%d\n",
               data_ok, nbloob, badpos, end_ok, end_rel, next_ok, g.world, g.level, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- flying Cheep Cheep (2-3/7-3/8-4, $14 frenzy): InitFlyingCheepCheep + MoveFlyingCheepCheep.
     *      The vertical trajectory is frame-for-frame the original FCEUX trace (spawn below the
     *      screen at Y_Position $f8 with Y_Speed -5; after 1 tick Y=243, Y_MoveForce=$1d,
     *      YMF_Dummy=0; after 40 ticks Y=91, Y_Speed=-3, Y_MoveForce=$28, YMF_Dummy=$4c; apex
     *      Y=17 on frames 87..96; at tick 186 Y_HighPos=2 / Y_Position=2, gone on tick 187).
     *      Horizontal speed is 4.4 fixed point (16 = 1.0 px/frame; 5 = 5/16; $f2 = -0.875). ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        int start_ok = (g.mode == GM_PLAY && g.lvl && g.lvl->grid_off == LEVELS[6].grid_off &&
                        g.cam_x == 0.0f && g.frenzy_buf == 0 && !g.enemies[0].active);
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 118.0f; e->fly_xs = 0x10; e->dir = 1; e->vx = 1.0f;
        e->y_high = 1; e->y_pos = 0xf8; e->y_speed = -5; e->y_force = 0; e->y_dummy = 0; e->y = 248.0f;
        e->state = 0;
        game_tick(&g, none);
        int t1 = (e->active && e->y == 243.0f && e->y_pos == 243 && e->y_high == 1 &&
                  e->y_speed == -5 && e->y_force == 0x1d && e->y_dummy == 0 && fabsf(e->x - 119.0f) < 0.001f);
        step(&g, none, 39); /* tick 40 */
        int t40 = (e->active && e->y == 91.0f && e->y_speed == -3 && e->y_force == 0x28 &&
                   e->y_dummy == 0x4c && fabsf(e->x - 158.0f) < 0.001f);
        int apex_first = -1, apex_last = -1, min_y = 999, t186 = 0;
        for (int f = 41; f <= 186; f++) {
            game_tick(&g, none);
            int Y = (int)e->y;
            if (Y < min_y) min_y = Y;
            if (Y == 17) { if (apex_first < 0) apex_first = f; apex_last = f; }
            if (f == 186)
                t186 = (e->active && Y == 258 && e->y_high == 2 && e->y_pos == 2 && e->y_speed == 5 &&
                        e->y_force == 50 && e->y_dummy == 177 && fabsf(e->x - 304.0f) < 0.001f);
        }
        game_tick(&g, none);
        int gone = !e->active;
        /* 4.4 fixed point horizontal movement: 5/16 px per frame and negative -14/16 */
        Enemy *e2 = &g.enemies[1];
        e2->active = true; e2->type = EN_FLY_CHEEP; e2->w = 16; e2->h = 24; e2->pal = 2;
        e2->x = 100.0f; e2->fly_xs = 0x05; e2->dir = 1;
        e2->y_high = 1; e2->y_pos = 120; e2->y_speed = 0; e2->y_force = 0; e2->y_dummy = 0; e2->y = 120.0f;
        step(&g, none, 16);
        int fx5 = fabsf(e2->x - 105.0f) < 0.001f;
        e2->fly_xs = 0xf2; e2->dir = -1; /* -14/16 = -0.875 px/frame */
        step(&g, none, 8);
        int fxn = fabsf(e2->x - 98.0f) < 0.001f;
        /* OffscreenBoundsCheck skips FlyingCheepCheep: a fish far offscreen keeps its arc */
        e2->active = false;
        Enemy *e3 = &g.enemies[2];
        e3->active = true; e3->type = EN_FLY_CHEEP; e3->w = 16; e3->h = 24; e3->x = -600.0f;
        e3->fly_xs = 0x10; e3->dir = 1; e3->y_high = 1; e3->y_pos = 100; e3->y = 100.0f;
        e3->y_speed = -3; e3->y_force = 0; e3->y_dummy = 0;
        game_tick(&g, none);
        int far_ok = (e3->active && fabsf(e3->x + 599.0f) < 0.001f && e3->y == 97.0f && e3->y_speed == -3);
        int ok = start_ok && t1 && t40 && apex_first == 87 && apex_last == 96 && min_y == 17 && t186 && gone &&
                 fx5 && fxn && far_ok;
        printf("TEST fly cheep arc: t1=%d t40=%d apex=%d..%d(min=%d) t186=%d gone=%d fx=%d/%d far=%d ok=%d\n",
               t1, t40, apex_first, apex_last, min_y, t186, gone, fx5, fxn, far_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 2-3 flying cheep frenzy: AreaFrenzy objects at col 26 (trigger_x 64) and col 137
     *      (1840), stop at col 197 (2800); the buffer becomes 20 at camera 64 and a fish spawns
     *      below the screen (Y 248, Y_Speed -5, pal 2) with FrenzyEnemyTimer reloaded from
     *      FlyCCTimerData; X = Player_X_Position +/- FlyCCXPositionData and X_Speed from
     *      FlyCCXSpeedData.  The next fish waits for the timer; forcing it to 0 spawns into the
     *      first free slot; with slots 0..2 full nothing spawns (timer still reloads); freeing
     *      slot 0 spawns there; the stop object clears the buffer; 7-3 (SecondaryHardMode)
     *      allows a fourth fish in slot 3. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        static const uint8_t XPOS[16] = { 0x80, 0x30, 0x40, 0x80, 0x30, 0x50, 0x50, 0x70,
                                          0x20, 0x40, 0x80, 0xa0, 0x70, 0x40, 0x90, 0x68 };
        static const uint8_t XSPD[12] = { 0x0e, 0x05, 0x06, 0x0e, 0x1c, 0x20, 0x10, 0x0c,
                                          0x1e, 0x22, 0x18, 0x14 };
        int trig_ok = (g.nfrenzy == 3 && g.frenzy_trig[0].kind == 20 &&
                       fabsf(g.frenzy_trig[0].trigger_x - 64.0f) < 0.01f &&
                       g.frenzy_trig[1].kind == 20 && fabsf(g.frenzy_trig[1].trigger_x - 1840.0f) < 0.01f &&
                       g.frenzy_trig[2].kind == 0 && fabsf(g.frenzy_trig[2].trigger_x - 2800.0f) < 0.01f &&
                       g.frenzy_buf == 0);
        /* stand on the first bridge (x = 150, feet 208) so the player stays on screen as in
         * the FCEUX probe (camera left 65, player screen X 115); camera 64 is the trigger */
        g.p.x = 150.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        g.cam_x = 63.5f; game_tick(&g, none);
        int early_ok = (g.frenzy_buf == 0 && !g.enemies[0].active && g.frenzy_trig[0].done == 0);
        g.cam_x = 64.0f;
        int ppx0 = (int)floorf(g.p.x) - 2; /* original Player_X_Position (world) = 148 */
        float pvx0 = g.p.vx;
        game_tick(&g, none);
        Enemy *e = &g.enemies[0];
        int tmr = g.frenzy_timer;
        int tmr_ok = (tmr == 0x10 || tmr == 0x60 || tmr == 0x20 || tmr == 0x48);
        int spawn_ok = (g.frenzy_buf == 20 && g.frenzy_trig[0].done == 1 && e->active &&
                        e->type == EN_FLY_CHEEP && e->w == 16 && e->h == 24 && e->pal == 2 && e->state == 0 &&
                        e->y == 248.0f && e->y_pos == 0xf8 && e->y_high == 1 && e->y_speed == -5 &&
                        e->y_force == 0 && e->y_dummy == 0 && tmr_ok && pvx0 == 0.0f);
        /* seed / speed / position consistency for the standing player: the fish spawns at
         * Player_X_Position +/- FlyCCXPositionData and X_Speed = +/-FlyCCXSpeedData[seed] */
        int pat_ok = 0;
        for (int seed = 0; seed < 4 && !pat_ok; seed++) {
            for (int pi = 0; pi < 16; pi++) {
                if (tmr == 0x10 && pi != seed) continue; /* tsel == 0 keeps $00 = seed */
                int neg = (pi & 2) != 0;
                int sp = neg ? ((256 - XSPD[seed]) & 0xff) : XSPD[seed];
                float ex = (float)(ppx0 + (neg ? XPOS[pi] : -XPOS[pi]));
                if (fabsf(e->x - ex) < 0.01f && e->fly_xs == sp && e->dir == (neg ? -1 : 1)) { pat_ok = 1; break; }
            }
        }
        float x0 = e->x, vx0 = e->vx;
        game_tick(&g, none);
        int move_ok = (e->y == 243.0f && e->y_force == 0x1d && e->y_speed == -5 &&
                       fabsf(e->x - (x0 + vx0)) < 0.001f);
        /* timer expired: the next fish appears in slot 1 */
        g.frenzy_timer = 0; game_tick(&g, none);
        int two_ok = (g.enemies[0].active && g.enemies[1].active && g.enemies[1].type == EN_FLY_CHEEP &&
                      g.enemies[1].y == 248.0f && g.frenzy_timer != 0);
        /* third fish fills slot 2; then slots 0..2 are full: timer still reloads, no spawn */
        g.frenzy_timer = 0; game_tick(&g, none);
        int three_ok = (g.enemies[2].active && g.enemies[2].type == EN_FLY_CHEEP && !g.enemies[3].active);
        g.frenzy_timer = 0; game_tick(&g, none);
        int full_ok = (g.enemies[0].active && g.enemies[1].active && g.enemies[2].active &&
                       !g.enemies[3].active && g.frenzy_timer != 0);
        /* freeing slot 0 lets the next fish spawn there */
        g.enemies[0].active = false;
        g.frenzy_timer = 0; game_tick(&g, none);
        int respawn_ok = (g.enemies[0].active && g.enemies[0].type == EN_FLY_CHEEP && g.enemies[0].y == 248.0f);
        /* the stop object at col 197 (camera 2800) clears the frenzy buffer */
        g.cam_x = 2800.0f; game_tick(&g, none);
        int stop_ok = (g.frenzy_buf == 0 && g.frenzy_trig[2].done == 1);
        memset(g.enemies, 0, sizeof(g.enemies));
        g.frenzy_timer = 0; game_tick(&g, none);
        int stopped_ok = (!g.enemies[0].active && !g.enemies[1].active);
        /* moving player: the speed index base is 4 for a slow rightward walk (|vx| < $19) and
         * 8 for a run or any leftward speed; the fish always moves right (MovingDir 1) and its
         * position offset uses the same speed index as table index / sign seed */
        int movepat_ok = 1;
        for (int c = 0; c < 3; c++) {
            Game m; memset(&m, 0, sizeof(m)); start_world(&m, 2, 3);
            m.p.x = 150.0f; m.p.y = 100.0f; m.p.on_ground = 0; m.p.vy = -1.0f;
            m.p.vx = (c == 0) ? 1.0f : (c == 1 ? 2.0f : -1.0f);
            m.cam_x = 64.0f;
            game_tick(&m, none);
            Enemy *f = &m.enemies[0];
            float pv = m.p.vx;
            int add = (pv < 0.0f || pv >= 25.0f / 16.0f - 0.001f) ? 8 : 4;
            int ppx = (int)floorf(m.p.x) - 2;
            int hit = 0;
            for (int seed = 0; seed < 4; seed++) {
                int sidx = add + seed;
                int neg = (sidx & 2) != 0;
                float ex = (float)(ppx + (neg ? XPOS[sidx] : -XPOS[sidx]));
                if (f->active && f->type == EN_FLY_CHEEP && f->fly_xs == XSPD[sidx] && f->dir == 1 &&
                    fabsf(f->x - ex) < 0.01f && f->y == 248.0f) hit = 1;
            }
            if (!hit) movepat_ok = 0;
        }
        /* 7-3: SecondaryHardMode allows a fourth fish in slot 3 */
        Game h; memset(&h, 0, sizeof(h)); start_world(&h, 7, 3);
        int d73 = (h.nfrenzy == 3 && h.frenzy_trig[0].kind == 20 &&
                   fabsf(h.frenzy_trig[0].trigger_x - 64.0f) < 0.01f &&
                   h.lvl && h.lvl->grid_off == LEVELS[26].grid_off);
        h.cam_x = 64.0f; game_tick(&h, none);
        for (int k = 0; k < 3; k++) { h.frenzy_timer = 0; game_tick(&h, none); }
        int hard4_ok = (h.enemies[0].active && h.enemies[1].active && h.enemies[2].active &&
                        h.enemies[3].active && h.enemies[3].type == EN_FLY_CHEEP && !h.enemies[4].active);
        h.frenzy_timer = 0; game_tick(&h, none);
        int hardfull_ok = (h.enemies[3].active && !h.enemies[4].active && !h.enemies[5].active &&
                           h.frenzy_timer != 0);
        int ok = trig_ok && early_ok && spawn_ok && pat_ok && move_ok && two_ok && three_ok && full_ok &&
                 respawn_ok && stop_ok && stopped_ok && movepat_ok && d73 && hard4_ok && hardfull_ok;
        printf("TEST fly cheep frenzy: trig=%d early=%d spawn=%d pat=%d move=%d two=%d three=%d full=%d "
               "respawn=%d stop=%d stopped=%d movepat=%d 73=%d hard4=%d hardfull=%d ok=%d\n",
               trig_ok, early_ok, spawn_ok, pat_ok, move_ok, two_ok, three_ok, full_ok, respawn_ok,
               stop_ok, stopped_ok, movepat_ok, d73, hard4_ok, hardfull_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- flying cheep contact on land: falling on top stomps it (EnemyStomped -> EnemyStompedPts:
     *      200 points through SetupFloateyNumber, not in the stomp chain, Sfx_EnemyStomp, state
     *      $20, Y_Position -= 2, Y_Speed/Y_MoveForce = 0, X_Speed = 0, bounce; it then falls
     *      straight down with MoveJ_EnemyVertically, force $1c / max 3, no horizontal movement);
     *      standing in its way hurts (small dies, big shrinks); a fireball or the star knocks it
     *      out (SetStun: Y_Speed = -3, Y_Position -= 2, state $22, 200 points); the fireball
     *      uses the SmallBBox $09 like the player contact. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 42.0f; e->y_high = 1; e->y_pos = 160; e->y = 160.0f; e->fly_xs = 0; e->dir = 1; e->state = 0;
        g.p.x = 45.0f; g.p.y = 150.0f; g.p.vx = 0.0f; g.p.vy = 2.0f; g.p.on_ground = 0; g.p.power = 0; g.p.jump_hold = 0;
        int stomp_f = -1;
        float bounce_vy = 0.0f;
        for (int f = 0; f < 20; f++) {
            game_tick(&g, none);
            if (e->state == 2) { stomp_f = f; bounce_vy = g.p.vy; break; }
        }
        int pop_ok = 0;
        for (int i = 0; i < MAX_POPUPS; i++) {
            Popup *q = &g.popups[i];
            if (q->active && q->kind == 5 && q->value == 2 && q->timer == 47) pop_ok = 1;
        }
        int stomp_ok = (stomp_f >= 0 && e->active && e->upside == 1 && e->fly_xs == 0 && e->y_high == 1 &&
                        e->y_pos == 158 && e->y == 158.0f && e->y_speed == 0 && e->y_force == 0 && pop_ok &&
                        bounce_vy < -4.0f && g.stat_enemies_killed == 1 && !g.p.dead && g.mode == GM_PLAY &&
                        g.last_sfx == SND_STOMP);
        /* the 200 points pay out five frames after SetupFloateyNumber; the fish falls straight */
        float fx = e->x;
        int score0 = g.score[0];
        step(&g, none, 8);
        int score_ok = (g.score[0] == score0 + 200);
        int y8 = (int)e->y;
        step(&g, none, 20);
        int fall_ok = (e->active && e->y > (float)y8 && fabsf(e->x - fx) < 0.001f && e->state == 2 && e->upside == 1);
        int gone_f = -1;
        for (int f = 0; f < 120; f++) { game_tick(&g, none); if (!e->active) { gone_f = f; break; } }
        int fall_gone = (gone_f > 0);
        /* side contact while standing: small Mario dies */
        memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 45.0f; e->y_high = 1; e->y_pos = 180; e->y = 180.0f; e->fly_xs = 0; e->dir = 1; e->state = 0;
        g.p.x = 45.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.power = 0;
        game_tick(&g, none);
        int dead_ok = (g.mode == GM_DEAD && g.p.dead == 1 && e->state == 0 && e->active);
        /* big Mario shrinks and gets the invulnerability period instead */
        memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 45.0f; e->y_high = 1; e->y_pos = 180; e->y = 180.0f; e->fly_xs = 0; e->dir = 1; e->state = 0;
        g.p.power = 1; g.p.x = 45.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        game_tick(&g, none);
        int shrink_ok = (g.mode == GM_PLAY && g.p.power == 0 && g.p.state == 1 && g.p.invuln > 0 && !g.p.dead &&
                         e->state == 0 && e->active);
        /* fireball: SmallBBox hit -> ShellOrBlockDefeat (state $22, Y_Speed -3, 200 points, smack) */
        memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 150.0f; e->y_high = 1; e->y_pos = 150; e->y = 150.0f; e->fly_xs = 0; e->dir = 1; e->state = 0;
        e->y_speed = -5; e->y_force = 0; e->y_dummy = 0;
        g.p.power = 2; g.p.x = 40.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        Fireball *fb = &g.fireballs[0];
        fb->active = true; fb->x = 152.0f; fb->y = 162.0f; fb->vx = 0.0f; fb->vy = 0.0f; fb->timer = 50;
        fb->bounces = 0; fb->explode = 0;
        game_tick(&g, none);
        int fire_ok = (g.mode == GM_PLAY && !g.p.dead && e->active && e->state == 2 && e->upside == 1 &&
                       e->y_pos == 143 && e->y_speed == -3 && g.score[0] >= 200 && g.fireballs[0].explode > 0);
        /* star Mario: ShellOrBlockDefeat without hurting the player */
        memset(&g, 0, sizeof(g)); start_world(&g, 2, 3);
        e = &g.enemies[0];
        e->active = true; e->type = EN_FLY_CHEEP; e->w = 16; e->h = 24; e->pal = 2;
        e->x = 45.0f; e->y_high = 1; e->y_pos = 180; e->y = 180.0f; e->fly_xs = 0; e->dir = 1; e->state = 0;
        g.p.x = 45.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.power = 0;
        g.p.star_timer = 100;
        game_tick(&g, none);
        int star_ok = (g.mode == GM_PLAY && !g.p.dead && e->active && e->state == 2 && e->upside == 1 &&
                       e->y_pos == 178 && e->y_speed == -3 && g.score[0] >= 200 && g.p.star_timer > 0);
        int ok = stomp_ok && score_ok && fall_ok && fall_gone && dead_ok && shrink_ok && fire_ok && star_ok;
        printf("TEST fly cheep contact: stomp=%d(f=%d pop=%d vy=%.1f) score=%d fall=%d gone=%d(%d) dead=%d shrink=%d "
               "fire=%d star=%d ok=%d\n",
               stomp_ok, stomp_f, pop_ok, bounce_vy, score_ok, fall_ok, fall_gone, gone_f, dead_ok, shrink_ok,
               fire_ok, star_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Lakitu + Spiny data and spawn (4-1, 6-1, 8-2): the stream records of Lakitu ($11)
     *      are at x = 480/1792/3088 in 4-1, 512/1792 in 6-1 and 336 in 8-2, each followed by a
     *      Stop_Frenzy area object (col 222 -> camera 3200, col 184 -> 2592, col 62 -> 640).
     *      In 8-2 the first Lakitu spawns when ScreenRight + 48 reaches x = 336: it appears at
     *      (336, 40), MovingDir left, X_Speed 0, state 0 (InitLakitu); on the same tick the
     *      movement loop gives it X_Speed $fb (distance 193 px from the standing player at
     *      159: base $15 - 16 -> 5/16 px/frame to the left) and arms EnemyFrenzyBuffer = $12;
     *      LakituAndSpinyHandler then runs at once (FrenzyEnemyTimer was 0), loads $80 and
     *      drops the first Spiny egg (state 5) at (floor(Lakitu X), Lakitu Y - 8 = 32) with
     *      Y_Speed -3, X_Speed 0 and MovingDir right. ---- */
    {
        static const int LW[3] = { 4, 6, 8 }, LL[3] = { 1, 1, 2 }, NL[3] = { 3, 2, 1 };
        static const int LX[3][3] = { { 480, 1792, 3088 }, { 512, 1792, 0 }, { 336, 0, 0 } };
        static const float STOPX[3] = { 3200.0f, 2592.0f, 640.0f };
        int data_ok = 1, trg_ok = 1;
        for (int k = 0; k < 3; k++) {
            Game d; memset(&d, 0, sizeof(d)); game_init(&d); game_start(&d, 1, LW[k], LL[k]); step(&d, none, 125);
            int nl = 0, okx = 1;
            for (int i = 0; i < d.nspawns; i++) if (d.spawns[i].type == EN_LAKITU) {
                if (nl >= 3) { okx = 0; break; }
                int sx = (int)d.spawns[i].xlo | ((int)d.spawns[i].xhi << 8);
                if (sx != LX[k][nl]) okx = 0;
                nl++;
            }
            int tsel = -1;
            for (int i = 0; i < d.nfrenzy; i++) if (d.frenzy_trig[i].kind == 0) { tsel = i; break; }
            if (nl != NL[k] || !okx || tsel < 0 || fabsf(d.frenzy_trig[tsel].trigger_x - STOPX[k]) > 0.01f) data_ok = 0;
            if (!d.lvl || d.lvl->area_type != 1) trg_ok = 0;
        }
        Game g; memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 8, 2); step(&g, none, 125);
        memset(g.enemies, 0, sizeof(g.enemies)); /* keep the enemy stream (Lakitus) */
        g.p.power = 0; g.p.x = 145.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        g.cam_x = 33.0f; g.tick = 0;
        game_tick(&g, none);
        Enemy *lk = NULL; int lslot = -1;
        for (int i = 0; i < 5; i++) if (g.enemies[i].active && g.enemies[i].type == EN_LAKITU) { lk = &g.enemies[i]; lslot = i; break; }
        int sp_ok = (lk != NULL && lk->pal == 1 && lk->w == 16 && lk->h == 24 && fabsf(lk->y - 40.0f) < 0.01f &&
                     lk->state == 0 && lk->fly_xs == 0xfb && fabsf(lk->vx + 5.0f / 16.0f) < 0.001f &&
                     lk->dir == -1 && lk->y_speed == 0 && fabsf(lk->x - (336.0f - 5.0f / 16.0f)) < 0.001f);
        Enemy *eg = NULL; int eslot = -1;
        for (int i = 0; i < 5; i++) if (g.enemies[i].active && g.enemies[i].type == EN_SPINY) { eg = &g.enemies[i]; eslot = i; break; }
        int egg_ok = (eg != NULL && eslot < 5 && eg->state == 5 && eg->pal == 2 && eg->w == 16 && eg->h == 24 &&
                      fabsf(eg->x - 335.0f) < 0.01f && eg->y == 32.0f && eg->y_pos == 32 && eg->y_high == 1 &&
                      eg->y_speed == -3 && eg->y_force == 0 && eg->y_dummy == 0 && eg->dir == 1 && eg->vx == 0.0f &&
                      eg->fly_xs == 0);
        int arm_ok = (g.frenzy_buf == 18 && g.frenzy_timer == 0x80 && g.lakitu_reappear == 0);
        /* the second stream Lakitu record in 4-1/6-1 would be killed while the buffer is set */
        Game k2; memset(&k2, 0, sizeof(k2)); start_world(&k2, 4, 1);
        k2.frenzy_buf = 18;
        EnemyDef ldef = { 0xC0, 0x07, 32, EN_LAKITU, 0 }; /* x = 1984 */
        int ne0 = 0; for (int i = 0; i < MAX_ENEMIES; i++) if (k2.enemies[i].active) ne0++;
        k2.spawns[k2.nspawns] = ldef; k2.spawn_done[k2.nspawns] = 0; k2.nspawns++;
        k2.cam_x = 1600.0f; k2.p.x = 1712.0f; k2.p.y = 192.0f; k2.p.on_ground = 1;
        game_tick(&k2, none); /* cam_r = 1600 + 304 = 1904 < 1984: not yet */
        k2.cam_x = 1690.0f; game_tick(&k2, none); /* cam_r = 1994 >= 1984: InitLakitu -> KillLakitu */
        int kill_ok = 1;
        for (int i = 0; i < MAX_ENEMIES; i++) if (k2.enemies[i].active && k2.enemies[i].type == EN_LAKITU) kill_ok = 0;
        int ok = data_ok && trg_ok && sp_ok && egg_ok && arm_ok && kill_ok;
        printf("TEST Lakitu data/spawn: data=%d trg=%d spawn=%d(slot=%d) egg=%d(slot=%d) arm=%d kill=%d ne0=%d ok=%d\n",
               data_ok, trg_ok, sp_ok, lslot, egg_ok, eslot, arm_ok, kill_ok, ne0, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Spiny egg -> Spiny: CreateSpiny starts the egg at Y_Speed -3 with gravity force $20
     *      and max 3 (same ImposeGravity as the flying cheep, YMF_Dummy 0 on a fresh slot).
     *      Over the hill block of 8-2 (top y = 176) the egg peaks above the screen and falls:
     *      after 84 ticks Y = 143, Y_Speed 3; on tick 87 the bottom-middle probe (X + 8,
     *      Y + 24) finds the block, Y snaps to (Y & $f0) | 8 = 152, state becomes 0 and the
     *      Spiny walks toward the player at 0.5 px/frame (FrameCounter & 7 != 0); walking
     *      left off the hill it drops onto the lower block (Y = 168) and reorients again.
     *      With FrameCounter & 7 == 0 on the landing frame the Spiny keeps MovingDir right. */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        g.p.power = 0; g.p.x = 152.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 5;
        e->x = 295.0f; e->y = 32.0f; e->y_pos = 32; e->y_high = 1; e->y_speed = -3; e->y_force = 0; e->y_dummy = 0;
        e->dir = 1; e->vx = 0.0f; e->vy = 0.0f; e->fly_xs = 0;
        g.tick = 0;
        int y84_ok = 0, land_ok = 0, land_f = -1;
        for (int f = 1; f <= 90; f++) {
            game_tick(&g, none);
            if (f == 84) y84_ok = (e->active && e->state == 5 && e->y == 143.0f && e->y_speed == 3);
            if (e->state == 0 && land_f < 0) {
                land_f = f;
                land_ok = (f == 87 && e->y == 152.0f && e->y_pos == 152 && e->y_high == 1 && e->y_speed == 0 &&
                           e->on_ground == 1 && e->dir == -1 && fabsf(e->vx + 0.5f) < 0.001f && e->fly_xs == 0xf8);
            }
        }
        int walk_ok = (land_f == 87 && e->state == 0 && fabsf(e->x - (295.0f - 1.5f)) < 0.01f && e->y == 152.0f);
        /* continue left: walks off the hill (cols 18..20 top 176) and lands on row 10 (y = 168) */
        int fell_ok = 0;
        for (int f = 0; f < 80; f++) {
            game_tick(&g, none);
            if (e->on_ground && e->y == 168.0f && e->x < 280.0f) { fell_ok = 1; break; }
        }
        /* landing with FrameCounter & 7 == 0 keeps the default MovingDir right */
        Game h; memset(&h, 0, sizeof(h)); start_world(&h, 8, 2);
        h.p.power = 0; h.p.x = 152.0f; h.p.y = 192.0f; h.p.vx = 0.0f; h.p.vy = 0.0f; h.p.on_ground = 1;
        Enemy *e2 = &h.enemies[0];
        e2->active = true; e2->type = EN_SPINY; e2->w = 16; e2->h = 24; e2->pal = 2; e2->state = 5;
        e2->x = 295.0f; e2->y = 32.0f; e2->y_pos = 32; e2->y_high = 1; e2->y_speed = -3; e2->y_force = 0; e2->y_dummy = 0;
        e2->dir = 1; e2->vx = 0.0f; e2->vy = 0.0f; e2->fly_xs = 0;
        h.tick = 1; /* tick 88 at landing: 88 & 7 == 0 -> skip facing the player */
        int land2_f = -1, right_ok = 0;
        for (int f = 1; f <= 92; f++) {
            game_tick(&h, none);
            if (e2->state == 0 && land2_f < 0) {
                land2_f = f;
                right_ok = (f == 87 && e2->dir == 1 && fabsf(e2->vx - 0.5f) < 0.001f && e2->fly_xs == 0x08);
            }
        }
        /* egg dropped into a pit: falls past Y_HighPos 2 and is erased */
        Game p2; memset(&p2, 0, sizeof(p2)); start_world(&p2, 8, 2);
        p2.p.power = 0; p2.p.x = 152.0f; p2.p.y = 192.0f; p2.p.on_ground = 1;
        Enemy *e3 = &p2.enemies[0];
        e3->active = true; e3->type = EN_SPINY; e3->w = 16; e3->h = 24; e3->pal = 2; e3->state = 5;
        e3->x = 244.0f; /* above the pit at col 15 */ e3->y = 32.0f; e3->y_pos = 32; e3->y_high = 1;
        e3->y_speed = -3; e3->y_force = 0; e3->y_dummy = 0; e3->dir = 1;
        int pit_f = -1;
        for (int f = 0; f < 140; f++) { game_tick(&p2, none); if (!e3->active) { pit_f = f; break; } }
        int ok = y84_ok && land_ok && walk_ok && fell_ok && land2_f == 87 && right_ok && pit_f > 90;
        printf("TEST Spiny egg: y84=%d land=%d(f=%d) walk=%d fell=%d right=%d(f=%d) pit=%d ok=%d\n",
               y84_ok, land_ok, land_f, walk_ok, fell_ok, right_ok, land2_f, pit_f, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Lakitu movement (MoveLakitu / PlayerLakituDiff) and the Stop_Frenzy retreat:
     *      with the player standing at original X = 159 and cam 58, a Lakitu at x = 336 moves
     *      left at X_Speed $fb (-5/16 px/frame = base $15 - (60/4 + 1)) and sets the Spiny
     *      buffer; after 40 ticks it is at 336 - 12.5 = 323.5.  When it closes in, the speed
     *      grows with the distance table, it crosses the player, keeps drifting right while
     *      decelerating once it is more than 60 px right of the player, turns around and keeps
     *      oscillating around the player.  The stop object at camera 640 sets state 1: it flies
     *      left at exactly 1 px/frame with X_Speed $f0, MovingDir left, and clears the buffer. */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        g.p.power = 1; g.p.x = 161.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        g.cam_x = 58.0f;
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_LAKITU; e->w = 16; e->h = 24; e->pal = 1; e->state = 0;
        e->x = 336.0f; e->y = 40.0f; e->fly_xs = 0; e->y_speed = 0; e->dir = -1; e->vx = 0.0f; e->vy = 0.0f;
        g.frenzy_timer = 100000; /* keep the Spiny handler quiet during the chase test */
        game_tick(&g, none);
        int m1 = (e->state == 0 && e->fly_xs == 0xfb && fabsf(e->vx + 5.0f / 16.0f) < 0.001f && e->dir == -1 &&
                  e->y_speed == 0 && fabsf(e->y - 40.0f) < 0.01f && g.frenzy_buf == 18);
        step(&g, none, 39);
        int m40 = (e->fly_xs == 0xfb && fabsf(e->x - 323.5f) < 0.01f);
        float min_x = 1e9f, max_x = -1e9f; int saw_right = 0, saw_brake = 0; float right_speed_prev = 0.0f;
        for (int f = 0; f < 760; f++) {
            game_tick(&g, none);
            if (e->x < min_x) min_x = e->x;
            if (e->dir > 0) {
                saw_right = 1;
                if (e->x > max_x) max_x = e->x;
                if (e->x > 220.0f && e->fly_xs > 0 && e->fly_xs < 0x10) saw_brake = 1; /* >60 px right: slowing */
                right_speed_prev = e->vx;
            }
        }
        (void)right_speed_prev;
        /* after 760 + 40 ticks the cloud has crossed the player and hunts around it */
        int chase_ok = (m1 && m40 && min_x < 130.0f && saw_right && max_x > 205.0f && saw_brake);
        /* Stop_Frenzy (8-2 col 62 -> camera 640): a fresh scene at camera 640 with the player
         * on screen (x = 752) and a Lakitu at x = 700: the trigger loop sets state 1 (EndFrenzy)
         * and clears the buffer, then update_lakitu flies it 1 px left in the same frame. */
        Game st; memset(&st, 0, sizeof(st)); start_world(&st, 8, 2);
        st.p.power = 0; st.p.x = 752.0f; st.p.y = 192.0f; st.p.vx = 0.0f; st.p.vy = 0.0f; st.p.on_ground = 1;
        st.cam_x = 640.0f; st.frenzy_buf = 18; st.frenzy_timer = 50;
        Enemy *se = &st.enemies[0];
        se->active = true; se->type = EN_LAKITU; se->w = 16; se->h = 24; se->pal = 1; se->state = 0;
        se->x = 700.0f; se->y = 40.0f; se->fly_xs = 0; se->y_speed = 0; se->dir = -1; se->vx = 0.0f; se->vy = 0.0f;
        game_tick(&st, none);
        int stop_ok = (se->state == 1 && st.frenzy_buf == 0 && st.frenzy_trig[0].done == 1);
        int ret1 = (se->active && fabsf(se->x - 699.0f) < 0.01f && se->vx == -1.0f && se->fly_xs == 0xf0 &&
                    se->dir == -1 && se->y_speed == 0 && se->y == 40.0f);
        step(&st, none, 20);
        int ret2 = (se->state == 1 && st.frenzy_buf == 0 && fabsf(se->x - 679.0f) < 0.01f && se->vx == -1.0f);
        int ok = chase_ok && stop_ok && ret1 && ret2;
        printf("TEST Lakitu chase/stop: m1=%d m40=%d minx=%.1f maxx=%.1f right=%d brake=%d stop=%d ret=%d/%d ok=%d\n",
               m1, m40, min_x, max_x, saw_right, saw_brake, stop_ok, ret1, ret2, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Lakitu stomp, defeat and reappearance: falling onto the cloud (TallBBox $03
     *      [X+2, X+14] x [Y+9, Y+21]) stomps it for 800 points (StompedEnemyPtsData[2] = 5,
     *      not in the stomp chain), Y_Position -= 2, state $20, Y_Speed/X_Speed 0, bounce;
     *      it falls straight down with force $3d max 3 and is erased below the screen.
     *      While the defeated cloud still occupies its slot the Spiny handler drops no egg and
     *      does not count reappear ticks; once it is gone every 128-frame timer expiry
     *      increments LakituReappearTimer (1..6) and at 7 a new Lakitu is created in the
     *      highest free slot 0..4 at ScreenRight + $20 (camera + 287), Y = $20 (32), state 0,
     *      and LakituReappearTimer is reset.  A fireball or the star knocks Lakitu out with
     *      200 points, Y_Speed -3 and state $22. ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        g.p.power = 0; g.p.x = 196.0f; g.p.y = 40.0f; g.p.vx = 0.0f; g.p.vy = 2.0f; g.p.on_ground = 0; g.p.jump_hold = 0;
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_LAKITU; e->w = 16; e->h = 24; e->pal = 1; e->state = 0;
        e->x = 200.0f; e->y = 40.0f; e->fly_xs = 0; e->y_speed = 0; e->dir = -1; e->vx = 0.0f; e->vy = 0.0f;
        g.frenzy_timer = 0x7f;
        int score0 = g.score[0];
        game_tick(&g, none);
        int pop_ok = 0;
        for (int i = 0; i < MAX_POPUPS; i++) {
            Popup *q = &g.popups[i];
            if (q->active && q->kind == 5 && q->value == 5 && q->timer == 47) pop_ok = 1;
        }
        float sx = e->x;
        int stomp_ok = (e->active && e->state == 2 && e->upside == 1 && e->fly_xs == 0 && e->y_speed == 0 &&
                        fabsf(e->y - 38.0f) < 0.01f && e->vy == 0.0f && e->vx == 0.0f && pop_ok &&
                        g.p.vy < -4.0f && !g.p.dead && g.mode == GM_PLAY && g.last_sfx == SND_STOMP &&
                        g.stat_enemies_killed == 1 && fabsf(sx - e->x) < 0.5f);
        step(&g, none, 8);
        int score_ok = (g.score[0] == score0 + 800);
        step(&g, none, 30);
        int fall_ok = (e->active && e->state == 2 && e->y > 45.0f && fabsf(e->x - sx) < 0.001f && e->vy > 0.0f && e->vy <= 3.0f);
        int gone_f = -1;
        for (int f = 0; f < 200; f++) { game_tick(&g, none); if (!e->active) { gone_f = f; break; } }
        /* defeated cloud present + buffer armed + timer 0: handler finds it, CreateSpiny returns
         * (state != 0): timer reloads, reappear counter stays 0 */
        memset(&g.enemies[0], 0, sizeof(g.enemies[0]));
        g.enemies[0].active = true; g.enemies[0].type = EN_LAKITU; g.enemies[0].state = 2; g.enemies[0].y = 150.0f;
        g.enemies[0].w = 16; g.enemies[0].h = 24; g.enemies[0].x = 150.0f;
        g.frenzy_buf = 18; g.frenzy_timer = 0; g.lakitu_reappear = 0;
        game_tick(&g, none);
        int def_ok = (g.lakitu_reappear == 0 && g.frenzy_timer == 0x80);
        memset(g.enemies, 0, sizeof(g.enemies));
        g.frenzy_buf = 18; g.frenzy_timer = 0; g.lakitu_reappear = 0;
        g.p.x = 160.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.power = 0;
        g.cam_x = 50.0f;
        int lr_ok = 1, appear_ok = 0;
        for (int k = 1; k <= 7; k++) {
            g.frenzy_timer = 0;
            float cam_before = g.cam_x;
            game_tick(&g, none);
            if (k < 7) {
                int has_lk = 0;
                for (int i = 0; i < 5; i++) if (g.enemies[i].active && g.enemies[i].type == EN_LAKITU) has_lk = 1;
                if (g.lakitu_reappear != k || has_lk || g.frenzy_timer != 0x80) lr_ok = 0;
            } else {
                Enemy *n = &g.enemies[4];
                appear_ok = (g.lakitu_reappear == 0 && n->active && n->type == EN_LAKITU && n->state == 0 &&
                             n->y == 32.0f && fabsf(n->x - (floorf(cam_before) + 287.0f)) < 0.01f &&
                             n->dir == -1 && n->vx == 0.0f && n->fly_xs == 0 && n->y_speed == 0 && n->pal == 1);
            }
        }
        /* star / fireball defeat: 200 points, state $22, Y -= 2, upward Y_Speed -3, then it only
         * falls straight down (no horizontal movement) */
        Game h; memset(&h, 0, sizeof(h)); start_world(&h, 8, 2);
        h.p.power = 2; h.p.x = 42.0f; h.p.y = 178.0f; h.p.vx = 0.0f; h.p.vy = 0.0f; h.p.on_ground = 1;
        Enemy *l2 = &h.enemies[0];
        l2->active = true; l2->type = EN_LAKITU; l2->w = 16; l2->h = 24; l2->pal = 1; l2->state = 0;
        l2->x = 150.0f; l2->y = 40.0f; l2->fly_xs = 0; l2->y_speed = 0; l2->dir = -1;
        h.frenzy_timer = 1000;
        Fireball *fb = &h.fireballs[0];
        fb->active = true; fb->x = 154.0f; fb->y = 52.0f; fb->vx = 0.0f; fb->vy = 0.0f; fb->timer = 50;
        fb->bounces = 0; fb->explode = 0;
        game_tick(&h, none);
        int fire_ok = (l2->state == 2 && l2->upside == 1 && fabsf(l2->y - 38.0f) < 0.01f && l2->vy == -3.0f &&
                       h.score[0] >= 200 && h.fireballs[0].explode > 0 && !h.p.dead);
        float fxx = l2->x;
        step(&h, none, 15);
        int fire_fall_ok = (l2->state == 2 && fabsf(l2->x - fxx) < 0.001f && l2->vy > -3.0f && l2->vy <= 3.0f);
        Game s; memset(&s, 0, sizeof(s)); start_world(&s, 8, 2);
        s.p.power = 0; s.p.x = 45.0f; s.p.y = 192.0f; s.p.vx = 0.0f; s.p.vy = 0.0f; s.p.on_ground = 1; s.p.star_timer = 100;
        Enemy *l3 = &s.enemies[0];
        l3->active = true; l3->type = EN_LAKITU; l3->w = 16; l3->h = 24; l3->pal = 1; l3->state = 0;
        l3->x = 45.0f; l3->y = 175.0f; l3->fly_xs = 0; l3->y_speed = 0; l3->dir = -1;
        s.frenzy_timer = 1000;
        game_tick(&s, none);
        int star_ok = (l3->state == 2 && l3->upside == 1 && l3->vy == -3.0f && s.score[0] >= 200 && !s.p.dead &&
                       s.mode == GM_PLAY && l3->active);
        int ok = stomp_ok && score_ok && fall_ok && gone_f > 0 && def_ok && lr_ok && appear_ok &&
                 fire_ok && fire_fall_ok && star_ok;
        printf("TEST Lakitu stomp/reappear: stomp=%d(pop=%d) score=%d fall=%d gone=%d def=%d lr=%d appear=%d "
               "fire=%d/%d star=%d ok=%d\n",
               stomp_ok, pop_ok, score_ok, fall_ok, gone_f, def_ok, lr_ok, appear_ok, fire_ok, fire_fall_ok,
               star_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Spiny contact: walking Spiny and its egg hurt on every touch (a falling player is
     *      not stomping it: EnemyStomped -> Spiny -> InjurePlayer); small Mario dies, Super Mario
     *      shrinks; star Mario knocks the Spiny out (200 points, state 2, upside, Y -= 2,
     *      Y_Speed -3, X_Speed 1.0 away); a fireball defeats it (SmallBBox $09 [X+3, X+13] x
     *      [Y+14, Y+20], 200 points, state 2, fireball explodes). ---- */
    {
        Game g; memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        Enemy *e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 0;
        e->x = 45.0f; e->y = 180.0f; e->dir = 1; e->vx = 0.5f; e->fly_xs = 0x08;
        g.p.power = 0; g.p.x = 45.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        game_tick(&g, none);
        int touch_dead = (g.mode == GM_DEAD && g.p.dead == 1 && e->active && e->state == 0);
        /* falling onto the Spiny hurts too (never a stomp) */
        memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 0;
        e->x = 45.0f; e->y = 180.0f; e->dir = 1; e->vx = 0.0f; e->fly_xs = 0x08;
        g.p.power = 0; g.p.x = 45.0f; g.p.y = 150.0f; g.p.vx = 0.0f; g.p.vy = 2.0f; g.p.on_ground = 0; g.p.jump_hold = 0;
        int stomp_try_dead = 0;
        for (int f = 0; f < 30 && !stomp_try_dead; f++) {
            game_tick(&g, none);
            if (g.mode == GM_DEAD && g.p.dead) stomp_try_dead = 1;
        }
        int fall_dead = (stomp_try_dead && e->active && e->state == 0);
        /* egg touch also hurts */
        memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 5;
        e->x = 45.0f; e->y = 180.0f; e->y_pos = 180; e->y_high = 1; e->y_speed = 0; e->y_force = 0; e->y_dummy = 0;
        e->dir = 1;
        g.p.power = 0; g.p.x = 45.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        game_tick(&g, none);
        int egg_dead = (g.mode == GM_DEAD && g.p.dead == 1 && e->active && e->state == 5);
        /* big Mario shrinks */
        memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 0;
        e->x = 45.0f; e->y = 180.0f; e->dir = 1; e->vx = 0.0f; e->fly_xs = 0x08;
        g.p.power = 1; g.p.x = 45.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        game_tick(&g, none);
        int shrink_ok = (g.mode == GM_PLAY && g.p.power == 0 && g.p.state == 1 && g.p.invuln > 0 && !g.p.dead &&
                         e->active && e->state == 0);
        /* star: 200 points, knocked out away from the player, no damage */
        memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 0;
        e->x = 45.0f; e->y = 180.0f; e->dir = 1; e->vx = 0.0f; e->fly_xs = 0x08;
        g.p.power = 0; g.p.x = 45.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1; g.p.star_timer = 100;
        game_tick(&g, none);
        int star_ok = (g.mode == GM_PLAY && !g.p.dead && e->active && e->state == 2 && e->upside == 1 &&
                       e->vy == -3.0f && fabsf(e->vx - 1.0f) < 0.001f && e->dir == 1 && e->y < 180.0f &&
                       g.score[0] >= 200);
        /* fireball: SmallBBox $09, 200 points, knocked out, fireball explodes */
        memset(&g, 0, sizeof(g)); start_world(&g, 8, 2);
        e = &g.enemies[0];
        e->active = true; e->type = EN_SPINY; e->w = 16; e->h = 24; e->pal = 2; e->state = 0;
        e->x = 150.0f; e->y = 150.0f; e->dir = 1; e->vx = 0.0f; e->fly_xs = 0x08;
        g.p.power = 2; g.p.x = 42.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        Fireball *fb = &g.fireballs[0];
        fb->active = true; fb->x = 152.0f; fb->y = 162.0f; fb->vx = 0.0f; fb->vy = 0.0f; fb->timer = 50;
        fb->bounces = 0; fb->explode = 0;
        game_tick(&g, none);
        int fire_ok = (g.mode == GM_PLAY && !g.p.dead && e->active && e->state == 2 && e->upside == 1 &&
                       e->vy == -3.0f && g.score[0] >= 200 && g.fireballs[0].explode > 0);
        int ok = touch_dead && fall_dead && egg_dead && shrink_ok && star_ok && fire_ok;
        printf("TEST Spiny contact: touch=%d falling=%d egg=%d shrink=%d star=%d fire=%d ok=%d\n",
               touch_dead, fall_dead, egg_dead, shrink_ok, star_ok, fire_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- 3-3 balance platforms ($24 InitBalPlatform 8879 / BalancePlatform 10667 /
     *      DrawEraseRope 10746) and drop platform ($29 InitDropPlatform 8900 / DropPlatform
     *      10952) ---- */
    {
        /* (a) spawn: drop platform at x=960, Y=96 (48 px, no rope); balance pair: first record
         *     passive at x=1296 Y=94, second record active at x=1408 Y=126 (both data Y - 2),
         *     48 px wide, rope columns ((X+8+16)&$fff0)>>3 = 164 (passive) and 178 (active).
         *     The active record is 104 px past the first screen's right+48 boundary, so it
         *     spawns one tick later once the camera reaches 1110; the drop platform at 960 is
         *     then 150 px behind the camera and gone (OffscreenBoundsCheck: -72). */
        Game t; memset(&t, 0, sizeof(t)); memset(&in, 0, sizeof(in));
        game_init(&t); game_start(&t, 1, 3, 3); step(&t, in, 125);
        filter_spawns(&t, EN_BALANCE_PLATFORM, EN_DROP_PLATFORM);
        hover_cam(&t, 1000.0f, 1050.0f); game_tick(&t, in);
        Platform *dp = plat_at(&t, 960.0f);
        Platform *pa = plat_at(&t, 1296.0f);
        int drop_spawn = dp && dp->mode == 6 && dp->kind == EN_DROP_PLATFORM && dp->x == 960.0f &&
                         dp->y == 96.0f && dp->ypos == 96 && dp->y_high == 1 && dp->w == 48 &&
                         dp->rope < 0 && dp->pair < 0;
        int dp_y = dp ? (int)dp->y : -1, dp_mode = dp ? dp->mode : -1, dp_w = dp ? dp->w : -1,
            dp_rope = dp ? dp->rope : -1;
        int pas_spawn = pa && pa->mode == 5 && !pa->is_active && pa->x == 1296.0f && pa->y == 94.0f &&
                        pa->ypos == 94 && pa->w == 48 && pa->rope >= 0 && t.ropes[pa->rope].col == 164;
        hover_cam(&t, 1110.0f, 1200.0f); game_tick(&t, in);
        Platform *aa = plat_at(&t, 1408.0f);
        int act_spawn = aa && aa->mode == 5 && aa->is_active && aa->x == 1408.0f && aa->y == 126.0f &&
                        aa->ypos == 126 && aa->w == 48 && aa->rope >= 0 && t.ropes[aa->rope].col == 178;
        int pair_ok = aa && pa && !plat_at(&t, 960.0f) &&
                      pa->pair == (int)(aa - t.platforms) && aa->pair == (int)(pa - t.platforms) &&
                      t.nropes == 2;
        int sp_ok = drop_spawn && pas_spawn && act_spawn && pair_ok;
        printf("TEST 3-3 platform spawn: drop=%d(y=%d mode=%d w=%d rope=%d) passive=%d(y=%.0f rope=%d) "
               "active=%d(y=%.0f rope=%d) pair=%d ropes=%d ok=%d\n",
               drop_spawn, dp_y, dp_mode, dp_w, dp_rope,
               pas_spawn, pa ? pa->y : -1.0f, pa && pa->rope >= 0 ? t.ropes[pa->rope].col : -1,
               act_spawn, aa ? aa->y : -1.0f, aa && aa->rope >= 0 ? t.ropes[aa->rope].col : -1,
               pair_ok, t.nropes, sp_ok);
        if (sp_ok) pass++; else fail++;

        /* hard mode (SecondaryHardMode): PosPlatform(2) is skipped, so X = data X + 8 and the
         * platforms are 32 px wide (CommonPlatCode bbox control 5); rope columns unchanged. */
        Game h2; memset(&h2, 0, sizeof(h2));
        game_init(&h2); h2.hard_mode = true; game_start(&h2, 1, 3, 3); step(&h2, in, 125);
        filter_spawns(&h2, EN_BALANCE_PLATFORM, EN_BALANCE_PLATFORM);
        h2.cam_x = 1310.0f; h2.p.x = 1420.0f; h2.p.y = 40.0f; h2.p.vx = 0.0f; h2.p.vy = 0.0f;
        h2.p.on_ground = 0; h2.p.ride = 0; h2.p.power = 0; h2.p.star_timer = 0;
        game_tick(&h2, in);
        Platform *hp = plat_at(&h2, 1304.0f), *ha = plat_at(&h2, 1416.0f);
        int hard_ok = hp && ha && hp->w == 32 && ha->w == 32 && hp->y == 94.0f && ha->y == 126.0f &&
                      hp->is_active == 0 && ha->is_active == 1 && hp->pair == (int)(ha - h2.platforms) &&
                      h2.ropes[hp->rope].col == 164 && h2.ropes[ha->rope].col == 178;
        printf("TEST 3-3 hard mode platforms: p=(%.0f,%.0f w=%d rope=%d) a=(%.0f,%.0f w=%d rope=%d) ok=%d\n",
               hp ? hp->x : -1.0f, hp ? hp->y : -1.0f, hp ? hp->w : -1, hp ? h2.ropes[hp->rope].col : -1,
               ha ? ha->x : -1.0f, ha ? ha->y : -1.0f, ha ? ha->w : -1, ha ? h2.ropes[ha->rope].col : -1,
               hard_ok);
        if (hard_ok) pass++; else fail++;

        /* (b) riding the active platform: it descends while the passive one rises by the same
         *     amount (their Y sum stays 220); when the passive platform reaches the rope top
         *     ($2d) the rope snaps: floatey control 6 (+1000 points paid five frames later),
         *     both platforms fall with force $20 / max 3 and the active one is erased at
         *     Y_HighPos 3 (the passive one stops falling below the screen until scrolled off).
         *     Rope overlay: active column rows 15..21 = rope (1), passive column rows 7..12 =
         *     blank (2) as the passive platform rose through the static rope of the grid. */
        Game b; memset(&b, 0, sizeof(b)); memset(&in, 0, sizeof(in));
        game_init(&b); game_start(&b, 1, 3, 3); step(&b, in, 125);
        filter_spawns(&b, EN_BALANCE_PLATFORM, EN_BALANCE_PLATFORM);
        b.cam_x = 1310.0f; b.p.x = 1420.0f; b.p.y = 100.0f; b.p.vx = 0.0f; b.p.vy = 0.0f;
        b.p.on_ground = 0; b.p.ride = 0; b.p.power = 0; b.p.star_timer = 0;
        Platform *bpa = NULL, *baa = NULL;
        int land_f = -1, still_ok = 1;
        for (int f = 0; f < 40; f++) {
            game_tick(&b, in);
            if (!bpa) { bpa = plat_at(&b, 1296.0f); baa = plat_at(&b, 1408.0f); }
            if (b.p.ride > 0) { land_f = f; break; }
            if (bpa && (bpa->ypos != 94 || baa->ypos != 126)) still_ok = 0; /* nobody on them: still */
        }
        int land_ok = land_f >= 0 && bpa && baa && b.p.ride == (int)(baa - b.platforms) + 1 &&
                      fabsf(b.p.y - 110.0f) < 0.01f && b.p.on_ground == 1 && still_ok;
        int fall_f = -1, sum_ok = 1, carry_ok = 1, moved_ok = 0, b_score0 = b.score[0];
        int ra = baa->rope, rp = bpa->rope;
        for (int f = 0; f < 200; f++) {
            game_tick(&b, in);
            if (b.p.ride > 0 && b.p.ride <= 8) {
                const Platform *on = &b.platforms[b.p.ride - 1];
                if (fabsf(b.p.y - ((float)on->ypos - 16.0f)) > 0.01f) carry_ok = 0;
            } else carry_ok = 0;
            if (baa->phase != 0) { fall_f = f; break; }
            if (((bpa->ypos + baa->ypos) & 0xff) != 220) sum_ok = 0;
            if (baa->ypos > 126 && bpa->ypos < 94) moved_ok = 1;
        }
        float fa = baa->y, fp = bpa->y;
        int b_pop_ok = 0;
        for (int i = 0; i < MAX_POPUPS; i++) {
            const Popup *q = &b.popups[i];
            if (q->active && q->kind == 5 && q->value == 6) b_pop_ok = 1;
        }
        step(&b, in, 5);
        int b_score_ok = (b.score[0] == b_score0 + 1000);
        int b_rope_ok = 1;
        for (int r = 15; r <= 21; r++) if (b.ropes[ra].row[r] != 1) b_rope_ok = 0;
        for (int r = 7; r <= 12; r++) if (b.ropes[rp].row[r] != 2) b_rope_ok = 0;
        /* put the player on the tower top (cols 84-87 row 9, y=176) so he survives the fall:
         * the platforms keep falling and the active one is erased at Y_HighPos 3; the rope
         * overlay stays. */
        b.p.x = 1372.0f; b.p.y = 160.0f; b.p.vx = 0.0f; b.p.vy = 0.0f; b.p.on_ground = 1; b.p.ride = 0;
        int era_f = -1, freeze_f = -1;
        float bpa_frozen = 0.0f;
        for (int f = 0; f < 400; f++) {
            game_tick(&b, in);
            if (era_f < 0 && !baa->active) { era_f = f; bpa_frozen = bpa->y; freeze_f = bpa->y_high; }
            if (era_f >= 0) break;
        }
        step(&b, in, 10);
        int fall_ok = (fall_f >= 0 && fa > 160.0f && fp < 60.0f && b_pop_ok && b_score_ok && b_rope_ok &&
                       era_f >= 0 && freeze_f == 2 && bpa->active && bpa->y == bpa_frozen &&
                       b.mode == GM_PLAY && !b.p.dead && b.p.on_ground == 1);
        int ropes_left = (b.nropes == 2 && b.ropes[ra].col == 178 && b.ropes[rp].col == 164 &&
                          b.ropes[ra].row[21] == 1 && b.ropes[rp].row[7] == 2);
        /* scrolling on erases the passive platform too (OffscreenBoundsCheck, 72 px behind) */
        b.cam_x = 1500.0f; game_tick(&b, in);
        int passive_gone = !bpa->active;
        int b_ok = land_ok && sum_ok && carry_ok && moved_ok && fall_ok && ropes_left && passive_gone;
        printf("TEST 3-3 balance active ride/fall: land=%d(f=%d) sum=%d carry=%d moved=%d fall_f=%d "
               "y=%.0f/%.0f pop=%d score=%d rope=%d erase_f=%d(passive f=%d y=%.0f hi=%d) ropes=%d gone=%d ok=%d\n",
               land_ok, land_f, sum_ok, carry_ok, moved_ok, fall_f, fa, fp, b_pop_ok, b_score_ok, b_rope_ok,
               era_f, era_f, bpa_frozen, freeze_f, ropes_left, passive_gone, b_ok);
        if (b_ok) pass++; else fail++;

        /* (c) riding the passive platform: the active one rises and the passive one descends;
         *     when the active platform reaches the rope top while the player stands on the
         *     passive one, the rope snaps the same way.  Rope overlay is the mirror image:
         *     active column rows 7..16 blank (2), passive column rows 11..21 rope (1). */
        Game c; memset(&c, 0, sizeof(c));
        game_init(&c); game_start(&c, 1, 3, 3); step(&c, in, 125);
        filter_spawns(&c, EN_BALANCE_PLATFORM, EN_BALANCE_PLATFORM);
        c.cam_x = 1188.0f; c.p.x = 1300.0f; c.p.y = 60.0f; c.p.vx = 0.0f; c.p.vy = 0.0f;
        c.p.on_ground = 0; c.p.ride = 0; c.p.power = 0; c.p.star_timer = 0;
        Platform *cpa = NULL, *caa = NULL;
        int cland = -1;
        for (int f = 0; f < 60; f++) {
            game_tick(&c, in);
            if (!cpa) { cpa = plat_at(&c, 1296.0f); caa = plat_at(&c, 1408.0f); }
            if (c.p.ride > 0) { cland = f; break; }
        }
        int c_land_ok = cland >= 0 && cpa && caa && c.p.ride == (int)(cpa - c.platforms) + 1 &&
                        fabsf(c.p.y - 78.0f) < 0.01f && c.p.on_ground == 1;
        int c_fall_f = -1, c_sum_ok = 1, c_carry_ok = 1, c_score0 = c.score[0];
        int c_ra = caa->rope, c_rp = cpa->rope;
        for (int f = 0; f < 250; f++) {
            game_tick(&c, in);
            if (c.p.ride > 0 && c.p.ride <= 8) {
                const Platform *on = &c.platforms[c.p.ride - 1];
                if (fabsf(c.p.y - ((float)on->ypos - 16.0f)) > 0.01f) c_carry_ok = 0;
            } else c_carry_ok = 0;
            if (caa->phase != 0) { c_fall_f = f; break; }
            if (((cpa->ypos + caa->ypos) & 0xff) != 220) c_sum_ok = 0;
        }
        int c_pop = 0;
        for (int i = 0; i < MAX_POPUPS; i++) {
            const Popup *q = &c.popups[i];
            if (q->active && q->kind == 5 && q->value == 6) c_pop = 1;
        }
        step(&c, in, 5);
        int c_score_ok = (c.score[0] == c_score0 + 1000);
        int c_rope_ok = 1;
        for (int r = 7; r <= 16; r++) if (c.ropes[c_ra].row[r] != 2) c_rope_ok = 0;
        for (int r = 11; r <= 21; r++) if (c.ropes[c_rp].row[r] != 1) c_rope_ok = 0;
        int c_ok = c_land_ok && c_sum_ok && c_carry_ok && c_fall_f >= 0 && c_pop && c_score_ok && c_rope_ok;
        printf("TEST 3-3 balance passive ride/fall: land=%d(f=%d) sum=%d carry=%d fall_f=%d(active=%.0f "
               "passive=%.0f) pop=%d score=%d rope=%d ok=%d\n",
               c_land_ok, cland, c_sum_ok, c_carry_ok, c_fall_f, caa ? caa->y : -1.0f, cpa ? cpa->y : -1.0f,
               c_pop, c_score_ok, c_rope_ok, c_ok);
        if (c_ok) pass++; else fail++;

        /* (d) drop platform ($29): stands still until the player stands on it, then falls with
         *     MoveDropPlatform (force $7f, max 2) carrying the player; once its top reaches 240
         *     the player's box top is at 208 ($d0), CheckPlayerVertical drops the collision, the
         *     player falls off and the platform stops where it is. */
        Game d; memset(&d, 0, sizeof(d));
        game_init(&d); game_start(&d, 1, 3, 3); step(&d, in, 125);
        filter_spawns(&d, EN_DROP_PLATFORM, EN_DROP_PLATFORM);
        d.cam_x = 900.0f; d.p.x = 980.0f; d.p.y = 40.0f; d.p.vx = 0.0f; d.p.vy = 0.0f;
        d.p.on_ground = 0; d.p.ride = 0; d.p.power = 0; d.p.star_timer = 0;
        Platform *dd = NULL;
        int dland = -1;
        for (int f = 0; f < 60; f++) {
            game_tick(&d, in);
            if (!dd) dd = plat_at(&d, 960.0f);
            if (d.p.ride > 0) { dland = f; break; }
        }
        int d_spawn_ok = dd && dd->mode == 6 && dd->x == 960.0f && dd->ypos == 96 && dd->w == 48;
        int d_land_ok = dland >= 0 && dd && d.p.ride == (int)(dd - d.platforms) + 1 &&
                        fabsf(d.p.y - (dd->y - 16.0f)) < 0.01f && dd->ypos == 96;
        int d_carry_ok = 1, d_rel_f = -1, d_move_f = -1;
        float d_y0 = dd ? dd->y : 0.0f, d_yrel = 0.0f;
        for (int f = 0; f < 200; f++) {
            game_tick(&d, in);
            if (dd->y > d_y0 && d_move_f < 0) d_move_f = f;
            if (d.p.ride == (int)(dd - d.platforms) + 1) {
                if (dd->y < 240.0f && fabsf(d.p.y - (dd->y - 16.0f)) > 0.01f) d_carry_ok = 0;
            } else { d_rel_f = f; d_yrel = dd->y; break; }
        }
        int d_rel_ok = d_rel_f >= 0 && d_yrel >= 240.0f && d_yrel < 246.0f && d.p.on_ground == 0 &&
                       d.p.vy > 0.0f && d.mode == GM_PLAY;
        float d_after = dd ? dd->y : 0.0f;
        step(&d, in, 4);
        int d_stop_ok = dd && dd->active && dd->y == d_after && d.mode == GM_PLAY;
        int d_ok = d_spawn_ok && d_land_ok && d_move_f >= 0 && d_carry_ok && d_rel_ok && d_stop_ok;
        printf("TEST 3-3 drop platform: spawn=%d land=%d(f=%d) move_f=%d carry=%d rel_f=%d y=%.0f "
               "vy=%.2f stop=%.0f/%d ok=%d\n",
               d_spawn_ok, d_land_ok, dland, d_move_f, d_carry_ok, d_rel_f, d_yrel, d.p.vy, d_after,
               d_stop_ok, d_ok);
        if (d_ok) pass++; else fail++;

        /* (e) balance / drop boxes side collision and jump kill (ProcLPlatCollisions):
         *     walking into the active platform's left side at feet 136 (10 px below its top)
         *     zeroes the speed and pushes the player 1 px back; a rising player whose feet are
         *     within the top 4 px gets Y_Speed = 1. */
        Game e; memset(&e, 0, sizeof(e));
        game_init(&e); game_start(&e, 1, 3, 3); step(&e, in, 125);
        filter_spawns(&e, EN_BALANCE_PLATFORM, EN_BALANCE_PLATFORM);
        e.cam_x = 1310.0f; e.p.x = 1399.0f; e.p.y = 120.0f; e.p.vx = 1.5f; e.p.vy = 0.0f;
        e.p.on_ground = 0; e.p.ride = 0; e.p.power = 0; e.p.star_timer = 0;
        game_tick(&e, in); /* spawns the pair; the player falls a little beside the platform */
        Platform *epa = plat_at(&e, 1296.0f), *eaa = plat_at(&e, 1408.0f);
        e.p.x = 1399.0f; e.p.y = 120.0f; e.p.vx = 1.5f; e.p.vy = 0.0f; e.p.on_ground = 0; e.p.ride = 0;
        game_tick(&e, in);
        int side_ok = epa && eaa && e.p.vx == 0.0f && fabsf(e.p.x - 1399.5f) < 0.01f;
        e.p.x = 1420.0f; e.p.y = 129.5f - 16.0f; e.p.vx = 0.0f; e.p.vy = -1.0f;
        e.p.on_ground = 0; e.p.ride = 0;
        game_tick(&e, in);
        int jumpkill_ok = e.p.vy == 1.0f && e.p.ride == 0;
        printf("TEST 3-3 platform collisions: side=%d(x=%.1f vx=%.2f) jumpkill=%d(vy=%.2f) ok=%d\n",
               side_ok, e.p.x, e.p.vx, jumpkill_ok, e.p.vy, side_ok && jumpkill_ok);
        if (side_ok && jumpkill_ok) pass++; else fail++;
    }

    /* ---- GOD MODE pit rescue (dev menu GOD MODE): instead of dying Mario pops back up at
     *      the bottom of the screen with a jump that reaches the top of the screen (small:
     *      y0 = 220, apex sprite top y ~ 2; big: y0 = 206, apex ~ 2), so he can drift over the
     *      ledge and climb out of any pit; holding A does not stretch the ascent (jump_hold
     *      cleared); with god mode off the same fall is fatal. 1-1 pit at cols 86..88
     *      (x = 1376..1423, col 88 free above), ground top y = 208 (row 11). ---- */
    {
        Game t; memset(&t, 0, sizeof(t)); memset(&in, 0, sizeof(in));
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, in, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 1278.0f; t.p.x = 1410.0f; t.p.y = 250.0f; t.p.vx = 0.0f; t.p.vy = 4.0f;
        t.p.on_ground = 0; t.p.ride = 0; t.p.power = 0; t.p.star_timer = 0;
        devmenu_set_god_mode(true);
        int sfx0 = t.sfx_count;
        game_tick(&t, in);                       /* falls to y = 254.52 -> rescued */
        float y_res = t.p.y, vy_res = t.p.vy;
        int res_ok = t.mode == GM_PLAY && !t.p.dead && fabsf(y_res - 220.0f) < 0.01f && vy_res < -15.0f &&
                     t.p.on_ground == 0 && t.sfx_count == sfx0 + 1 && t.last_sfx == SND_JUMP;
        float min_y = y_res, land_x = 0.0f, land_y = 0.0f;
        memset(&in, 0, sizeof(in)); in.right = true; in.b = true;
        int land_f = -1;
        for (int f = 0; f < 160; f++) {
            game_tick(&t, in);
            if (t.p.y < min_y) min_y = t.p.y;
            if (t.p.on_ground && t.p.x > 1424.0f) { land_f = f; land_x = t.p.x; land_y = t.p.y; break; }
        }
        int apex_ok = min_y >= 0.0f && min_y <= 6.0f;
        /* lands on the brick row above the ground at cols 91..93 (y = 80 -> p.y = 64) or on the
         * ground itself (y = 208 -> p.y = 192): any solid support at/above ground level past
         * the pit's right edge (x = 1424) means he climbed out */
        int exit_ok = land_f >= 0 && t.mode == GM_PLAY && !t.p.dead && t.p.on_ground == 1 &&
                      land_y + 16.0f <= 208.01f && land_x > 1424.0f;
        /* big Mario: same top of the screen */
        t.p.power = 1; t.p.crouch = 0; t.p.dead = 0; t.p.state = 0; t.mode = GM_PLAY;
        t.p.x = 1410.0f; t.p.y = 260.0f; t.p.vx = 0.0f; t.p.vy = 4.0f; t.p.on_ground = 0; t.p.ride = 0;
        memset(&in, 0, sizeof(in));
        game_tick(&t, in);
        float y_big = t.p.y, min_big = y_big;
        int big_res = t.mode == GM_PLAY && fabsf(y_big - 206.0f) < 0.01f && t.p.vy < -14.0f;
        for (int f = 0; f < 80; f++) {
            game_tick(&t, in);
            if (t.p.y < min_big) min_big = t.p.y;
        }
        int big_ok = big_res && min_big >= 0.0f && min_big <= 6.0f;
        /* god mode off: the same fall kills */
        devmenu_set_god_mode(false);
        t.p.power = 0; t.p.dead = 0; t.p.state = 0; t.mode = GM_PLAY;
        t.p.x = 1410.0f; t.p.y = 250.0f; t.p.vx = 0.0f; t.p.vy = 4.0f; t.p.on_ground = 0; t.p.ride = 0;
        game_tick(&t, in);
        int off_ok = t.mode == GM_DEAD && t.p.dead == 1;
        int ok = res_ok && apex_ok && exit_ok && big_ok && off_ok;
        printf("TEST god mode pit rescue: res=%d(y=%.1f vy=%.2f) apex=%.2f exit=%d(f=%d x=%.0f y=%.0f) "
               "big=%d(apex=%.2f) godoff_dies=%d ok=%d\n",
               res_ok, y_res, vy_res, min_y, exit_ok, land_f, land_x, land_y, big_ok, min_big, off_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- HIGH JUMP dev cheat (dev menu HIGH JUMP): a fully held jump carries Mario to the
     *      top edge of the screen (sprite top y = 0); the initial speed adapts to the height
     *      he jumps from, and the longer A is held the higher he goes (releasing A switches
     *      to the normal gravity GRAVITY). 1-1, flat ground top y = 208 (small sprite top
     *      192, big 178), column 6 is clear above. ---- */
    {
        Game t; memset(&t, 0, sizeof(t)); memset(&in, 0, sizeof(in));
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, in, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 0.0f; t.p.x = 98.0f; t.p.y = 192.0f; t.p.vx = 0.0f; t.p.vy = 0.0f;
        t.p.on_ground = 1; t.p.ride = 0; t.p.power = 0; t.p.crouch = 0; t.p.state = 0;
        t.p.prev_a = 0; t.p.star_timer = 0;
        devmenu_set_high_jump(true);
        float apex[3]; int holds[3] = { 1, 12, 1000 };
        int land_ok = 1;
        for (int k = 0; k < 3; k++) {
            memset(&in, 0, sizeof(in));
            float min_y = t.p.y; int landed = 0;
            for (int f = 0; f < 240; f++) {
                in.a = (f < holds[k]);
                game_tick(&t, in);
                if (t.p.y < min_y) min_y = t.p.y;
                if (f > 4 && t.p.on_ground && t.p.y == 192.0f) { landed = 1; break; }
            }
            apex[k] = min_y;
            if (!landed || t.mode != GM_PLAY || t.p.dead) land_ok = 0;
        }
        int full_ok = apex[2] >= 0.0f && apex[2] <= 1.0f;  /* top edge of the screen */
        int order_ok = apex[0] > apex[1] + 10.0f && apex[1] > apex[2] + 10.0f && apex[0] < 160.0f;
        /* big Mario (standing sprite top y = 178): the adaptive speed still reaches the top */
        t.p.power = 1; t.p.y = 178.0f; t.p.on_ground = 1; t.p.vy = 0.0f; t.p.prev_a = 0;
        memset(&in, 0, sizeof(in));
        float min_big = t.p.y;
        for (int f = 0; f < 120; f++) {
            in.a = true;
            game_tick(&t, in);
            if (t.p.y < min_big) min_big = t.p.y;
        }
        int big_ok = min_big >= 0.0f && min_big <= 1.0f;
        /* a stomp bounce with HIGH JUMP also carries Mario to the top while A is held */
        place_goomba(&t, 101.0f);
        t.p.power = 0; t.p.x = 100.0f; t.p.y = 160.0f; t.p.vx = 0.0f; t.p.vy = 2.0f;
        t.p.on_ground = 0; t.p.ride = 0; t.p.prev_a = 1; t.p.jump_hold = 0; t.p.crouch = 0;
        memset(&in, 0, sizeof(in)); in.a = true;
        int stomped = 0, stomp_f = -1; float min_st = t.p.y;
        for (int f = 0; f < 160; f++) {
            game_tick(&t, in);
            if (t.p.y < min_st) min_st = t.p.y;
            if (t.enemies[0].state == 2) { if (!stomped) stomp_f = f; stomped = 1; }
        }
        int st_ok = stomped && stomp_f >= 0 && min_st >= 0.0f && min_st <= 1.0f;
        devmenu_set_high_jump(false);
        int ok = land_ok && full_ok && order_ok && big_ok && st_ok;
        printf("TEST high jump: land=%d apex=[%.1f %.1f %.1f](hold 1/12/all) full=%d order=%d "
               "big=%d(apex=%.2f) stomp=%d(f=%d apex=%.2f) ok=%d\n",
               land_ok, apex[0], apex[1], apex[2], full_ok, order_ok, big_ok, min_big,
               st_ok, stomp_f, min_st, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- dev menu SHOW SECRETS toggle (the item sits right before HARD MODE): driven through
     *      the real menu events.  The static menu state starts with the cursor on LEVEL (no
     *      earlier test feeds events to the dev menu): F9 opens the menu (F1 is the controls
     *      help and must not open the dev menu), 4 x DOWN reaches SHOW SECRETS, ENTER (and
     *      LEFT / RIGHT) toggle the purely visual flag without touching the game; one more
     *      DOWN lands on HARD MODE, which still flips hard_mode. ---- */
    {
        static Game t;
        GameInput zin; memset(&zin, 0, sizeof(zin));
        devmenu_set_open(false);
        devmenu_set_show_secrets(false);
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        int default_off = !devmenu_show_secrets();
        int hard0 = t.hard_mode ? 1 : 0;
        SDL_Event ev; memset(&ev, 0, sizeof(ev));
        ev.type = SDL_KEYDOWN; ev.key.repeat = 0;

        ev.key.keysym.sym = SDLK_F1;
        int f1_not_menu = (!devmenu_handle_event(&ev, &t) && !devmenu_is_open());
        ev.key.keysym.sym = SDLK_F9; devmenu_handle_event(&ev, &t);
        int opened = devmenu_is_open();
        ev.key.keysym.sym = SDLK_DOWN;
        for (int i = 0; i < 4; i++) devmenu_handle_event(&ev, &t);
        ev.key.keysym.sym = SDLK_RETURN; devmenu_handle_event(&ev, &t);
        int enter_on = devmenu_show_secrets();
        ev.key.keysym.sym = SDLK_LEFT; devmenu_handle_event(&ev, &t);
        int left_off = !devmenu_show_secrets();
        ev.key.keysym.sym = SDLK_RIGHT; devmenu_handle_event(&ev, &t);
        int right_on = devmenu_show_secrets();
        int visual_only = (t.mode == GM_PLAY && (t.hard_mode ? 1 : 0) == hard0 &&
                           fabsf(t.cam_x) < 0.01f && t.time_left > 0);
        /* the very next row is HARD MODE */
        ev.key.keysym.sym = SDLK_DOWN; devmenu_handle_event(&ev, &t);
        ev.key.keysym.sym = SDLK_RETURN; devmenu_handle_event(&ev, &t);
        int hard_next = ((t.hard_mode ? 1 : 0) != hard0);
        ev.key.keysym.sym = SDLK_RETURN; devmenu_handle_event(&ev, &t);
        int hard_back = ((t.hard_mode ? 1 : 0) == hard0);
        ev.key.keysym.sym = SDLK_F9; devmenu_handle_event(&ev, &t);
        int closed = !devmenu_is_open();
        devmenu_set_show_secrets(false);
        devmenu_set_open(false);
        int ok = default_off && f1_not_menu && opened && enter_on && left_off && right_on &&
                 visual_only && hard_next && hard_back && closed;
        printf("TEST dev menu show secrets toggle: off=%d f1_not_menu=%d open=%d enter=%d left=%d "
               "right=%d visual_only=%d hard_next=%d hard_back=%d close=%d ok=%d\n",
               default_off, f1_not_menu, opened, enter_on, left_off, right_on, visual_only,
               hard_next, hard_back, closed, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- controls help overlay (F1) and key split with DEV MENU (F9): F1 opens the purely
     *      visual help panel (available in every build, independent of ENABLE_DEV_MENU) and the
     *      main loop freezes the game while it is open.  While open any non-repeat key press
     *      closes it and is consumed (Esc closes help instead of quitting; F9 closes help rather
     *      than opening the menu); key repeats keep it open, key-ups are consumed too, non-key
     *      events pass through.  F9 toggles the dev menu (consumed); F1 is consumed by the open
     *      dev menu and does not open help.  With help closed F1 repeats / Esc pass through. ---- */
    {
        static Game t;
        GameInput zin; memset(&zin, 0, sizeof(zin));
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, zin, 125);
        devmenu_set_open(false); help_set_open(false);
        SDL_Event ev; memset(&ev, 0, sizeof(ev));
        int c1 = ui_key_event(SDLK_F1, 0, &t);
        int open1 = (c1 == 1 && help_is_open() && !devmenu_is_open());
        int c2 = ui_key_event(SDLK_F1, 1, &t);          /* repeat while open: stays open */
        int rep_stays = (c2 == 1 && help_is_open());
        int c3 = ui_key_event(SDLK_x, 0, &t);           /* any fresh key closes help */
        int any_closes = (c3 == 1 && !help_is_open() && !devmenu_is_open());
        int c4 = ui_key_event(SDLK_F1, 0, &t);
        int c5 = ui_key_event(SDLK_F1, 0, &t);          /* F1 toggles help closed */
        int toggle_off = (c4 == 1 && c5 == 1 && !help_is_open());
        int c6 = ui_key_event(SDLK_F1, 0, &t);
        int c7 = ui_key_event(SDLK_ESCAPE, 0, &t);      /* Esc closes help, is consumed */
        int esc_closes = (c6 == 1 && c7 == 1 && !help_is_open() && !devmenu_is_open());
        int c8 = ui_key_event(SDLK_ESCAPE, 0, &t);      /* with help closed Esc is free: quit */
        int esc_free = (c8 == 0 && !help_is_open() && !devmenu_is_open());
        int c9 = ui_key_event(SDLK_F1, 0, &t);
        int c10 = ui_key_event(SDLK_F9, 0, &t);         /* F9 while help open: closes help only */
        int f9_closes_help = (c9 == 1 && c10 == 1 && !help_is_open() && !devmenu_is_open());
        int c11 = ui_key_event(SDLK_F9, 0, &t);         /* F9 opens the dev menu */
        int menu_open = (c11 == 2 && devmenu_is_open() && !help_is_open());
        int c12 = ui_key_event(SDLK_F1, 0, &t);         /* F1 ignored inside the dev menu */
        int f1_in_menu = (c12 == 2 && devmenu_is_open() && !help_is_open());
        int c13 = ui_key_event(SDLK_F9, 0, &t);         /* F9 closes the dev menu */
        int menu_close = (c13 == 2 && !devmenu_is_open() && !help_is_open());
        int c14 = ui_key_event(SDLK_F1, 1, &t);         /* F1 repeat while closed: free */
        int rep_closed = (c14 == 0 && !help_is_open());
        ev.type = SDL_MOUSEMOTION;
        int mouse_free = !help_handle_event(&ev);
        help_set_open(true);
        ev.type = SDL_KEYUP; ev.key.keysym.sym = SDLK_F1;
        int up_consumed = help_handle_event(&ev);
        ev.type = SDL_MOUSEMOTION;
        int mouse_open_free = !help_handle_event(&ev);
        help_set_open(false);
        ev.type = SDL_KEYUP;
        int up_free = !help_handle_event(&ev);
        int ok = open1 && rep_stays && any_closes && toggle_off && esc_closes && esc_free &&
                 f9_closes_help && menu_open && f1_in_menu && menu_close && rep_closed &&
                 mouse_free && up_consumed && mouse_open_free && up_free;
        printf("TEST F1 controls help / F9 dev menu: open=%d repeat_open=%d any_close=%d toggle=%d "
               "esc_close=%d esc_free=%d f9_close_help=%d menu_open=%d f1_in_menu=%d menu_close=%d "
               "repeat_closed=%d up_consumed=%d ok=%d\n",
               open1, rep_stays, any_closes, toggle_off, esc_closes, esc_free,
               f9_closes_help, menu_open, f1_in_menu, menu_close, rep_closed,
               up_consumed, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- SDL2 GameController mapping: pure helpers used by gamepad_poll() (pad 1 -> P1,
     *      pad 2 -> P2): face/d-pad/start/select bits OR into GameInput without clearing the
     *      keyboard bits; left stick deadzone 0.5 with diagonals; stick ORs with d-pad; polling
     *      with no controllers opened is a no-op and NULL outputs are safe. ---- */
    {
        GamepadState st; GameInput in;
        memset(&st, 0, sizeof(st)); memset(&in, 0, sizeof(in));
        st.up = true; st.a = true; st.b = true; st.start = true; st.select = true;
        gamepad_map_state(&st, &in);
        int map_ok = in.up && in.a && in.b && in.start && in.select &&
                     !in.down && !in.left && !in.right;
        in.right = true; in.left = true;
        memset(&st, 0, sizeof(st)); st.left = true; st.down = true;
        gamepad_map_state(&st, &in);
        int or_ok = in.up && in.down && in.left && in.right && in.a && in.b && in.start && in.select;
        GamepadState s1; memset(&s1, 0, sizeof(s1));
        gamepad_stick_to_dpad(0.49f, -0.49f, &s1);
        int dead_ok = !s1.up && !s1.down && !s1.left && !s1.right;
        gamepad_stick_to_dpad(0.5f, -0.5f, &s1);
        int diag_ok = s1.right && s1.up && !s1.left && !s1.down;
        GamepadState s2; memset(&s2, 0, sizeof(s2));
        gamepad_stick_to_dpad(-1.0f, 0.75f, &s2);
        int neg_ok = s2.left && s2.down && !s2.right && !s2.up;
        s2.up = true;
        gamepad_stick_to_dpad(0.9f, 0.0f, &s2);
        int mix_ok = s2.up && s2.down && s2.left && s2.right;
        GameInput p1, p2;
        memset(&p1, 0, sizeof(p1)); memset(&p2, 0, sizeof(p2));
        p1.right = true; p1.b = true; p2.left = true; p2.select = true;
        gamepad_poll(&p1, &p2); /* no controllers opened: keyboard state must stay untouched */
        int noop_ok = p1.right && p1.b && !p1.left && !p1.a && !p1.start &&
                      p2.left && p2.select && !p2.right && !p2.a;
        gamepad_poll(NULL, NULL);
        int ok = map_ok && or_ok && dead_ok && diag_ok && neg_ok && mix_ok && noop_ok;
        printf("TEST gamepad mapping: map=%d or=%d dead=%d diag=%d neg=%d mix=%d noop=%d ok=%d\n",
               map_ok, or_ok, dead_ok, diag_ok, neg_ok, mix_ok, noop_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- dev menu SHOW SECRETS overlay data (devmenu_secret_marks / devmenu_pipe_arrows, the
     *      same collectors devmenu_render draws from):
     *        marks  = block cells on screen that still hide an item: question blocks with more
     *                 than a single coin (mushroom / flower, star, 1-UP), brick item blocks
     *                 (star / vine / mushroom), multi-coin bricks and invisible hidden blocks
     *                 (CT_HIDDEN: 1-UP or coin), content != ITEM_NONE; plain single-coin question
     *                 blocks are not marked; a super mushroom block reports ITEM_FLOWER while
     *                 Mario is big/fiery, and a bumped block loses its mark;
     *        arrows = dir 0 vertical enterable pipe (sx = centre of the 2-tile pipe, sy = pipe
     *                 top): enter_pipes (bonus coin rooms, 8-4 pipe route) and the warp-room
     *                 pipes of 1-2 (178/182/186), 4-2 ceiling (only the middle pipe 214 = warp
     *                 number 5) and the 4-2 cloud area 47 (50/54/58); dir 1 sideways pipe mouth
     *                 (sx = left edge of the mouth, sy = mouth centre): 1-2 / 4-2 exit pipes
     *                 (rows 6-7), coin-room exit pipe (cols 13..15, rows 9-10), underwater
     *                 bonus (5-2/6-2 room, col 62 rows 5-6) and the 8-4 water tunnel (col 68
     *                 rows 5-6).  Nothing is reported outside GM_PLAY / GM_DEAD. ---- */
    {
        static Game t;
        DevSecretMark m[32];
        DevPipeArrow a[8];
        GameInput zin, din;
        memset(&zin, 0, sizeof(zin));
        int ok = 1;

        /* --- 1-1: cam 0 (the first blocks at col 16 = x 256 are off screen; the coin question
         *     block col 16 row 7 would not be marked anyway), cam 880 (hidden 1UP col 64 row 6
         *     + enterable pipe col 57 row 7) and cam 1620: only the star brick col 101 row 7 and
         *     the super mushroom block col 109 row 3 are marked; the single-coin question blocks
         *     at cols 106, 109 (row 7) and 112 stay unmarked although they still hold a coin. */
        memset(&t, 0, sizeof(t));
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 0.0f; t.p.x = 40.0f;
        int start_ok = (devmenu_secret_marks(&t, m, 32) == 0 && devmenu_pipe_arrows(&t, a, 8) == 0);
        t.cam_x = 880.0f; t.p.x = 920.0f;
        int n1 = devmenu_secret_marks(&t, m, 32);
        int a1 = devmenu_pipe_arrows(&t, a, 8);
        int hid_ok = (n1 == 1 && m[0].cell == CT_HIDDEN && m[0].content == ITEM_1UP &&
                      m[0].sx == 144 && m[0].sy == 128);
        int ep_ok = (a1 == 1 && a[0].dir == 0 && a[0].sx == 48 && a[0].sy == 144);
        t.cam_x = 1620.0f; t.p.x = 1660.0f; t.p.power = 0;
        int n2 = devmenu_secret_marks(&t, m, 32);
        int blocks_ok = (n2 == 2 &&
            m[0].cell == CT_BRICK_ITEM && m[0].content == ITEM_STAR && m[0].sx == -4 && m[0].sy == 144 &&
            m[1].cell == CT_QUESTION && m[1].content == ITEM_MUSHROOM && m[1].sx == 124 && m[1].sy == 80 &&
            t.cell[106 * MAX_ROWS + 7] == CT_QUESTION && t.content[106 * MAX_ROWS + 7] == ITEM_COIN &&
            t.cell[109 * MAX_ROWS + 7] == CT_QUESTION && t.content[109 * MAX_ROWS + 7] == ITEM_COIN &&
            t.cell[112 * MAX_ROWS + 7] == CT_QUESTION && t.content[112 * MAX_ROWS + 7] == ITEM_COIN);
        t.p.power = 1;   /* big / fiery Mario: the mushroom block yields a Fire Flower */
        int n3 = devmenu_secret_marks(&t, m, 32);
        int flower_ok = (n3 == 2 && m[1].content == ITEM_FLOWER && m[0].content == ITEM_STAR &&
                         m[1].cell == CT_QUESTION && m[1].sx == 124 && m[1].sy == 80);
        t.p.power = 2;
        int flower2_ok = (devmenu_secret_marks(&t, m, 32) == 2 && m[1].content == ITEM_FLOWER);
        int cap_ok = (devmenu_secret_marks(&t, m, 1) == 1 && devmenu_secret_marks(&t, m, 0) == 0 &&
                      devmenu_secret_marks(NULL, m, 32) == 0);
        /* bump the mushroom question block (col 109 row 3): it becomes a used block, mark gone */
        t.p.power = 0; t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        bump_block_at(&t, 109, 3);
        t.p.x = 1660.0f; t.p.y = 192.0f; t.p.vx = 0.0f; t.p.vy = 0.0f; t.p.on_ground = 1; t.cam_x = 1620.0f;
        int n4 = devmenu_secret_marks(&t, m, 32);
        int used_ok = (t.cell[109 * MAX_ROWS + 3] == CT_USED && n4 == 1 &&
                       m[0].cell == CT_BRICK_ITEM && m[0].content == ITEM_STAR &&
                       m[0].sx == -4 && m[0].sy == 144);

        /* --- 2-1: star brick col 69 row 3 and cloud-vine brick col 83 row 3, no pipes. */
        game_init(&t); game_start(&t, 1, 2, 1); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 1100.0f; t.p.x = 1140.0f;
        int n5 = devmenu_secret_marks(&t, m, 32);
        int a5 = devmenu_pipe_arrows(&t, a, 8);
        int b21_ok = (n5 == 2 && a5 == 0 &&
            m[0].cell == CT_BRICK_ITEM && m[0].content == ITEM_STAR && m[0].sx == 4 && m[0].sy == 80 &&
            m[1].cell == CT_BRICK_ITEM && m[1].content == ITEM_VINE && m[1].sx == 228 && m[1].sy == 80);

        /* --- 1-2: bonus pipe col 103 row 8, warp room (cam 2816, warp_zone 4: 3 pipes at cols
         *     178/182/186 row 8), exit pipe col 166 rows 6-7 (sideways arrow at x = 96). */
        game_init(&t); game_start(&t, 1, 1, 2); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 1500.0f; t.p.x = 1540.0f;
        int a6 = devmenu_pipe_arrows(&t, a, 8);
        int p12_ok = (a6 == 1 && a[0].dir == 0 && a[0].sx == 164 && a[0].sy == 160);
        t.warp_zone = 4; t.warp_room = 1; t.cam_x = 2816.0f; t.cam_max_x = 2816.0f; t.p.x = 2960.0f;
        int a7 = devmenu_pipe_arrows(&t, a, 8);
        int warp12_ok = (a7 == 3 &&
            a[0].dir == 0 && a[0].sx == 48 && a[0].sy == 160 &&
            a[1].dir == 0 && a[1].sx == 112 && a[1].sy == 160 &&
            a[2].dir == 0 && a[2].sx == 176 && a[2].sy == 160);
        t.warp_zone = 0; t.warp_room = 0; t.cam_x = 2560.0f; t.cam_max_x = 3328.0f;
        int a8 = devmenu_pipe_arrows(&t, a, 8);
        int exit12_ok = (t.has_exit_pipe == 1 && a8 == 1 && a[0].dir == 1 &&
                         a[0].sx == 96 && a[0].sy == 144);

        /* --- 4-2: exit pipe col 187 rows 6-7 at cam 2784 (sideways arrow at x = 208); ceiling
         *     warp room (cam 3328, warp_zone 5): only the middle pipe col 214 row 8 is a valid
         *     warp (number 5), the unused $24 slots are not marked. */
        game_init(&t); game_start(&t, 1, 4, 2); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 2784.0f; t.p.x = 2810.0f;
        int a9 = devmenu_pipe_arrows(&t, a, 8);
        int exit42_ok = (a9 == 1 && a[0].dir == 1 && a[0].sx == 208 && a[0].sy == 144);
        t.warp_zone = 5; t.warp_room = 1; t.cam_x = 3328.0f; t.cam_max_x = 3328.0f; t.p.x = 3400.0f;
        int a10 = devmenu_pipe_arrows(&t, a, 8);
        int warp42_ok = (a10 == 1 && a[0].dir == 0 && a[0].sx == 112 && a[0].sy == 160);

        /* --- 1-1 coin room (dev warp): sideways exit pipe cols 13..15 rows 9-10, arrow left of
         *     the mouth (x = 208, y = 192); the room has no item blocks. */
        game_init(&t); game_start(&t, 1, 1, 1); step(&t, zin, 125);
        game_dev_warp(&t, DEV_WARP_BONUS, 1, 1); step(&t, zin, 5);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        int a11 = devmenu_pipe_arrows(&t, a, 8);
        int bonus_ok = (a11 == 1 && a[0].dir == 1 && a[0].sx == 208 && a[0].sy == 192 &&
                        devmenu_secret_marks(&t, m, 32) == 0);

        /* --- 5-2 -> underwater coin room: pipe col 55 row 8 (arrow centre x 128, top y 160 in
         *     5-2), then inside the room the sideways water pipe col 62 rows 5-6 at cam 784
         *     (x = 208, y = 128). */
        memset(&t, 0, sizeof(t));
        game_init(&t); game_start(&t, 1, 5, 2); step(&t, zin, 125);
        memset(t.enemies, 0, sizeof(t.enemies)); t.nspawns = 0; t.nfrenzy = 0;
        t.p.power = 1; t.p.crouch = 0;
        t.p.x = 55 * 16 + 7; t.p.y = (float)(HUD_H + 8 * 16) - 30.0f;
        t.p.vx = 0.0f; t.p.vy = 0.0f; t.p.on_ground = 1; t.cam_x = 55 * 16 - 112.0f;
        int apre = devmenu_pipe_arrows(&t, a, 8);
        int w52_ok = (apre == 1 && a[0].dir == 0 && a[0].sx == 128 && a[0].sy == 160);
        step(&t, zin, 2);
        memset(&din, 0, sizeof(din)); din.down = true; step(&t, din, 2); din.down = false;
        int in_w = 0;
        for (int f = 0; f < 130 && !in_w; f++) {
            game_tick(&t, din);
            if (t.lvl && t.lvl->grid_off == WATER_BONUS_LEVEL.grid_off) in_w = 1;
        }
        step(&t, din, 30);
        t.cam_x = 784.0f;
        int a12 = devmenu_pipe_arrows(&t, a, 8);
        int water_ok = (in_w && a12 == 1 && a[0].dir == 1 && a[0].sx == 208 && a[0].sy == 128);

        /* --- 8-4 pipe route: vertical arrows over the enterable pipes (pipe col 51 row 9 at
         *     cam 768 -> x = 64, y = 176; pipe col 228 row 6 at cam 3600 -> x = 64, y = 128);
         *     pipe 228 -> underwater tunnel, sideways water pipe col 68 rows 5-6 at cam 896
         *     (x = 192, y = 128). */
        memset(&t, 0, sizeof(t));
        game_init(&t); game_start(&t, 1, 8, 4); step(&t, zin, 125);
        memset(t.enemies, 0, sizeof(t.enemies)); t.nspawns = 0; t.nfrenzy = 0;
        t.cam_x = 768.0f; t.p.x = 800.0f; t.p.y = 192.0f; t.p.vx = 0.0f; t.p.vy = 0.0f; t.p.on_ground = 1;
        int a13 = devmenu_pipe_arrows(&t, a, 8);
        int p84a_ok = (a13 == 0); /* trap pipe col 51: RESET tag in maze hints, no gold pipe arrow */
        t.cam_x = 3600.0f; t.p.x = 3632.0f;
        int a14 = devmenu_pipe_arrows(&t, a, 8);
        int p84b_ok = (a14 == 1 && a[0].dir == 0 && a[0].sx == 64 && a[0].sy == 128);
        t.p.power = 1; t.p.crouch = 0; t.p.state = 0;
        t.p.x = 228 * 16 + 7; t.p.y = (float)(HUD_H + 6 * 16) - 30.0f;
        t.p.vx = 0.0f; t.p.vy = 0.0f; t.p.on_ground = 1; t.p.ride = 0; t.cam_x = t.p.x - 112.0f;
        step(&t, zin, 2);
        memset(&din, 0, sizeof(din)); din.down = true; step(&t, din, 2); din.down = false;
        step(&t, din, 60);
        int in_t = (t.lvl && t.lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off);
        t.cam_x = 896.0f;
        int a15 = devmenu_pipe_arrows(&t, a, 8);
        int tunnel_ok = (in_t && a15 == 1 && a[0].dir == 1 && a[0].sx == 192 && a[0].sy == 128);

        /* --- 4-2 vine -> cloud area 47 (19 coins, warp_zone 6): arrows over the three warp
         *     pipes cols 50/54/58 row 8 (at cam 720: x = 96, 160, 224, y = 160). --- */
        memset(&t, 0, sizeof(t));
        game_init(&t); game_start(&t, 1, 4, 2); step(&t, zin, 125);
        memset(t.enemies, 0, sizeof(t.enemies)); t.nspawns = 0; t.nfrenzy = 0;
        bump_block_at(&t, 64, 3);
        int growf = 0;
        while (t.vine_height < 96 && growf < 300) { game_tick(&t, zin); growf++; }
        step(&t, zin, 20);
        t.p.x = (float)(64 * 16 + 8); t.p.y = 64.0f; t.p.vx = 0.0f; t.p.vy = 0.0f;
        t.p.on_ground = 1; t.p.ride = 0; t.p.facing = 1; t.p.state = 0; t.cam_x = 912.0f;
        game_tick(&t, zin);
        memset(&din, 0, sizeof(din)); din.up = true;
        int in47 = 0;
        for (int f = 0; f < 400 && !in47; f++) {
            game_tick(&t, din);
            if (t.lvl && t.lvl->grid_off == VINE_LEVEL_47.grid_off) in47 = 1;
        }
        memset(&din, 0, sizeof(din)); step(&t, din, 20);
        t.cam_x = 720.0f;
        int a16 = devmenu_pipe_arrows(&t, a, 8);
        int cloud_ok = (in47 && a16 == 3 &&
            a[0].dir == 0 && a[0].sx == 96 && a[0].sy == 160 &&
            a[1].dir == 0 && a[1].sx == 160 && a[1].sy == 160 &&
            a[2].dir == 0 && a[2].sx == 224 && a[2].sy == 160 &&
            devmenu_secret_marks(&t, m, 32) == 0);
        /* no markers outside an active level (title / intro card) */
        t.mode = GM_TITLE;
        int title_ok = (devmenu_pipe_arrows(&t, a, 8) == 0 && devmenu_secret_marks(&t, m, 32) == 0);
        t.mode = GM_PLAY;

        ok = start_ok && hid_ok && ep_ok && blocks_ok && flower_ok && flower2_ok && cap_ok &&
             used_ok && b21_ok && p12_ok && warp12_ok && exit12_ok && exit42_ok && warp42_ok &&
             bonus_ok && w52_ok && water_ok && p84a_ok && p84b_ok && tunnel_ok && cloud_ok && title_ok;
        printf("TEST dev menu secrets overlay: 1-1 empty=%d hidden1up=%d pipe=%d blocks=%d "
               "flower=%d(fire=%d) cap=%d used=%d | 2-1=%d | 1-2 pipe=%d warp=%d exit=%d | "
               "4-2 exit=%d warp=%d | bonus=%d | water=%d(5-2 pipe=%d) | 8-4 a=%d b=%d tunnel=%d | "
               "cloud47=%d | title=%d ok=%d\n",
               start_ok, hid_ok, ep_ok, blocks_ok, flower_ok, flower2_ok, cap_ok, used_ok,
               b21_ok, p12_ok, warp12_ok, exit12_ok, exit42_ok, warp42_ok, bonus_ok,
               water_ok, w52_ok, p84a_ok, p84b_ok, tunnel_ok, cloud_ok, title_ok, ok);
        if (ok) pass++; else fail++;
    }



    /* ---- dev menu maze hints (SHOW SECRETS overlay on the maze levels 4-4, 7-4, 8-4):
     * gold route arrows (right/up/down) show where to run/jump; red RESET tags mark the
     * pending 4-4/7-4 loop checks (pinned to the right screen edge at the required platform
     * height) and the 8-4 trap pipes 51/132/212/266 that reload page 1 (no gold pipe arrow
     * over those traps any more).  The 8-4 underwater tunnel gets right arrows to the exit
     * pipe col 68.  Nothing is reported outside GM_PLAY / GM_DEAD or on non-maze levels. ---- */
    {
        static Game t;
        DevMazeHint h[32];
        DevPipeArrow pa[8];
        GameInput zin, din;
        memset(&zin, 0, sizeof(zin));
#define MH_IS(i,X,Y,D,K) ((i) < nh && h[i].sx == (X) && h[i].sy == (Y) && h[i].dir == (D) && h[i].kind == (K))

        /* 4-4: loop44 0 -> page-5 upper check; 1 -> page-9 bottom check; 2 -> bridge */
        memset(&t, 0, sizeof(t)); game_init(&t); game_start(&t, 1, 4, 4); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.cam_x = 300.0f; t.p.x = 312.0f;
        int nh = devmenu_maze_hints(&t, h, 32);
        int o44a = (nh == 3 && MH_IS(0, 238, 82, 0, 1) && MH_IS(1, 108, 88, 2, 0) && MH_IS(2, 204, 88, 1, 0));
        t.loop44 = 1; t.cam_x = 1700.0f; t.p.x = 1712.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o44b = (nh == 2 && MH_IS(0, 238, 194, 0, 1) && MH_IS(1, 148, 200, 1, 0));
        t.loop44 = 2; t.cam_x = 2300.0f; t.p.x = 2312.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o44c = (nh == 3 && MH_IS(0, 76, 200, 1, 0) && MH_IS(1, 140, 152, 2, 0) && MH_IS(2, 172, 152, 1, 0));
        /* retry after a page-5 failure: shift 64 columns moves every hint and the check */
        t.loop44 = 1; t.loop_shift = 64; t.cam_x = 2200.0f; t.p.x = 2212.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o44d = (nh == 2 && MH_IS(0, 238, 194, 0, 1) && MH_IS(1, 32, 120, 0, 0));

        /* 7-4: checks idx 0..5 = pages 4/5/6/8/9/10 feet 208/160/96/96/160/96 */
        memset(&t, 0, sizeof(t)); game_init(&t); game_start(&t, 1, 7, 4); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies));
        t.loop_shift = 0;
        t.loop74_stage = 0; t.loop74_tries = 0; t.loop74_ok = 0; t.cam_x = 600.0f; t.p.x = 612.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74a = (nh == 3 && MH_IS(0, 238, 194, 0, 1) && MH_IS(1, 48, 200, 1, 0) && MH_IS(2, 176, 200, 1, 0));
        t.loop74_tries = 1; t.loop74_ok = 1; t.cam_x = 850.0f; t.p.x = 862.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74b = (nh == 4 && MH_IS(0, 238, 146, 0, 1) && MH_IS(1, 22, 152, 2, 0) &&
                    MH_IS(2, 86, 152, 1, 0) && MH_IS(3, 182, 152, 1, 0));
        t.loop74_tries = 2; t.loop74_ok = 2; t.cam_x = 1080.0f; t.p.x = 1092.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74c = (nh == 3 && MH_IS(0, 238, 82, 0, 1) && MH_IS(1, 16, 136, 2, 0) && MH_IS(2, 176, 88, 1, 0));
        t.loop74_stage = 1; t.loop74_tries = 0; t.loop74_ok = 0; t.cam_x = 1600.0f; t.p.x = 1612.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74d = (nh == 3 && MH_IS(0, 238, 82, 0, 1) && MH_IS(1, 8, 88, 1, 0) && MH_IS(2, 200, 88, 1, 0));
        t.loop74_tries = 1; t.loop74_ok = 1; t.cam_x = 1850.0f; t.p.x = 1862.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74e = (nh == 4 && MH_IS(0, 238, 146, 0, 1) && MH_IS(1, 110, 132, 0, 0) &&
                    MH_IS(2, 174, 152, 1, 0) && MH_IS(3, 238, 152, 1, 0));
        t.loop74_tries = 2; t.loop74_ok = 2; t.cam_x = 2000.0f; t.p.x = 2012.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74f = (nh == 3 && MH_IS(0, 238, 82, 0, 1) && MH_IS(1, 88, 136, 2, 0) && MH_IS(2, 152, 88, 1, 0));
        t.loop74_stage = 2; t.loop74_tries = 0; t.loop74_ok = 0; t.cam_x = 2400.0f; t.p.x = 2412.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o74g = (nh == 1 && MH_IS(0, 104, 152, 1, 0));

        /* 8-4: sections by camera page (0-6, 7-11, 12-15, 16+), trap pipes = RESET tags */
        memset(&t, 0, sizeof(t)); game_init(&t); game_start(&t, 0, 8, 4); step(&t, zin, 125);
        t.nspawns = 0; memset(t.enemies, 0, sizeof(t.enemies)); t.nfrenzy = 0;
        t.cam_x = 0.0f; t.p.x = 40.0f;
        nh = devmenu_maze_hints(&t, h, 32);
        int o84a = (nh == 1 && MH_IS(0, 216, 200, 1, 0));
        t.cam_x = 768.0f; t.p.x = 800.0f;
        int pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84b = (nh == 2 && MH_IS(0, 64, 162, 0, 1) && MH_IS(1, 168, 200, 1, 0) && pa_n == 0);
        t.cam_x = 1100.0f; t.p.x = 1112.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84c = (nh == 1 && MH_IS(0, 140, 152, 1, 0) && pa_n == 1 && pa[0].dir == 0 &&
                    pa[0].sx == 212 && pa[0].sy == 128);
        t.cam_x = 1900.0f; t.p.x = 1912.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84d = (nh == 2 && MH_IS(0, 228, 162, 0, 1) && MH_IS(1, 156, 200, 1, 0) && pa_n == 0);
        t.cam_x = 2300.0f; t.p.x = 2312.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84e = (nh == 2 && MH_IS(0, 60, 200, 1, 0) && MH_IS(1, 108, 136, 2, 0) &&
                    pa_n == 1 && pa[0].dir == 0 && pa[0].sx == 148 && pa[0].sy == 96);
        t.cam_x = 3200.0f; t.p.x = 3212.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84f = (nh == 4 && MH_IS(0, 208, 98, 0, 1) && MH_IS(1, 8, 152, 1, 0) &&
                    MH_IS(2, 152, 152, 1, 0) && MH_IS(3, 72, 120, 2, 0) && pa_n == 0);
        t.cam_x = 4100.0f; t.p.x = 4112.0f; t.p.y = 192.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84g = (nh == 2 && MH_IS(0, 172, 162, 0, 1) && MH_IS(1, 100, 200, 1, 0) && pa_n == 0);
        t.cam_x = 4300.0f; t.p.x = 4312.0f;
        pa_n = devmenu_pipe_arrows(&t, pa, 8);
        nh = devmenu_maze_hints(&t, h, 32);
        int o84h = (nh == 2 && MH_IS(0, 60, 200, 1, 0) && MH_IS(1, 252, 152, 1, 0) && pa_n == 0);

        /* 8-4 underwater tunnel: right arrows to the sideways exit pipe col 68 */
        memset(&t, 0, sizeof(t)); game_init(&t); game_start(&t, 0, 8, 4); step(&t, zin, 125);
        memset(t.enemies, 0, sizeof(t.enemies)); t.nspawns = 0; t.nfrenzy = 0;
        t.p.power = 1; t.p.crouch = 0; t.p.state = 0;
        t.p.x = (float)(228 * 16 + 7); t.p.y = (float)(HUD_H + 6 * 16) - 30.0f;
        t.p.vx = 0.0f; t.p.vy = 0.0f; t.p.on_ground = 1; t.p.ride = 0;
        t.cam_x = t.p.x - 112.0f;
        step(&t, zin, 2);
        memset(&din, 0, sizeof(din)); din.down = true; step(&t, din, 2); din.down = false;
        step(&t, din, 60);
        int in_t = (t.lvl && t.lvl->grid_off == WATER_TUNNEL_LEVEL.grid_off);
        int nh_t0 = devmenu_maze_hints(&t, h, 32);
        int o84t0 = (in_t && nh_t0 == 1 && MH_IS(0, 200, 120, 1, 0));
        t.cam_x = 896.0f;
        int nh_t1 = devmenu_maze_hints(&t, h, 32);
        int o84t1 = (nh_t1 == 1 && MH_IS(0, 72, 120, 1, 0));
        int max_ok = (devmenu_maze_hints(&t, h, 1) == 1 && devmenu_maze_hints(&t, h, 0) == 0);

        /* outside an active level and on a non-maze level nothing is reported */
        t.mode = GM_TITLE;
        int o_title = (devmenu_maze_hints(&t, h, 32) == 0);
        t.mode = GM_PLAY;
        memset(&t, 0, sizeof(t)); game_init(&t); game_start(&t, 1, 1, 1); step(&t, zin, 125);
        int o_11 = (devmenu_maze_hints(&t, h, 32) == 0);

        int ok = o44a && o44b && o44c && o44d && o74a && o74b && o74c && o74d && o74e && o74f && o74g &&
                 o84a && o84b && o84c && o84d && o84e && o84f && o84g && o84h && o84t0 && o84t1 &&
                 o_title && o_11 && max_ok;
        printf("TEST dev menu maze hints: 4-4=%d%d%d%d 7-4=%d%d%d%d%d%d%d "
               "8-4=a%d b%d c%d d%d e%d f%d g%d h%d tunnel=%d%d title=%d 1-1=%d cap=%d ok=%d\n",
               o44a, o44b, o44c, o44d,
               o74a, o74b, o74c, o74d, o74e, o74f, o74g,
               o84a, o84b, o84c, o84d, o84e, o84f, o84g, o84h, o84t0, o84t1, o_title, o_11,
               max_ok, ok);
        if (ok) pass++; else fail++;
#undef MH_IS
    }

    /* ---- "time of day" palettes per level (original GetAreaPalette 1411, GetBackgroundColor
     *      1435, GetAlternatePalette1 1482, ColorRotation 1958): base palette of the area type,
     *      then the level's BackgroundColorCtrl (4 = black backdrop: 3-3/6-1/6-2; 5 = DaySnow:
     *      5-1/5-2/7-1; 6 = NightSnow: 3-1/3-2 and the night cloud area; 7 = CastlePaletteData:
     *      6-3) and AreaStyle 1 (MushroomPaletteData: 4-3); BG palette 3 cycles its second colour
     *      27/27/27/17/07/17 every 8 frames.  Expected strings: BG palettes 0..3 (16 bytes) +
     *      sprite palettes 1..3 (12 bytes), taken from FCEUX captures of the original ROM. ---- */
    {
        static const char *EXP[32] = {
"22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 1-1 */
            "0f291a090f3c1c0f0f30211c0f27171c0f1c36170f1630270f0c3c1c", /* 1-2 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 1-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 1-4 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 2-1 */
            "221512250f3a1a0f0f30120f0f27120f0f1030270f1630270f0f3010", /* 2-2 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 2-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 2-4 */
            "0f3000100f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 3-1 */
            "0f3000100f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 3-2 */
            "0f291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 3-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 3-4 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 4-1 */
            "0f291a090f3c1c0f0f30211c0f27171c0f1c36170f1630270f0c3c1c", /* 4-2 */
            "2227160f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 4-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 4-4 */
            "223000100f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 5-1 */
            "223000100f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 5-2 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 5-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 5-4 */
            "0f291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 6-1 */
            "0f291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 6-2 */
            "0f3010000f3010000f3016000f27170f0f1c36170f1630270f003010", /* 6-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 6-4 */
            "223000100f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 7-1 */
            "221512250f3a1a0f0f30120f0f27120f0f1030270f1630270f0f3010", /* 7-2 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 7-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 7-4 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 8-1 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 8-2 */
            "22291a0f0f36170f0f30210f0f27170f0f1a30270f1630270f0f3617", /* 8-3 */
            "0f3010000f3010000f3016000f2717000f1c36170f1630270f003010", /* 8-4 */
        };
        Game t; memset(&t, 0, sizeof(t));
        int ok = 1, bad = -1;
        for (int i = 0; i < 32; i++) {
            t.lvl = &LEVELS[i]; t.tick = 0;
            uint8_t pal[32]; game_area_palette(&t, pal);
            char hex[64]; int n = 0;
            for (int k = 0; k < 16; k++) n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", pal[k]);
            for (int k = 20; k < 32; k++) n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", pal[k]);
            if (strcmp(hex, EXP[i]) != 0) { ok = 0; if (bad < 0) bad = i; }
        }
        /* sub-areas: pipe intro = ground, coin rooms = underground, cloud day = ground,
         * cloud night = NightSnow (the night cloud area's header has BackgroundColorCtrl 6) */
        static const struct { const LevelDef *lv; int like; } SUB[5] = {
            { &PIPE_INTRO_LEVEL, 0 }, { &BONUS_LEVEL, 1 }, { &BONUS_LEVEL_12, 1 },
            { &CLOUD_LEVEL_DAY, 0 }, { &CLOUD_LEVEL_NIGHT, 8 },
        };
        int sub_ok = 1;
        for (int i = 0; i < 5; i++) {
            t.lvl = SUB[i].lv; t.tick = 0;
            uint8_t pal[32]; game_area_palette(&t, pal);
            char hex[64]; int n = 0;
            for (int k = 0; k < 16; k++) n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", pal[k]);
            for (int k = 20; k < 32; k++) n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", pal[k]);
            if (strcmp(hex, EXP[SUB[i].like]) != 0) sub_ok = 0;
        }
        /* ColorRotation: BG palette 3 = Palette3Data[AreaType] with the 2nd colour cycling
         * 27,27,27,17,07,17 every 8 frames (tick / 8 % 6) */
        static const uint8_t ROT[6] = { 0x27, 0x27, 0x27, 0x17, 0x07, 0x17 };
        static const struct { int level; uint8_t c2, c3; } ROTLV[6] = {
            { 0, 0x17, 0x0F },  /* 1-1: ground */
            { 5, 0x12, 0x0F },  /* 2-2: water */
            { 1, 0x17, 0x1C },  /* 1-2: underground */
            { 3, 0x17, 0x00 },  /* 1-4: castle */
            { 21, 0x17, 0x0F }, /* 6-3: CastlePaletteData, but AreaType 1 supplies palette 3 */
            { 8, 0x17, 0x0F },  /* 3-1: NightSnow, palette 3 unchanged */
        };
        int rot_ok = 1;
        for (int i = 0; i < 6; i++) {
            t.lvl = &LEVELS[ROTLV[i].level];
            for (int ph = 0; ph < 12; ph++) {
                t.tick = ph * 8;
                uint8_t pal[32]; game_area_palette(&t, pal);
                if (pal[12] != 0x0F || pal[13] != ROT[ph % 6] || pal[14] != ROTLV[i].c2 || pal[15] != ROTLV[i].c3)
                    rot_ok = 0;
            }
        }
        int ok_all = ok && sub_ok && rot_ok;
        printf("TEST time-of-day palettes: levels=%d(bad=%d) subareas=%d rotation=%d ok=%d\n",
               ok, bad, sub_ok, rot_ok, ok_all);
        if (ok_all) pass++; else fail++;
    }

    /* ---- hanging pipes (5-1 col 156, 6-2 cols 32/62/111/167, 8-4 col 152 on a hard block):
     *      ENT_PIPE marks only rows that really carry pipe art ($10..$15 top/body, $61 bottom
     *      lip), so the air under a pipe hanging in mid-air stays open (previously every row
     *      below the pipe down to the ground was CT_PIPE: an invisible wall); Mario can walk
     *      under the 5-1 pipe on the ground.  Ground pipes still cover their whole stack and
     *      the hard block under the 8-4 pipe stays solid. ---- */
    {
        Game g; GameInput none, right; memset(&none, 0, sizeof(none)); memset(&right, 0, sizeof(right));
        right.right = true;
        static const struct { int w, l, c, top, bot; } HANG[5] = {
            { 5, 1, 156, 5, 7 }, { 6, 2, 32, 4, 6 }, { 6, 2, 62, 5, 7 },
            { 6, 2, 111, 4, 7 }, { 6, 2, 167, 4, 7 },
        };
        int solid_ok = 1, open_ok = 1;
        for (int k = 0; k < 5; k++) {
            memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, HANG[k].w, HANG[k].l); step(&g, none, 125);
            for (int r = HANG[k].top; r <= HANG[k].bot; r++)
                if (!game_cell_solid(&g, HANG[k].c, r) || !game_cell_solid(&g, HANG[k].c + 1, r)) solid_ok = 0;
            for (int r = HANG[k].bot + 1; r <= 10; r++)
                if (game_cell_solid(&g, HANG[k].c, r) || game_cell_solid(&g, HANG[k].c + 1, r)) open_ok = 0;
        }
        /* 8-4 col 152: pipe rows 4..6 on a hard block $62 at row 7; 4-4 col 40: pipe rows 8..10
         * on the hard-block floor (row 11) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 8, 4); step(&g, none, 125);
        if (!game_cell_solid(&g, 152, 4) || !game_cell_solid(&g, 152, 6) || !game_cell_solid(&g, 153, 7) ||
            game_cell_solid(&g, 152, 8) || game_cell_solid(&g, 153, 10)) open_ok = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 4, 4); step(&g, none, 125);
        if (!game_cell_solid(&g, 40, 8) || !game_cell_solid(&g, 40, 10) || !game_cell_solid(&g, 40, 11)) solid_ok = 0;
        /* ground pipes: 1-1 col 28 rows 9..10, 5-1 col 44 rows 8..10; the ground below stays ground */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        if (!game_cell_solid(&g, 28, 9) || !game_cell_solid(&g, 29, 10) || !game_cell_solid(&g, 28, 11) ||
            g.cell[cell_ix(28, 11)] == CT_PIPE) solid_ok = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        if (!game_cell_solid(&g, 44, 8) || !game_cell_solid(&g, 45, 10) || !game_cell_solid(&g, 44, 11)) solid_ok = 0;
        /* walk under the hanging pipes on the ground:
         *   5-1 col 156 (x = 2496..2528, bottom lip row 7 -> screen y 160, ground top 208): start
         *       in the gap after the pit (col 155, x = 2484) and run right under the pipe until
         *       the cannon at col 159 (x = 2544, solid) stops Mario (x ~ 2532);
         *   6-2 col 32 (x = 512..544, bottom lip row 6 -> screen y 144): start at col 30
         *       (x = 482) between the ground pipe at col 28 and the hanging pipe and run right
         *       under it until the ground pipe at col 35 stops Mario (x ~ 548). */
        static const struct { int w, l; float x0, y_ground, cam, x_min; } WALK[2] = {
            { 5, 1, 2484.0f, 208.0f, 2400.0f, 2530.0f },
            { 6, 2, 482.0f, 208.0f, 450.0f, 546.0f },
        };
        int walk_ok = 1;
        for (int k = 0; k < 2; k++) {
            for (int big = 0; big < 2; big++) {
                float y0 = WALK[k].y_ground - (big ? 30.0f : 16.0f);
                memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, WALK[k].w, WALK[k].l); step(&g, none, 125);
                g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); /* piranha plants under the pipes */
                g.ncannons = 0; /* no cannon fire while walking under the pipe */
                g.p.x = WALK[k].x0; g.p.y = y0; g.p.vx = 0.0f; g.p.vy = 0.0f;
                g.p.power = big; g.p.crouch = 0; g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0;
                g.p.star_timer = 0; g.p.invuln = 0; g.p.behind_bg = 0;
                g.cam_x = WALK[k].cam;
                float min_y = y0, max_y = y0, max_x = g.p.x;
                for (int f = 0; f < 140; f++) {
                    game_tick(&g, right);
                    if (g.p.y < min_y) min_y = g.p.y;
                    if (g.p.y > max_y) max_y = g.p.y;
                    if (g.p.x > max_x) max_x = g.p.x;
                }
                if (!(max_x > WALK[k].x_min && g.mode == GM_PLAY && !g.p.dead &&
                      max_y == min_y && fabsf(g.p.y - y0) < 0.01f))
                    walk_ok = 0;
            }
        }
        int ok = solid_ok && open_ok && walk_ok;
        printf("TEST hanging pipes: solid=%d open=%d walk_under=%d ok=%d\n", solid_ok, open_ok, walk_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Bullet Bill cannons (BulletBillCannon 4095 / ProcessCannons 6763 / BulletBillHandler
     *      6824): the cannon art $64/$65/$66 is solid in the original block buffer
     *      (BlockBuffLowBounds palette 1 >= $51), so Mario bumps into cannons and can jump on
     *      top of them; the area's cannons decode into the 6-slot Cannon ring and fire Bullet
     *      Bills ($33) from enemy slots 0..2 at 1.5 px/frame toward the player, 10 frames
     *      behind the background; a Bullet Bill is stomped for 200 points, hurts on side
     *      contact, ignores fireballs and sliding shells and is stunned by the star ---- */
    {
        Game g; GameInput none, right; memset(&none, 0, sizeof(none)); memset(&right, 0, sizeof(right));
        right.right = true;
        /* (a) cannon objects per level: 5-1 x3, 5-2 x2, 7-1 x13, 8-2 x10, 8-3 x3; world X =
         *     col*16, Y = row*16 + 32; the cannon metatiles $64/$65/$66 are solid */
        static const struct { int w, l, n; } CAN[5] = {
            { 5, 1, 3 }, { 5, 2, 2 }, { 7, 1, 13 }, { 8, 2, 10 }, { 8, 3, 3 },
        };
        int data_ok = 1;
        for (int k = 0; k < 5; k++) {
            memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, CAN[k].w, CAN[k].l); step(&g, none, 125);
            if (g.ncannons != CAN[k].n) data_ok = 0;
            for (int i = 0; i < g.ncannons; i++) {
                const CannonDef *cd = &g.cannon_defs[i];
                if (cd->x != (int)cd->col * 16 || cd->y != (int)cd->row * 16 + 32) data_ok = 0;
            }
        }
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        if (g.grid[cell_ix(111, 9)] != 0x64 || g.grid[cell_ix(111, 10)] != 0x65 ||
            !game_cell_solid(&g, 111, 9) || !game_cell_solid(&g, 111, 10) ||
            !game_cell_solid(&g, 159, 9) || !game_cell_solid(&g, 170, 10) ||
            game_cell_solid(&g, 112, 9) || game_cell_solid(&g, 112, 10)) data_ok = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 2); step(&g, none, 125);
        if (!game_cell_solid(&g, 17, 5) || !game_cell_solid(&g, 17, 6)) data_ok = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 7, 1); step(&g, none, 125);
        if (!game_cell_solid(&g, 28, 8) || !game_cell_solid(&g, 28, 9) || !game_cell_solid(&g, 28, 10) ||
            !game_cell_solid(&g, 46, 8) || !game_cell_solid(&g, 46, 10) || g.grid[cell_ix(46, 10)] != 0x66) data_ok = 0;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 8, 2); step(&g, none, 125);
        if (!game_cell_solid(&g, 125, 8) || !game_cell_solid(&g, 125, 9) || !game_cell_solid(&g, 125, 10) ||
            g.grid[cell_ix(125, 10)] != 0x66 || !game_cell_solid(&g, 119, 6)) data_ok = 0;
        /* (b) stand on top of a cannon: 5-1 col 111 rows 9..10, top at screen y 176 -> small
         *     Mario p.y 160, big Mario p.y 146; walking into it stops at x = 1776 - 12 = 1764 */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        g.nspawns = 0; g.ncannons = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 1680.0f;
        g.p.x = 1778.0f; g.p.y = 160.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 0; g.p.crouch = 0;
        g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        int stand_ok = 1;
        for (int f = 0; f < 10; f++) {
            game_tick(&g, none);
            if (!(g.p.on_ground == 1 && g.p.y == 160.0f && !g.p.dead && g.mode == GM_PLAY)) stand_ok = 0;
        }
        g.p.power = 1; g.p.y = 146.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        for (int f = 0; f < 10; f++) {
            game_tick(&g, none);
            if (!(g.p.on_ground == 1 && g.p.y == 146.0f && !g.p.dead && g.mode == GM_PLAY)) stand_ok = 0;
        }
        g.p.power = 0; g.p.x = 1740.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
        g.cam_x = 1680.0f;
        float maxw = g.p.x;
        for (int f = 0; f < 80; f++) {
            game_tick(&g, right);
            if (g.p.x > maxw) maxw = g.p.x;
            if (!(g.p.y == 192.0f && g.p.on_ground == 1)) stand_ok = 0;
        }
        if (!(maxw > 1750.0f && maxw <= 1764.01f && g.p.x == 1764.0f && !g.p.dead)) stand_ok = 0;
        /* (c) 7-1 has 13 cannons: the 6-entry ring is overwritten in Cannon_Offset order and
         *     ends up holding the last six decoded cannons (cols 64, 68, 104, 122, 146, 146) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 7, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        static const float RCAM[10] = { 0.0f, 100.0f, 230.0f, 390.0f, 550.0f, 680.0f, 740.0f, 1320.0f, 1610.0f, 2000.0f };
        for (int k = 0; k < 10; k++) {
            g.cam_x = RCAM[k]; g.p.x = RCAM[k] + 60.0f; g.p.y = 40.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
            g.p.on_ground = 0; g.p.star_timer = 250; g.p.dead = 0; g.p.state = 0;
            game_tick(&g, none);
        }
        int ring_ok = (g.next_cannon == 13 && g.cannon_offset == 1);
        static const struct { int x, y; } RING[6] = {
            { 146 * 16, 192 }, /* slot 0: 13th decode (col 146 row 10) */
            { 64 * 16, 112 },  /* slot 1: 8th (col 64 row 5) */
            { 68 * 16, 176 },  /* slot 2: 9th */
            { 104 * 16, 176 }, /* slot 3: 10th */
            { 122 * 16, 176 }, /* slot 4: 11th */
            { 146 * 16, 160 }, /* slot 5: 12th (col 146 row 8) */
        };
        for (int i = 0; i < 6; i++)
            if (!g.cannons[i].active || g.cannons[i].x != RING[i].x || g.cannons[i].y != RING[i].y)
                ring_ok = 0;
        /* (d) firing in 5-1: cam 1525 keeps the cannon at col 111 (x 1776) just inside the right
         *     screen edge (1755..1780).  The spawn frame leaves a state-0 bill at X = 1776,
         *     Y = Cannon_Y - 8 = 168; the next frame turns it toward the player (left: dir -1,
         *     X_Speed $e8 = -1.5 px/frame), plays Sfx_Blast (SND_FIREWORKS), sets the 10-frame
         *     behind-background timer and moves it to 1774.5; it then flies -1.5 px/frame. */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.cam_x = 1525.0f; g.p.x = 1600.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f;
        g.p.power = 0; g.p.crouch = 0; g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0;
        g.p.star_timer = 0; g.p.invuln = 0;
        int spawn_f = -1, bslot = -1;
        for (int f = 0; f < 300 && spawn_f < 0; f++) {
            g.cam_x = 1525.0f; g.p.x = 1600.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            game_tick(&g, none);
            for (int s = 0; s < 3; s++)
                if (g.enemies[s].active && g.enemies[s].type == EN_BULLET) { spawn_f = f; bslot = s; }
        }
        int fire_ok = (spawn_f >= 0 && bslot >= 0);
        if (fire_ok) {
            Enemy *b = &g.enemies[bslot];
            if (!(b->state == 0 && b->x == 1776.0f && b->y == 168.0f && b->timer == 0 && b->pal == 3 &&
                  b->w == 16 && b->h == 24 && b->fireproof)) fire_ok = 0;
            int sfx0 = g.sfx_count;
            g.cam_x = 1525.0f; g.p.x = 1600.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            game_tick(&g, none);
            if (!(b->state == 1 && b->dir == -1 && b->vx == -1.5f && b->timer == 10 &&
                  b->x == 1774.5f && b->y == 168.0f && g.last_sfx == SND_FIREWORKS &&
                  g.sfx_count > sfx0)) fire_ok = 0;
            for (int f = 0; f < 10; f++) {
                g.cam_x = 1525.0f; g.p.x = 1600.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
                game_tick(&g, none);
            }
            if (!(b->x == 1759.5f && b->y == 168.0f && b->timer == 0 && b->state == 1)) fire_ok = 0;
        }
        /* (e) player too close to the cannon ((low(EnemyX - PlayerX) + $28 + carry) < $50):
         *     bullets are still created (state 0) but killed on their activation frame, no
         *     Sfx_Blast and no flying bill ever appears.  5-1 cam 1650, player at x 1760 right
         *     next to the cannon at 1776 (distance 18). */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 1760.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 0; g.p.crouch = 0;
        g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        int close_ok = 1, seen0 = 0, seen1 = 0;
        int sfx_before = g.sfx_count;
        for (int f = 0; f < 240; f++) {
            g.cam_x = 1650.0f; g.p.x = 1760.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            game_tick(&g, none);
            for (int s = 0; s < 3; s++)
                if (g.enemies[s].active && g.enemies[s].type == EN_BULLET) {
                    if (g.enemies[s].state == 0) seen0++;
                    else seen1++;
                }
        }
        if (!(seen0 > 0 && seen1 == 0 && g.sfx_count == sfx_before && g.last_sfx != SND_FIREWORKS)) close_ok = 0;
        /* (f) a bill left of the player flies right (MovingDir 1 / $18 = +1.5 px/frame):
         *     5-1 cam 1710, player at x 1820 to the right of the cannon at 1776 */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 5, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        g.p.x = 1820.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 0; g.p.crouch = 0;
        g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        int rsp_f = -1, rslot = -1;
        for (int f = 0; f < 300 && rsp_f < 0; f++) {
            g.cam_x = 1710.0f; g.p.x = 1820.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            game_tick(&g, none);
            for (int s = 0; s < 3; s++)
                if (g.enemies[s].active && g.enemies[s].type == EN_BULLET) { rsp_f = f; rslot = s; }
        }
        int right_ok = (rsp_f >= 0 && rslot >= 0);
        if (right_ok) {
            Enemy *b = &g.enemies[rslot];
            g.cam_x = 1710.0f; g.p.x = 1820.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.on_ground = 1;
            game_tick(&g, none);
            if (!(b->state == 1 && b->dir == 1 && b->vx == 1.5f && b->x == 1777.5f && b->y == 168.0f))
                right_ok = 0;
        }
        /* (g) stomping a Bullet Bill: 200 points floatey (control 2, paid 5 frames later, not
         *     in the stomp chain), Sfx_EnemyStomp, state 2 + upside, Y -= 2, X speed cleared,
         *     falls straight down and vanishes below the screen.  Bullet box SmallBBox $09
         *     [X+3,X+13] x [Y+14,Y+20]; 1-1 ground at x = 120, bill at (120, 168). */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        Enemy *b = place_bullet(&g, 120.0f, 168.0f);
        b->vx = 0.0f;
        g.p.x = 119.0f; g.p.y = 166.0f; g.p.vx = 0.0f; g.p.vy = 3.0f; g.p.power = 0; g.p.crouch = 0;
        g.p.on_ground = 0; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        g.cam_x = 0.0f;
        int sc0 = g.score[0], kl0 = g.stat_enemies_killed, sfx0 = g.sfx_count;
        g.tick = 100;
        game_tick(&g, none);
        Popup *fl = NULL;
        for (int i = 0; i < MAX_POPUPS; i++)
            if (g.popups[i].active && g.popups[i].kind == 5 && g.popups[i].value == 2) fl = &g.popups[i];
        int stomp_ok = (b->state == 2 && b->upside == 1 && b->vx == 0.0f && b->vy == 0.0f &&
                        b->y == 166.0f && b->y_pos == 166 && g.stat_enemies_killed == kl0 + 1 &&
                        g.last_sfx == SND_STOMP && g.sfx_count == sfx0 + 1 && g.score[0] == sc0 &&
                        fl != NULL && g.stomp_chain == 0 && g.p.vy < -4.0f && g.p.on_ground == 0 &&
                        g.p.dead == 0 && g.mode == GM_PLAY);
        for (int f = 0; f < 5; f++) { hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none); }
        if (g.score[0] != sc0 + 200) stomp_ok = 0;
        int bf = -1, bx_ok = 1, by_ok = 1;
        float yprev = b->y;
        for (int f = 0; f < 160 && bf < 0; f++) {
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!b->active) { bf = f; break; }
            if (b->x != 120.0f) bx_ok = 0;
            if (b->y <= yprev) by_ok = 0;
            yprev = b->y;
        }
        if (bf < 0 || !bx_ok || !by_ok) stomp_ok = 0;
        /* (h) side contact hurts: big Mario standing on the ground overlaps the bill's box
         *     (big box y 178..208 vs bill box 182..188) and is not falling -> shrinks with
         *     injury invincibility while the bill flies on */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        b = place_bullet(&g, 120.0f, 168.0f); b->vx = 0.0f;
        g.p.x = 120.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 1; g.p.crouch = 0;
        g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        g.cam_x = 0.0f; g.tick = 100;
        game_tick(&g, none);
        int hurt_ok = (g.p.power == 0 && g.p.state == 1 && g.p.invuln > 0 && !g.p.dead &&
                       g.mode == GM_PLAY && g.p.y == 192.0f && b->state == 1 && b->active);
        /* small rising Mario touching the bill from below/side is killed (not falling and
         * Player_Y_Position + 12 >= Enemy_Y_Position) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        b = place_bullet(&g, 120.0f, 168.0f); b->vx = 0.0f;
        g.p.x = 119.0f; g.p.y = 176.0f; g.p.vx = 0.0f; g.p.vy = -2.0f; g.p.power = 0; g.p.crouch = 0;
        g.p.on_ground = 0; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        g.cam_x = 0.0f; g.tick = 100;
        game_tick(&g, none);
        int death_ok = (g.p.dead == 1 && g.mode == GM_DEAD && b->state == 1 && b->active);
        /* (i) fireballs: SmallBBox $09 hit, the bill survives and the fireball explodes
         *     silently (HandleEnemyFBallCol leaves identifiers >= $15: no points, no smack) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        b = place_bullet(&g, 120.0f, 168.0f); b->vx = 0.0f;
        g.p.x = 60.0f; g.p.y = 192.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 0; g.p.on_ground = 1;
        g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 0; g.p.invuln = 0;
        g.cam_x = 0.0f; g.tick = 100;
        sc0 = g.score[0];
        g.fireballs[0].active = true; g.fireballs[0].explode = 0;
        g.fireballs[0].x = 120.0f; g.fireballs[0].y = 176.0f; g.fireballs[0].vx = 0.0f; g.fireballs[0].vy = 0.0f;
        g.fireballs[0].timer = 100; g.fireballs[0].bounces = 0;
        game_tick(&g, none);
        int fb_ok = (b->active && b->state == 1 && g.score[0] == sc0 &&
                     g.fireballs[0].explode == 6 && g.last_sfx != SND_KICK &&
                     g.stat_enemies_killed == 0);
        /* (j) star Mario knocks the bill out: ShellOrBlockDefeat -> SetStun: 200 points,
         *     Sfx_EnemySmack, state 2 + upside, Y -= 2 (166), Y_Speed -3, X_Speed +1 px/frame
         *     away from the player (player at x 120 -> away right); it drifts and falls */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        b = place_bullet(&g, 120.0f, 168.0f); b->vx = 0.0f;
        g.p.x = 120.0f; g.p.y = 178.0f; g.p.vx = 0.0f; g.p.vy = 0.0f; g.p.power = 1; g.p.crouch = 0;
        g.p.on_ground = 1; g.p.ride = 0; g.p.state = 0; g.p.dead = 0; g.p.star_timer = 100; g.p.invuln = 0;
        g.cam_x = 0.0f; g.tick = 100;
        sc0 = g.score[0];
        game_tick(&g, none);
        int star_ok = (b->state == 2 && b->upside == 1 && b->vy == -3.0f && b->vx == 1.0f &&
                       b->dir == 1 && b->y == 166.0f && g.score[0] == sc0 + 200 &&
                       g.stat_enemies_killed == 1 && g.last_sfx == SND_KICK &&
                       g.p.power == 1 && !g.p.dead);
        float x0 = b->x, y0b = b->y;
        int drift_ok = 1, fallf = -1;
        for (int f = 0; f < 200; f++) {
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!b->active) { fallf = f; break; }
            if (f == 5 && !(b->x == x0 + 6.0f && b->y < y0b)) drift_ok = 0;
        }
        if (fallf < 0 || !drift_ok) star_ok = 0;
        /* (k) sliding shells ignore Bullet Bills (EnemiesCollision skips identifiers >= $15) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 1, 1); step(&g, none, 125);
        b = place_bullet(&g, 120.0f, 168.0f); b->vx = 0.0f;
        Enemy *sh = &g.enemies[2];
        sh->active = true; sh->type = EN_KOOPA_GREEN; sh->state = 4; sh->x = 112.0f; sh->y = 176.0f;
        sh->w = 14; sh->h = 14; sh->vx = 0.0f; sh->dir = 1; sh->pal = 1;
        hover_cam(&g, 0.0f, 40.0f); g.tick = 100;
        sc0 = g.score[0];
        game_tick(&g, none);
        int shell_ok = (b->state == 1 && b->active && g.score[0] == sc0 && sh->state == 4);
        int ok = data_ok && stand_ok && ring_ok && fire_ok && close_ok && right_ok &&
                 stomp_ok && hurt_ok && death_ok && fb_ok && star_ok && shell_ok;
        printf("TEST Bullet Bill cannons: data=%d stand=%d ring=%d fire=%d close=%d right=%d "
               "stomp=%d hurt=%d death=%d fireball=%d star=%d shell=%d ok=%d\n",
               data_ok, stand_ok, ring_ok, fire_ok, close_ok, right_ok, stomp_ok, hurt_ok,
               death_ok, fb_ok, star_ok, shell_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Bowser hammers (BowserControl -> HammerChk 10215-10224): from World 6 on
     *      (WorldNumber >= World6: 6-4, 7-4, 8-4) Bowser tries to spawn a hammer
     *      (SpawnHammerObj) on every fourth FrameCounter frame while his EnemyFrameTimer is
     *      expired; it appears above his head at X+2 / Y-10, follows him for the 14-frame
     *      wind-up and then flies off in his MovingDir (+/-1 px/frame, Y_Speed -2, gravity
     *      $10 / max 4).  Worlds 1-5 never throw hammers.  ChkFireB (10240): worlds 6-7 do
     *      not breathe fire, world 8 does (worlds 1-5 covered by the 1-4 tests) ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        static const int BX[8] = { 2160, 2160, 2160, 2672, 2160, 2160, 3184, 4720 };
        int early_ok = 1, throw_ok = 1, fire_ok = 1;
        /* worlds 1 and 5: no hammer owned by Bowser during 500 frames */
        for (int wk = 0; wk < 2; wk++) {
            int w = wk ? 5 : 1;
            memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, w, 4); step(&g, none, 125);
            float cam = (float)BX[w - 1] - 128.0f, px = cam + 50.0f;
            Enemy *bow = NULL;
            for (int f = 0; f < 40 && !bow; f++) {
                hover_cam(&g, cam, px); game_tick(&g, none);
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER && g.enemies[i].state == 0) { bow = &g.enemies[i]; break; }
            }
            if (!bow) { early_ok = 0; continue; }
            int bi = (int)(bow - g.enemies);
            for (int f = 0; f < 500; f++) {
                hover_cam(&g, cam, px); game_tick(&g, none);
                for (int k = 0; k < 9; k++) if (g.hammers[k].active && g.hammers[k].owner == bi) early_ok = 0;
            }
        }
        /* worlds 6, 7, 8: a hammer appears above Bowser's head, follows him during the
         * wind-up, then is released along his moving direction and flies up/horizontally */
        int flames_67 = 0, mouth_flame8 = 0;
        for (int wk = 6; wk <= 8; wk++) {
            memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, wk, 4); step(&g, none, 125);
            float cam = (float)BX[wk - 1] - 128.0f, px = cam + 50.0f;
            Enemy *bow = NULL;
            for (int f = 0; f < 40 && !bow; f++) {
                hover_cam(&g, cam, px); game_tick(&g, none);
                for (int i = 0; i < MAX_ENEMIES; i++)
                    if (g.enemies[i].active && g.enemies[i].type == EN_BOWSER && g.enemies[i].state == 0) { bow = &g.enemies[i]; break; }
            }
            if (!bow) { throw_ok = 0; continue; }
            int bi = (int)(bow - g.enemies);
            int hk = -1, spawn_ok = 0, windup_ok = 1, release_ok = 0, flight_ok = 0, prev_state = -1;
            int vxr = 0; float relx = 0, rely = 0;
            for (int f = 0; f < 700; f++) {
                hover_cam(&g, cam, px); game_tick(&g, none);
                for (int i = 0; i < MAX_ENEMIES; i++) {
                    Enemy *fe = &g.enemies[i];
                    if (!fe->active || fe->type != EN_BOWSER_FIRE) continue;
                    if (wk < 8) flames_67++;
                    else if (fe->x < bow->x - 10.0f) mouth_flame8 = 1;
                }
                if (flight_ok) continue;
                for (int k = 0; k < 9; k++) {
                    Hammer *h = &g.hammers[k];
                    if (!h->active || h->owner != bi) continue;
                    if (hk < 0) {
                        /* first frame the hammer exists: after its wind-up step, state 0x0f,
                         * positioned at Bowser's X+2 / Y-10 */
                        hk = k;
                        spawn_ok = (h->state == 0x0f && h->x == (float)((int)floorf(bow->x) + 2) &&
                                    h->y == (float)((int)floorf(bow->y) - 10));
                    } else if (k == hk) {
                        if (h->state > 2) {
                            if (h->x != (float)((int)floorf(bow->x) + 2) ||
                                h->y != (float)((int)floorf(bow->y) - 10)) windup_ok = 0;
                        } else if (h->state == 1 && prev_state == 2) {
                            /* release frame: state 1, X_Speed from Bowser's MovingDir, Y_Speed = -2 */
                            vxr = h->vx_raw; relx = h->x; rely = h->y;
                            release_ok = (h->y_speed == -2 && h->x == (float)((int)floorf(bow->x) + 2) &&
                                          vxr == ((bow->dir > 0) ? 0x10 : 0xf0));
                        } else if (h->state == 1 && release_ok) {
                            /* next flight frame: +/-1 px horizontally, rises by 2 px (Y_Speed -2) */
                            float want = relx + ((vxr >= 0x80) ? -1.0f : 1.0f);
                            if (h->x == want && h->y == rely - 2.0f) flight_ok = 1;
                        }
                        prev_state = h->state;
                    }
                }
            }
            if (!(spawn_ok && windup_ok && release_ok && flight_ok)) throw_ok = 0;
        }
        fire_ok = (flames_67 == 0 && mouth_flame8);
        int ok = early_ok && throw_ok && fire_ok;
        printf("TEST Bowser hammers: no_early=%d throw=%d fire_worlds=%d(flames67=%d mouth8=%d) ok=%d\n",
               early_ok, throw_ok, fire_ok, flames_67, mouth_flame8, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Hammer Bro records (enemy stream identifier $05 -> EN_HAMMER): 3-1 x2, 5-2 x4,
     *      7-1 x3 (+1 hard-only at 1376,112), 8-3 x8, 8-4 x1.  InitHammerBro (8188): 16x24
     *      sprite at the record X and JSON y + 8 (orig Enemy_Y_Position = e->y), palette 1,
     *      EnemyIntervalTimer = HBroWalkingTimerData $80 (normal) / $50 (hard), MovingDir left;
     *      the spawn frame already runs HammerBroJumpCode because HammerBroJumpTimer starts
     *      at 0: Y >= $80 jumps at $fa (-6), the first jump length is $20. ---- */
    {
        /* 7-1 always runs in SecondaryHardMode (worlds 6-8): its hard-only record (1376,112)
         * is part of the stream there */
        static const struct { int w, l, n; int x[8], y[8]; } EXP[5] = {
            { 3, 1, 2, { 1808, 1856 }, { 112, 176 } },
            { 5, 2, 4, { 736, 1296, 1920, 1984 }, { 128, 96, 112, 48 } },
            { 7, 1, 4, { 1344, 2160, 2192, 1376 }, { 176, 176, 112, 112 } },
            { 8, 3, 8, { 1008, 1040, 1872, 1904, 2336, 2544, 2832, 2960 }, { 176, 112, 112, 176, 176, 176, 176, 176 } },
            { 8, 4, 1, { 4368 }, { 176 } },
        };
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        int data_ok = 1;
        for (int k = 0; k < 5; k++) {
            memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, EXP[k].w, EXP[k].l); step(&g, none, 125);
            int cnt = 0;
            for (int i = 0; i < g.nspawns; i++) {
                const EnemyDef *d = &g.spawns[i];
                if (d->type != EN_HAMMER) continue;
                int x = (int)d->xlo | ((int)d->xhi << 8);
                if (cnt >= EXP[k].n || x != EXP[k].x[cnt] || (int)d->y != EXP[k].y[cnt]) data_ok = 0;
                cnt++;
            }
            if (cnt != EXP[k].n) data_ok = 0;
        }
        int hard_rec_ok = data_ok; /* the hard-only 7-1 record is verified in the table above */
        /* spawn state in 3-1, normal and hard mode */
        int spawn_ok = 1, hard_sp_ok = 1;
        for (int hm = 0; hm < 2; hm++) {
            memset(&g, 0, sizeof(g)); game_init(&g);
            if (hm) g.hard_mode = 1;
            game_start(&g, 1, 3, 1); step(&g, none, 125);
            filter_spawns(&g, EN_HAMMER, EN_HAMMER);
            hover_cam(&g, 1560.0f, 1650.0f); /* right edge + 48 reaches 1808..1864 x both records */
            game_tick(&g, none);
            Enemy *e0 = NULL, *e1 = NULL; int cnt = 0;
            for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active && g.enemies[i].type == EN_HAMMER) {
                cnt++;
                if (fabsf(g.enemies[i].base_x - 1808.0f) < 0.01f) e0 = &g.enemies[i];
                if (fabsf(g.enemies[i].base_x - 1856.0f) < 0.01f) e1 = &g.enemies[i];
            }
            if (cnt != 2 || !e0 || !e1) { spawn_ok = 0; hard_sp_ok = 0; continue; }
            int common = (e0->w == 16 && e0->h == 24 && e0->pal == 1 && !e0->fireproof &&
                          e1->w == 16 && e1->h == 24 && e1->pal == 1 &&
                          e0->base_y == 144.0f && e1->base_y == 208.0f &&
                          e0->dir == -1 && e1->dir == -1 &&
                          (e0->hb_flags & 1) && (e1->hb_flags & 1) &&
                          e0->hb_jump_len == 32 && e1->hb_jump_len == 32 &&
                          e0->hb_jump_timer >= 192 && e0->hb_jump_timer <= 255 &&
                          e1->hb_jump_timer >= 192 && e1->hb_jump_timer <= 255 &&
                          e1->y == 178.0f && e1->y_speed == -6);
            if (hm) {
                if (!(common && e0->timer == 0x50 && e1->timer == 0x50)) hard_sp_ok = 0;
            } else {
                if (!(common && e0->timer == 0x80 && e1->timer == 0x80 &&
                      (e0->y == 114.0f || e0->y == 117.0f) &&
                      (e0->y_speed == -6 || e0->y_speed == -3))) spawn_ok = 0;
                if (e0->x != 1807.75f || e1->x != 1855.75f) spawn_ok = 0; /* tick 126: bit 6 set -> -0.25 */
            }
        }
        int ok = data_ok && hard_rec_ok && spawn_ok && hard_sp_ok;
        printf("TEST Hammer Bro records/spawn: data=%d hard_rec=%d spawn=%d hard_spawn=%d ok=%d\n",
               data_ok, hard_rec_ok, spawn_ok, hard_sp_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Hammer Bro movement: ProcHammerBro / HammerBroJumpCode / MoveHammerBroXDir /
     *      HammerBroBGColl / DoEnemySideCheck / HammerThrowTmrData / SpawnHammerObj ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        /* (a) jump from the ground (Y >= $80): speed -6, jump length $20, timer 192..255 */
        Enemy *e = place_hb(&g, 120.0f, 184.0f);
        hover_cam(&g, 0.0f, 40.0f);
        g.tick = 0;
        game_tick(&g, none);
        int a_ok = (e->y == 178.0f && e->y_speed == -6 && e->y_pos == 178 && e->y_force == 61 &&
                    e->x == 120.25f && e->vx == 0.25f && e->dir == -1 &&
                    e->hb_flags == 1 && e->hb_jump_len == 32 &&
                    e->hb_jump_timer >= 192 && e->hb_jump_timer <= 255);
        /* (b) jump from a high platform (Y < $70): speed -3; mask $00 = 1 */
        g.cell[cell_ix(8, 4)] = CT_SOLID;
        e = place_hb(&g, 120.0f, 72.0f);
        hover_cam(&g, 0.0f, 40.0f);
        g.tick = 0;
        game_tick(&g, none);
        int b_ok = (e->y == 69.0f && e->y_speed == -3 && e->hb_flags == 1 && e->hb_jump_len == 32 &&
                    e->hb_jump_timer >= 192 && e->hb_jump_timer <= 255 && e->dir == -1);
        /* (c) Y in $70..$7f: random -3 or -6 (PseudoRandomBitReg+1 bit 0), length $20 */
        g.cell[cell_ix(8, 7)] = CT_SOLID;
        int saw3 = 0, saw6 = 0, c_ok = 1;
        for (unsigned seed = 1; seed <= 40; seed++) {
            e = place_hb(&g, 120.0f, 120.0f);
            g.rng = seed; g.tick = 0;
            hover_cam(&g, 0.0f, 40.0f);
            game_tick(&g, none);
            if (e->y_speed == -3) { saw3 = 1; if (e->y != 117.0f) c_ok = 0; }
            else if (e->y_speed == -6) { saw6 = 1; if (e->y != 114.0f) c_ok = 0; }
            else c_ok = 0;
            if (e->hb_jump_len != 32 || e->hb_flags != 1) c_ok = 0;
        }
        c_ok = c_ok && saw3 && saw6;
        /* (d) SecondaryHardMode with Y < $70: jump length $37 when ($00 & rand bit) is set,
         *     $20 otherwise; the speed is always -3 there */
        g.hard_mode = true;
        int saw20 = 0, saw37 = 0, d_ok = 1;
        for (unsigned seed = 1; seed <= 60; seed++) {
            e = place_hb(&g, 120.0f, 72.0f);
            e->timer = 0x50;
            g.rng = seed; g.tick = 0;
            hover_cam(&g, 0.0f, 40.0f);
            game_tick(&g, none);
            if (e->hb_jump_len == 0x37) saw37 = 1;
            else if (e->hb_jump_len == 0x20) saw20 = 1;
            else d_ok = 0;
            if (e->y_speed != -3) d_ok = 0;
        }
        g.hard_mode = false;
        d_ok = d_ok && saw37 && saw20;
        /* (e) walking timer: with EnemyIntervalTimer expired and the player to the left the
         *     Hammer Bro walks left at -0.5 px/frame; while the timer runs it only shimmies
         *     +/-0.25 and faces the player; an enemy left of the player shimmies facing right
         *     even after the timer expired */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0; e->hb_jump_timer = 200; e->hb_throw_timer = 1000;
        g.tick = 0; hover_cam(&g, 0.0f, 80.0f);
        game_tick(&g, none);
        int e_ok = (e->dir == -1 && e->vx == -0.5f && e->x == 119.5f && e->y == 184.0f &&
                    e->hb_jump_timer == 199 && e->hb_throw_timer == 999 && e->hb_flags == 0);
        e->timer = 0x80; g.tick = 0; hover_cam(&g, 0.0f, 80.0f);
        game_tick(&g, none);
        if (!(e->dir == -1 && e->vx == 0.25f)) e_ok = 0;
        g.tick = 63; hover_cam(&g, 0.0f, 80.0f);
        game_tick(&g, none);
        if (!(e->dir == -1 && e->vx == -0.25f)) e_ok = 0;
        e = place_hb(&g, 60.0f, 184.0f);
        e->timer = 0; e->hb_jump_timer = 200; e->hb_throw_timer = 1000;
        g.tick = 0; hover_cam(&g, 0.0f, 100.0f);
        game_tick(&g, none);
        if (!(e->dir == 1 && e->vx == 0.25f && e->x == 60.25f)) e_ok = 0;
        /* (f) HammerBroBGColl landing: jump length timer 0 -> clear d0, snap Y, no gravity;
         *     jump length timer > 0 under the feet keeps d0 and gravity applies */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 200; e->hb_throw_timer = 1000;
        e->hb_flags = 1; e->hb_jump_len = 0; e->y_speed = 0;
        g.tick = 0; hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        int f_ok = (e->hb_flags == 0 && e->y == 184.0f && e->y_speed == 0 && e->y_force == 0 &&
                    e->x == 120.25f && e->hb_jump_timer == 199);
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 200; e->hb_throw_timer = 1000;
        e->hb_flags = 1; e->hb_jump_len = 5; e->y_speed = 0;
        g.tick = 0; hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        if (!(e->hb_flags == 1 && e->hb_jump_len == 4 && e->y == 184.0f && e->y_speed == 0 &&
              e->y_force == 61 && e->x == 120.25f)) f_ok = 0;
        /* (g) DoEnemySideCheck: a solid block at the leading edge (X+0, Y+20) makes it jump
         *     straight up at -6 through ChkForBump_HammerBroJ -> SetHJ (length $20) */
        g.cell[cell_ix(7, 10)] = CT_SOLID;
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 50; e->hb_throw_timer = 1000;
        e->hb_flags = 0; e->hb_jump_len = 0;
        g.tick = 0; hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        int g_ok = (e->hb_flags == 1 && e->hb_jump_len == 32 && e->y == 178.0f &&
                    e->y_speed == -6 && e->x == 120.25f &&
                    e->hb_jump_timer >= 191 && e->hb_jump_timer <= 254);
        g.cell[cell_ix(7, 10)] = CT_EMPTY;
        /* (h) throwing: on the ground with HammerBroJumpTimer running and ThrowingTimer 0 the
         *     Hammer Bro enters the d3 pose, reloads the timer ($30 / $1c hard) and a hammer
         *     appears in one of the 9 slots; it follows the owner (X+2, Y-10) for 14 frames,
         *     then state 2 clears d3, sets Y_Speed -2 and the horizontal speed from MovingDir
         *     ($10 right / $f0 left) and the next frame flies at 1 px/frame + gravity. */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 500; e->hb_throw_timer = 0; e->hb_flags = 0; e->hb_jump_len = 0;
        g.tick = 0; hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        int hk = -1, nh = 0;
        for (int k = 0; k < 9; k++) if (g.hammers[k].active) { hk = k; nh++; }
        int h_ok = (nh == 1 && hk >= 0 && e->hb_flags == 8 && e->hb_throw_timer == 0x30 &&
                    e->hb_jump_timer == 499 && g.hammers[hk].state == 0x0f &&
                    g.hammers[hk].owner == 0 && g.hammers[hk].x == 122.0f && g.hammers[hk].y == 174.0f &&
                    g.hammers[hk].hit == 0);
        if (hk >= 0) {
            for (int f = 0; f < 13; f++) { hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none); }
            /* wind-up counts 0x0f -> 2; owner shimmied right 13 more quarter pixels */
            if (!(g.hammers[hk].state == 2 && g.hammers[hk].x == 125.0f && g.hammers[hk].y == 174.0f &&
                  (e->hb_flags & 8) && e->hb_throw_timer == 35 && e->hb_jump_timer == 486)) h_ok = 0;
            /* state 2: release (owner faces left: MovingDir 2 -> HammerXSpdData[1] = $f0) */
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!(g.hammers[hk].state == 1 && g.hammers[hk].y_speed == -2 && g.hammers[hk].vx_raw == 0xf0 &&
                  e->hb_flags == 0 && g.hammers[hk].x == 125.0f && g.hammers[hk].y == 174.0f)) h_ok = 0;
            /* first flight frame: Y_Speed -2 moves up 2 px, X moves -1 px ($f0/16), force 0x10 */
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!(g.hammers[hk].state == 1 && g.hammers[hk].x == 124.0f && g.hammers[hk].y == 172.0f &&
                  g.hammers[hk].y_speed == -2 && g.hammers[hk].y_force == 16 && g.hammers[hk].y_pos == 172)) h_ok = 0;
        }
        /* hard mode throw timer $1c; X speed $10 when facing right (enemy left of the player) */
        e = place_hb(&g, 60.0f, 184.0f);
        e->timer = 0x50; e->hb_jump_timer = 500; e->hb_throw_timer = 0; e->hb_flags = 0; e->hb_jump_len = 0;
        g.hard_mode = true;
        g.tick = 0; hover_cam(&g, 0.0f, 100.0f);
        game_tick(&g, none);
        int hh_ok = (e->hb_throw_timer == 0x1c && e->dir == 1 && (e->hb_flags & 8));
        g.hard_mode = false;
        int hk2 = -1; for (int k = 0; k < 9; k++) if (g.hammers[k].active) hk2 = k;
        if (hk2 >= 0) {
            for (int f = 0; f < 14; f++) { hover_cam(&g, 0.0f, 100.0f); game_tick(&g, none); }
            float rel_x = g.hammers[hk2].x;
            if (!(g.hammers[hk2].state == 1 && g.hammers[hk2].vx_raw == 0x10 && rel_x == 65.0f)) hh_ok = 0;
            hover_cam(&g, 0.0f, 100.0f); game_tick(&g, none);
            /* $10 = +16 -> +1 px/frame */
            if (!(g.hammers[hk2].x == rel_x + 1.0f)) hh_ok = 0;
        } else hh_ok = 0;
        g.cell[cell_ix(8, 4)] = CT_EMPTY; g.cell[cell_ix(8, 7)] = CT_EMPTY;
        int ok = a_ok && b_ok && c_ok && d_ok && e_ok && f_ok && g_ok && h_ok && hh_ok;
        printf("TEST Hammer Bro move/throw: jump=%d high=%d mid=%d hardlen=%d walk=%d land=%d wall=%d throw=%d hardthrow=%d ok=%d\n",
               a_ok, b_ok, c_ok, d_ok, e_ok, f_ok, g_ok, h_ok, hh_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- Hammer Bro defeat: stomp = 1000 points (control $06 floatey, not in the stomp
     *      chain), state 2 + upside, Y -= 2, X speed cleared, falls straight down; fireball /
     *      star / sliding shell run ShellOrBlockDefeat + SetStun: 1000 points, Sfx_EnemySmack,
     *      Y_Speed -3, X speed 1.0 px/frame away from the player, gravity $3d / max 3 ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies));
        /* (a) stomp */
        Enemy *e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 500; e->hb_throw_timer = 500;
        Player *pp = &g.p;
        pp->x = 119.0f; pp->y = 172.0f; pp->vx = 0.0f; pp->vy = 2.5f;
        pp->power = 0; pp->crouch = 0; pp->on_ground = 0; pp->state = 0; pp->dead = 0;
        pp->star_timer = 0; pp->invuln = 0; pp->ride = 0; pp->behind_bg = 0;
        g.cam_x = 0.0f;
        int score0 = g.score[0], kills0 = g.stat_enemies_killed;
        g.tick = 100;
        game_tick(&g, none);
        Popup *fl = NULL;
        for (int i = 0; i < MAX_POPUPS; i++)
            if (g.popups[i].active && g.popups[i].kind == 5 && g.popups[i].value == 6) fl = &g.popups[i];
        int st_ok = (e->state == 2 && e->upside == 1 && e->vx == 0.0f && e->y == 182.0f &&
                     e->hb_flags == 0 && g.stat_enemies_killed == kills0 + 1 &&
                     g.last_sfx == SND_STOMP && pp->vy < -4.0f && pp->on_ground == 0 &&
                     g.score[0] == score0 && fl != NULL && g.stomp_chain == 0);
        /* floatey pays out 5 frames after creation: +1000 points */
        for (int f = 0; f < 5; f++) { hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none); }
        if (g.score[0] != score0 + 1000) st_ok = 0;
        /* falls straight down (x unchanged, y grows) and is erased below the screen */
        int er_f = -1, x_ok = 1, y_ok = 1;
        float y_prev = e->y;
        for (int f = 0; f < 120 && er_f < 0; f++) {
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!e->active) { er_f = f; break; }
            if (e->x != 119.75f) x_ok = 0;
            if (e->y <= y_prev) y_ok = 0;
            y_prev = e->y;
        }
        if (er_f < 0 || !x_ok || !y_ok) st_ok = 0;
        /* (b) fireball (feeds ShellOrBlockDefeat: 1000 points, smack sound) */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 500; e->hb_throw_timer = 500;
        hover_cam(&g, 0.0f, 40.0f);
        score0 = g.score[0]; kills0 = g.stat_enemies_killed;
        g.fireballs[0].active = true; g.fireballs[0].explode = 0;
        g.fireballs[0].x = 116.0f; g.fireballs[0].y = 190.0f; g.fireballs[0].vx = 0.0f; g.fireballs[0].vy = 0.0f;
        g.fireballs[0].timer = 100; g.fireballs[0].bounces = 0;
        g.tick = 100;
        game_tick(&g, none);
        int fb_ok = (e->state == 2 && e->upside == 1 && e->vx == 1.0f && e->vy == -3.0f &&
                     e->dir == 1 && e->y == 182.0f && e->hb_flags == 0 &&
                     g.score[0] == score0 + 1000 && g.stat_enemies_killed == kills0 + 1 &&
                     g.last_sfx == SND_KICK && g.fireballs[0].explode == 6);
        /* defeated: pops up with Y_Speed -3, drifts away (x += 1/frame) and falls with
         * gravity $3d (MoveDefeatedEnemy) */
        float x0 = e->x, y1 = e->y;
        int drift_ok = 1, fall_f = -1;
        for (int f = 0; f < 120; f++) {
            hover_cam(&g, 0.0f, 40.0f); game_tick(&g, none);
            if (!e->active) { fall_f = f; break; }
            if (f == 5 && !(e->x == x0 + 6.0f && e->y < y1)) drift_ok = 0;
        }
        if (fall_f < 0 || !drift_ok) fb_ok = 0;
        /* (c) star contact (star_timer > 0): defeated, player unharmed */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 500; e->hb_throw_timer = 500;
        pp = &g.p;
        pp->x = 114.0f; pp->y = 176.0f; pp->vx = 0.0f; pp->vy = 0.0f; pp->on_ground = 0;
        pp->power = 0; pp->crouch = 0; pp->state = 0; pp->dead = 0; pp->star_timer = 100; pp->invuln = 0; pp->ride = 0;
        score0 = g.score[0]; kills0 = g.stat_enemies_killed;
        g.tick = 100;
        game_tick(&g, none);
        int star_ok = (e->state == 2 && e->upside == 1 && e->vx == 1.0f && e->vy == -3.0f &&
                       e->dir == 1 && e->y == 182.0f && g.score[0] == score0 + 1000 &&
                       g.stat_enemies_killed == kills0 + 1 && g.last_sfx == SND_KICK &&
                       pp->dead == 0 && g.mode == GM_PLAY);
        /* (d) sliding shell (EnemiesCollision odd frame) knocks it out via defeat_enemy */
        e = place_hb(&g, 120.0f, 184.0f);
        e->timer = 0x80; e->hb_jump_timer = 500; e->hb_throw_timer = 500;
        Enemy *sh = &g.enemies[1];
        sh->active = true; sh->type = EN_KOOPA_GREEN; sh->state = 4; sh->x = 112.0f; sh->y = 190.0f;
        sh->w = 14; sh->h = 14; sh->vx = 0.0f; sh->dir = 1; sh->pal = 1;
        hover_cam(&g, 0.0f, 40.0f);
        score0 = g.score[0]; kills0 = g.stat_enemies_killed;
        g.tick = 100;
        game_tick(&g, none);
        int shell_ok = (e->state == 2 && e->upside == 1 && e->vx == 1.0f && e->vy == -3.0f &&
                        e->dir == 1 && e->y == 182.0f && g.score[0] == score0 + 1000 &&
                        g.stat_enemies_killed == kills0 + 1 && g.last_sfx == SND_KICK);
        int ok = st_ok && fb_ok && star_ok && shell_ok;
        printf("TEST Hammer Bro defeat: stomp=%d fire=%d star=%d shell=%d ok=%d\n",
               st_ok, fb_ok, star_ok, shell_ok, ok);
        if (ok) pass++; else fail++;
    }

    /* ---- hammer projectile: ImposeGravity force $10 / max 4 via the 8-bit accumulator
     *      (rise 2 px/frame decelerating 1/16 px per frame, apex 32 frames later at y = 67),
     *      PlayerHammerCollision on odd frames: box [X,X+8]x[Y,Y+8]; hit sends it back and
     *      hurts the player (not with StarInvincibleTimer), collision flag latched until they
     *      separate; erased offscreen ---- */
    {
        Game g; GameInput none; memset(&none, 0, sizeof(none));
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        Hammer *h = &g.hammers[0];
        h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 100.0f; h->y = 100.0f; h->y_pos = 100; h->y_speed = -2; h->y_force = 0; h->y_dummy = 0;
        h->vx_raw = 0; /* straight up/down for the gravity check */
        g.tick = 0;
        int grav_ok = 1, er_f = -1;
        for (int t = 1; t <= 130; t++) {
            hover_cam(&g, 0.0f, 40.0f);
            game_tick(&g, none);
            if (t == 1 && !(h->y == 98.0f && h->y_speed == -2 && h->y_force == 16)) grav_ok = 0;
            if (t == 10 && !(h->y == 82.0f && h->y_speed == -2)) grav_ok = 0;
            if (t == 32 && !(h->y == 67.0f && h->y_speed == 0)) grav_ok = 0;
            if (t == 50 && !(h->y == 76.0f && h->y_speed == 1)) grav_ok = 0;
            if (t == 80 && !(h->y == 137.0f && h->y_speed == 3)) grav_ok = 0;
            if (t == 100 && !(h->y == 209.0f && h->y_speed == 4)) grav_ok = 0;
            if (t == 105 && (!h->active || h->y != 230.0f)) grav_ok = 0;
            if (t == 106) { if (h->active) grav_ok = 0; else er_f = t; }
        }
        if (er_f < 0) grav_ok = 0;
        /* hit: small Mario at (206, 96), hammer at (205, 100) moving right */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        Player *pp = &g.p;
        pp->x = 206.0f; pp->y = 96.0f; pp->vx = 0.0f; pp->vy = 0.0f;
        pp->power = 0; pp->crouch = 0; pp->on_ground = 0; pp->state = 0; pp->dead = 0;
        pp->star_timer = 0; pp->invuln = 0; pp->ride = 0;
        g.cam_x = 0.0f;
        h = &g.hammers[0];
        h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 100.0f; h->y_pos = 100; h->y_speed = 0; h->y_force = 0; h->y_dummy = 0;
        h->vx_raw = 0x10; h->hit = 0;
        g.tick = 100; /* next tick 101: odd -> collision check runs */
        game_tick(&g, none);
        int hit_ok = (h->hit == 1 && (int)(int8_t)(h->vx_raw & 0xff) == -16 &&
                      pp->dead == 1 && g.mode == GM_DEAD && h->active);
        /* star Mario: the hammer is deflected, nobody gets hurt */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p;
        pp->x = 206.0f; pp->y = 96.0f; pp->vx = 0.0f; pp->vy = 0.0f;
        pp->power = 0; pp->crouch = 0; pp->on_ground = 0; pp->state = 0; pp->dead = 0;
        pp->star_timer = 100; pp->invuln = 0; pp->ride = 0;
        g.cam_x = 0.0f;
        h = &g.hammers[0];
        h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 100.0f; h->y_pos = 100; h->y_speed = 0; h->y_force = 0; h->y_dummy = 0;
        h->vx_raw = 0x10; h->hit = 0;
        g.tick = 100;
        game_tick(&g, none);
        int star_h = (h->hit == 1 && (int)(int8_t)(h->vx_raw & 0xff) == -16 &&
                      pp->dead == 0 && g.mode == GM_PLAY && pp->star_timer > 0);
        /* latched while still overlapping: next odd tick keeps hit and the reversed speed */
        g.tick = 102; /* next tick 103 */
        game_tick(&g, none);
        if (!(h->hit == 1 && (int)(int8_t)(h->vx_raw & 0xff) == -16 && pp->dead == 0)) star_h = 0;
        /* once clear of the player the collision flag is cleared */
        h->x = 150.0f; h->y = 100.0f; h->y_pos = 100; h->y_speed = 0; h->y_force = 0; h->y_dummy = 0; h->vx_raw = 0x10;
        g.tick = 102;
        hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        if (!(h->hit == 0 && (int)(int8_t)(h->vx_raw & 0xff) == 16)) star_h = 0;
        /* leaving the screen right clears Misc_State: hammer at x = 250 moving right is
         * erased on the next move (251 + 8 > 256 + 2 tolerance) */
        h->x = 250.0f; h->y = 40.0f; h->y_pos = 40; h->y_speed = 0; h->y_force = 0; h->y_dummy = 0; h->vx_raw = 0x10;
        hover_cam(&g, 0.0f, 40.0f);
        game_tick(&g, none);
        int off_ok = (!h->active);
        /* Player box used by PlayerCollisionCore (Player_BoundBoxCtrl):
         *   small        [p.x+1, p.x+11] x [feet-12, feet]
         *   big standing [p.x,   p.x+12] x [feet-24, feet]
         * (a) small feet 112 -> box top 100; hammer y 90..98 misses (old full box p.y=96 hit) */
        int box_ok = 1;
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p; pp->x = 206.0f; pp->y = 96.0f; pp->vy = 0.0f; pp->power = 0; pp->crouch = 0;
        pp->state = 0; pp->dead = 0; pp->star_timer = 0; pp->invuln = 0; g.cam_x = 0.0f;
        h = &g.hammers[0]; h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 90.0f; h->y_pos = 90; h->vx_raw = 0; g.tick = 100;
        game_tick(&g, none);
        if (h->hit || pp->dead || g.mode != GM_PLAY) box_ok = 0;
        /* (b) small feet 112, hammer right edge x=217: [217,225) misses [207,217) (old hit) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p; pp->x = 206.0f; pp->y = 96.0f; pp->vy = 0.0f; pp->power = 0; pp->crouch = 0;
        pp->state = 0; pp->dead = 0; pp->star_timer = 0; pp->invuln = 0; g.cam_x = 0.0f;
        h = &g.hammers[0]; h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 217.0f; h->y = 100.0f; h->y_pos = 100; h->vx_raw = 0; g.tick = 100;
        game_tick(&g, none);
        if (h->hit || pp->dead || g.mode != GM_PLAY) box_ok = 0;
        /* (c) big standing feet 160 -> box top 136; hammer y 128..136 misses (old full box hit) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p; pp->x = 206.0f; pp->y = 130.0f; pp->vy = 0.0f; pp->power = 1; pp->crouch = 0;
        pp->state = 0; pp->dead = 0; pp->star_timer = 0; pp->invuln = 0; g.cam_x = 0.0f;
        h = &g.hammers[0]; h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 128.0f; h->y_pos = 128; h->vx_raw = 0; g.tick = 100;
        game_tick(&g, none);
        if (h->hit || pp->dead || g.mode != GM_PLAY) box_ok = 0;
        /* (d) big standing feet 160, hammer y 130..138 overlaps top 136 -> hit (shrinks) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p; pp->x = 206.0f; pp->y = 130.0f; pp->vy = 0.0f; pp->power = 1; pp->crouch = 0;
        pp->state = 0; pp->dead = 0; pp->star_timer = 0; pp->invuln = 0; g.cam_x = 0.0f;
        h = &g.hammers[0]; h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 130.0f; h->y_pos = 130; h->vx_raw = 0; g.tick = 100;
        game_tick(&g, none);
        if (!h->hit || pp->dead || pp->power != 0 || pp->invuln == 0) box_ok = 0;
        /* (e) Player_State != 0 is still checked (original runs in every state) */
        memset(&g, 0, sizeof(g)); game_init(&g); game_start(&g, 1, 3, 1); step(&g, none, 125);
        g.nspawns = 0; memset(g.enemies, 0, sizeof(g.enemies)); memset(g.hammers, 0, sizeof(g.hammers));
        pp = &g.p; pp->x = 206.0f; pp->y = 96.0f; pp->vy = 0.0f; pp->power = 0; pp->crouch = 0;
        pp->state = 1; pp->dead = 0; pp->star_timer = 0; pp->invuln = 0; g.cam_x = 0.0f;
        h = &g.hammers[0]; h->active = true; h->state = 1; h->owner = 0; h->y_high = 1;
        h->x = 205.0f; h->y = 100.0f; h->y_pos = 100; h->vx_raw = 0; g.tick = 100;
        game_tick(&g, none);
        if (!h->hit || !pp->dead) box_ok = 0;
        int ok = grav_ok && hit_ok && star_h && off_ok && box_ok;
        printf("TEST hammer projectile: gravity=%d hit=%d star=%d offscreen=%d box=%d ok=%d\n",
               grav_ok, hit_ok, star_h, off_ok, box_ok, ok);
        if (ok) pass++; else fail++;
    }

    printf("RESULT: pass=%d fail=%d\n", pass, fail);
    return fail ? 1 : 0;
}




