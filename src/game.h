#ifndef GAME_H
#define GAME_H

#include <stdbool.h>
#include <stdint.h>
#include "levels.h"

#define TICK_HZ 60
#define SCREEN_W 256
#define SCREEN_H 240
#define HUD_H 32
#define FIELD_H 208
#define TS 16
#define MAX_W 448
#define MAX_ROWS 13
#define MAX_CELLS (MAX_W * MAX_ROWS)
#define MAX_ENEMIES 32
#define MAX_ITEMS 16
#define MAX_FIREBALLS 8
#define MAX_POPUPS 16
#define MAX_BUMPS 8
#define MAX_SPAWNS 96
#define LOOP_BASE_W 256 /* original width of 4-4 (208) and 7-4 (240) for the loop tape */
#define MAX_FIREWORKS 8
#define MAX_SPRINGS 8

/* Cell behaviour (visual metatile is kept in Grid.grid[]). */
enum {
    CT_EMPTY = 0, CT_SOLID, CT_BRICK, CT_BRICK_ITEM, CT_QUESTION, CT_USED, CT_HIDDEN,
    CT_COIN, CT_PIPE, CT_BRIDGE, CT_AXE, CT_LAVA, CT_WATER,
    CT_COIN_BRICK, /* BrickWithCoins: multi-coin brick (metatiles $58/$5d) */
    CT_CLIMB       /* climbable vine cell (block buffer metatile $26 written by VineObjectHandler) */
};

/* Item contents of blocks / power-ups. */
enum {
    ITEM_NONE = 0, ITEM_MUSHROOM, ITEM_FLOWER, ITEM_STAR, ITEM_1UP, ITEM_COIN, ITEM_VINE
};

/* Time-running-out event (original RunGameTimer: when the display shows 100 the decrement to 99
 * queues TimeRunningOutMusic in EventMusicQueue, which sets NoteLengthTblAdder = 8).  The jingle
 * TimeRunOutMusData lasts 168 frames; then MusicLoopBack resumes the area music with the fast
 * note lengths, and the faster tempo stays for the rest of the level. */
#define HURRY_JINGLE_TICKS 168

/* Pause timing (original PauseRoutine / PlayPause): GamePauseTimer = $2b = 43 frames; the pause
 * and resume blip (Squ1_SfxLenCounter = $2a) lasts 42 frames. */
#define PAUSE_TIMER_TICKS 43
#define PAUSE_BLIP_TICKS  42

/* Power-up emerging from a block (original GrowThePowerUp): the object rises 17 pixels in
 * 1-pixel steps, one step every fourth frame (FrameCounter & 3 == 0), carrying the background
 * priority bit ($20) so it grows out from BEHIND the block.  While fewer than 5 steps are
 * done (Enemy_State < 6) it is neither drawn nor collected; on the last step the priority
 * bit is cleared and moving power-ups (mushroom, star, 1-up) start rolling at 1 px/frame
 * (Enemy_X_Speed = $10).  The fire flower stays on top of the block. */
#define ITEM_EMERGE_STEPS  17
#define ITEM_EMERGE_HIDDEN 5

enum {
    GM_TITLE = 0, GM_INTRO, GM_PLAY, GM_DEAD, GM_CLEAR, GM_GAMEOVER, GM_VICTORY
};

typedef struct {
    bool up, down, left, right, a, b, start, select;
} GameInput;

typedef struct {
    float x, y, vx, vy;
    int on_ground, facing, power, crouch;
    int star_timer, invuln, fire_cd, jump_hold, anim_timer, anim;
    /* land_jump: an original land jump (InitJS -> Player_State 1 / JumpSwimSub) is in
     * progress.  It uses the same fixed-point vertical state as the underwater physics
     * below (ys_speed/ys_force/ys_dummy/v_force/v_force_down/swim_origin); jump_hold is
     * kept 1 for the whole flight as the active marker and cleared on landing. */
    int state; /* 0 normal, 1 growing/shrinking, 2 flagpole slide, 3 walk to castle, 4 dead */
    int state_timer;
    int dead;
    int ride; /* index+1 of the moving lift the player stands on, 0 = none */
    float grow_y;
    int prev_a, prev_b; /* previous tick button state for edge detection (jump / fireball) */
    int behind_bg; /* drawn behind the background tiles (pipe-intro scene) */
    /* Climbing a vine (original Player_State 3): ClimbingSub moves the player up/down with
     * the fractional movement force kept in climb_dummy/climb_mforce/climb_yspeed.  climb_auto
     * is the forced "Vine_AutoClimb" climb (JoypadOverride Up, collision detection off).
     * climb_side_timer is ClimbSideTimer ($0789, counts down every frame): one shimmy step
     * around the vine (+14, +4, -4, -14 px) per timer period. */
    int climb, climb_auto, climb_side_timer, climb_dummy;
    /* Underwater physics (areas with area_type 0: 2-2, 7-2), original fixed-point state:
     *   pstate        - Player_State while swimming (0 = on the sea floor, 1 = swimming/jumping)
     *   swim_timer    - JumpSwimTimer ($0782, frame timer: 32 after every stroke)
     *   swim_origin   - JumpOrigin_Y_Position ($0708): Player_Y_Position when the stroke began
     *   v_force       - VerticalForce ($0709): current downward gravity force (weak while rising)
     *   v_force_down  - VerticalForceDown ($070a): gravity force when falling / A released
     *   ys_speed      - Player_Y_Speed ($9f, signed px/frame), fraction in ys_force
     *   ys_force      - Player_Y_MoveForce ($0433, 8-bit fraction)
     *   ys_dummy      - Player_YMF_Dummy ($0416, 8-bit accumulator)
     *   xs_speed      - Player_X_Speed ($57, signed byte, 16 = 1 px/frame)
     *   xs_force      - Player_X_MoveForce ($0705, friction accumulator)
     *   xs_mforce     - SprObject_X_MoveForce ($0400, movement fraction: low nibble << 4)
     *   xs_abs        - Player_XSpeedAbsolute ($0700)
     *   moving_dir    - Player_MovingDir ($45): 1 right, 2 left
     *   collision_bits- Player_CollisionBits ($0490): bit0 = right side free, bit1 = left side free
     *   whirlpool_flag- Whirlpool_Flag ($047d): set by ProcessWhirlpools; the next stroke uses
     *                   the stronger tables (Y offset 6 = VerticalForce $04, speed -1).
     *   anim_set      - PlayerAnimTimerSet ($070c): frame timer reload for the swim/walk animation. */
    int pstate, swim_timer, swim_origin, v_force, v_force_down;
    int ys_speed, ys_force, ys_dummy, xs_speed, xs_force, xs_mforce, xs_abs;
    int moving_dir, collision_bits, whirlpool_flag, anim_set;
    int land_jump;
} Player;

typedef struct {
    bool active;
    uint8_t type, state, pal;
    uint8_t upside; /* koopa/buzzy shell or defeated enemy is upside-down */
    uint8_t stun;   /* knocked out of a bumped block: lands as an upside-down shell and revives later */
    uint8_t touch;  /* latched player contact (original Enemy_CollisionBits d0): the contact was handled
                     * and is ignored until the player and the enemy no longer overlap */
    uint32_t collide_bits; /* EnemiesCollision pair latch: bit j = contact with enemy slot j already handled */
    float x, y, vx, vy;
    float base_x, base_y;
    int w, h, dir, on_ground, timer, anim_timer, anim;
    int hit_points;
    bool fireproof, flying;
    /* Podoboo (MovePodoboo / ImposeGravity / InitPodoboo): original fixed-point vertical state:
     * y_speed = Enemy_Y_Speed ($a0, signed), y_force = Enemy_Y_MoveForce ($0434), y_dummy =
     * Enemy_YMF_Dummy ($0417), y_pos/y_high = Enemy_Y_Position / Enemy_Y_HighPos ($cf/$b6,
     * true screen Y = (y_high - 1) * 256 + y_pos).  For EN_PODOBOO e->y is that true screen Y
     * (top of the 24-px sprite, 258 when just spawned below the screen); timer counts interval
     * units (one unit = 21 frames, decremented with BrickCoinTimer's 21-frame tick). */
    int y_speed, y_force, y_dummy, y_pos, y_high;
    /* Firebar (ProcFirebar / FirebarSpin / GetFirebarPosition): speed and direction come from
     * the original enemy identifier ($1b-$1e short, $1f long), fb_high/fb_low are the 16-bit
     * spin state (high: 5-bit angle $00-$1f, low: fraction).  x/y is the firebar centre
     * (Enemy_X/Y_Position after InitShortFirebar's +4,+4). */
    uint8_t fb_speed, fb_dir, fb_high, fb_low, fb_long;
    /* Bowser (InitBowser / BowserControl): original X low byte, movement speed byte (signed),
     * feet timer, fire breath timer, body controls (bit 7 mouth, bit 0 feet), random movement
     * range from the origin and the Y fractional gravity state (Y_Speed is vy). */
    int bow_orig_x, bow_speed, bow_feet, bow_fire, bow_body, bow_range;
    int bow_force, bow_dummy;
    /* Water enemies:
     *   Bloober (InitBloober / MoveBloober / ProcSwimmingB): BlooperMoveSpeed, BlooperMoveCounter;
     *   EnemyIntervalTimer is timer (interval timer, 21-frame units), Enemy_Y_MoveForce is y_force.
     *   Swimming Cheep Cheep (InitCheepCheep / MoveSwimmingCheepCheep): original identifier $0a
     *   or $0b (cheep_id), CheepCheepMoveMFlag (cheep_flag, 0/$10 = direction), CheepCheepOrigYPos
     *   (cheep_orig_y); Enemy_X_MoveForce is anim, Enemy_YMF_Dummy is y_dummy.
     *   For both: e->y is the original Enemy_Y_Position (top of the 24-px sprite), e->dir is the
     *   original Enemy_MovingDir (+1 right / -1 left).
     *   Flying Cheep Cheep (InitFlyingCheepCheep 8419 / MoveFlyingCheepCheep 9922: the $14
     *   frenzy of 2-3, 7-3 and 8-4): e->x is the world X, fly_xs is Enemy_X_Speed (4.4 fixed:
     *   high nibble whole px/frame, low nibble 1/16 px), dir is +1 right / -1 left, and the
     *   exact 8-bit vertical state is y_high/y_pos (= Enemy_Y_HighPos / Enemy_Y_Position, true
     *   screen Y = (y_high - 1) * 256 + y_pos), y_speed (signed Enemy_Y_Speed), y_force
     *   (Enemy_Y_MoveForce) and y_dummy (Enemy_YMF_Dummy).  A defeated fish (state 2 + upside)
     *   falls straight down with MoveJ_EnemyVertically (force $1c, max 3) until y_high hits 2
     *   and the same gravity runs in the state 2 branch below.
     *   Lakitu (InitLakitu 8254 / MoveLakitu 9968 / PlayerLakituDiff 10002): fly_xs is
     *   LakituMoveSpeed (Enemy_X_Speed, 4.4 fixed-point signed byte), y_speed is
     *   LakituMoveDirection (Enemy_Y_Speed: 0 = left, 1 = right; Enemy_Y_Speed is not a speed
     *   for Lakitu), dir = MovingDir; state 0 = chasing, 1 = retreating left after Stop_Frenzy,
     *   2 = defeated (state $20: falls straight down, no horizontal movement).
     *   Spiny (CreateSpiny 8310 / MoveNormalEnemy state 5 / ProcEnemyDirection 12533): state 5
     *   = spiny egg (8-bit y_high/y_pos/y_speed/y_force/y_dummy like the flying cheep, initial
     *   Y_Speed -3, gravity force $20 max 3, X speed 0, dir +1), state 0 = walking at 0.5
     *   px/frame (dir and vx = +/-0.5), state 2 + upside = defeated by fire/star (falls with
     *   force $3d max 3 and drifts at vx = +/-1.0).  w = 16, h = 24, pal = 2, SmallBBox $09. */
    int blo_speed, blo_counter;
    uint8_t cheep_id;
    int cheep_flag, cheep_orig_y;
    int fly_xs;
    /* Hammer Bro (InitHammerBro 8188 / ProcHammerBro 9213 / HammerBroJumpCode 9241 /
     * HammerBroBGColl 12680): hb_flags = original Enemy_State bits (bit0 = d0, jumping or
     * falling; bit3 = d3, hammer-throw pose); hb_jump_timer = HammerBroJumpTimer ($3c, counts
     * down every frame, 192..255 -> jump when it reaches 0); hb_throw_timer =
     * HammerThrowingTimer; hb_jump_len = EnemyFrameTimer ($078a, minimum jump length $20 / $37,
     * decremented every frame; a Hammer Bro on the ground only lands / clears d0 once it is 0).
     * e->timer is EnemyIntervalTimer (HBroWalkingTimerData $80 normal / $50 hard, an interval
     * timer: 21-frame units): while it is non-zero the Hammer Bro only shimmies +/-0.25 px/frame
     * around its spot; at 0 it walks left at -0.5 px/frame.  e->vx is the horizontal speed byte
     * /16 ($04/$fc/$f8), e->dir +1 right / -1 left (MovingDir).  The 8-bit vertical state
     * y_pos/y_high/y_speed/y_force/y_dummy is the original ImposeGravity physics (MoveD_
     * EnemyVertically: force $3d = 61/256, max 3). */
    int hb_jump_timer, hb_throw_timer, hb_jump_len, hb_flags;
} Enemy;

/* Hammer thrown by a Hammer Bro (SpawnHammerObj 6873 / ProcHammerObj 6903, misc objects 0..8).
 * state = Misc_State & $7f: $10..$02 = held up over the owner's head (one step per frame; state 2
 * selects the throw speed and clears the owner's d3 pose), 1 = in flight (also the final state,
 * not an animation timer).  x = world X (Misc_X_Position), y = true screen Y =
 * (y_high - 1) * 256 + y_pos; vx_raw = signed X speed byte /16 ($10 right, $f0 left);
 * hit = Misc_Collision_Flag (latched until the hammer and the player separate). */
typedef struct {
    bool active;
    uint8_t state, y_high, hit;
    int owner;        /* enemy slot that threw it (HammerEnemyOffset) */
    float x, y;
    int vx_raw;
    int y_pos, y_speed, y_force, y_dummy;
} Hammer;

/* Bullet Bill cannons (BulletBillCannon 4095 / ProcessCannons 6763).  The area objects decode
 * into the original 6-entry Cannon_* ring ($046a..$0482) as the renderer reaches their column:
 * page = Cannon_PageLoc (world X >> 8; a cannon on page 0 never fires), x = Cannon_X_Position
 * (world X), y = Cannon_Y_Position (screen Y of the cannon top = row*16 + 32), timer =
 * Cannon_Timer (14-frame cooldown after a shot).  cannon_defs holds the area's cannon objects
 * in stream order; next_cannon is the next one to decode, cannon_offset the ring write slot. */
#define MAX_CANNONS 16
typedef struct {
    bool active;
    int page, x, y, timer;
} Cannon;

typedef struct {
    uint8_t col, row;
    int x, y; /* world X = col*16, screen Y = row*16 + 32 */
} CannonDef;

typedef struct {
    uint16_t col;             /* pipe column (8-4 goes beyond column 255: pipe 266) */
    uint8_t row, height;      /* top at row, 2 columns wide, height tiles */
    uint8_t room;             /* bonus coin room 0..4 (area 66 rooms at pages 0/2/4/6/8) */
    uint8_t water;            /* 1 = underwater bonus room (area 0: 5-2/6-2 pipes) */
    uint8_t area, page;       /* 8-4 pipe route: destination area (101 = 8-4 at another entrance
                               * page, 2 = underwater tunnel) and entrance page; area 0 = bonus pipe */
} EnterPipe;

typedef struct {
    bool active;
    uint8_t kind; /* ITEM_* */
    uint8_t pal;
    float x, y, vx, vy;
    int emerge; /* > 0: 1-pixel rise steps still left; drawn behind the background while emerging */
    int on_ground, dir;
    int w, h;
} Item;

typedef struct {
    bool active;
    float x, y, vx, vy;
    int bounces, timer;
    int explode; /* > 0: explosion animation (6 frames, tiles $68 -> $67 -> $66) */
} Fireball;

typedef struct {
    bool active;
    float x, y;
    int timer; /* 0..23: three 8-frame phases (tiles $68, $67, $66) */
} Firework;

/* Floatey number control indices (original FloateyNumTileData / ScoreUpdateData): 1..10
 * show and award 100, 200, 400, 500, 800, 1000, 2000, 4000, 5000, 8000 points; 11 ($0b)
 * is the 1-UP floatey (no points).  Points above $0b are clamped to $0b by the floatey
 * routine, so the 11th and every later stomp of a chain give a 1-UP. */
#define FLOATEY_CONTROL_1UP 11

typedef struct {
    bool active;
    float x, y;
    int timer, kind; /* 0 score, 1 debris, 3 1-UP text, 4 jumping coin, 5 chain floatey (award pending) */
    float vx, vy;
    int value; /* points shown; for kind 5 = floatey control index (1..11) */
} Popup;

typedef struct {
    uint8_t col, row;
    int timer;
} Bump;

/* Brick shatter chunks (SpawnBrickChunks 7416 / BlockObjectsCore 7443 / DrawBrickChunks 14162):
 * two block objects, each drawing two 8x8 sprites of tile $84 (palette 3) symmetrically around
 * the broken block's X.  Object X moves left 1 px/frame ($f0) and the right-hand sprite is
 * drawn mirrored from Block_Orig_XPos: left = orig_x - t, right = orig_x + t + 7.  The top
 * pair (object Y = block top, Y_Speed $fa = -6) and bottom pair (Y + 8, Y_Speed $fc = -4) obey
 * the original 8-bit Y/Fraction physics (gravity force $50/frame, max fall speed 8). */
typedef struct {
    bool active;
    int orig_x;       /* Block_Orig_XPos: left edge of the broken block (world px) */
    int x;            /* current object X (starts at orig_x, -1 px/frame) */
    int y[2];         /* [0] top pair Y, [1] bottom pair Y (starts at top Y + 8) */
    int y_speed[2];   /* Y_Speed: -6 (top) / -4 (bottom), max 8 */
    int y_force[2];   /* Y_MoveForce ($50 added per frame) */
    int y_dummy[2];   /* YMF_Dummy */
} BrickChunks;

typedef struct {
    bool active;
    uint8_t kind; /* EN_PLATFORM etc. */
    float x, y, base_x, base_y;
    int w, h, phase, mode; /* mode 0 vertical $25, 1 horizontal $28, 2 right platform $2a, 3/4 large lifts (1-2) */
    int moving;            /* right platform: set once the player stands on it (Enemy_X_Speed = $10) */
    float prev_x, prev_y;
    /* Horizontal platform ($28, XMovingPlatform / XMoveCntr_Platform / MoveWithXMCntrs):
     * primary and secondary counters (XMovePrimaryCounter / XMoveSecondaryCounter = Enemy_Y_Speed
     * / Enemy_X_Speed of the original) and the horizontal fraction accumulator in 1/16 px. */
    int prim, sec, xacc;
    /* Vertical platform ($25, InitVertPlatform / YMovingPlatform): 8-bit vertical position
     * (Enemy_Y_Position), signed Y_Speed, Y_MoveForce, YMF_Dummy and the top/centre bounds. */
    int ypos, y_speed, y_force, y_dummy, y_top, y_center;
    /* Small lifts (2-4 / 5-4, original $2b PlatLiftUp / $2c PlatLiftDown, CommonSmallLift /
     * RunSmallPlatform).  small=1 makes the platform a 24x6 small lift that only rises
     * (mode 4) or descends (mode 3) exactly like a large lift, but exists as TWO 24-px boxes
     * 128 px apart: at Y and at (Y + $80) & $ff (8-bit Enemy_Y_Position wrap, $20..$f7 on
     * screen).  col_flag is the original PlatformCollisionFlag: 0 = the player is not on the
     * lift, 2 = standing on the box at Y, 1 = standing on the box at (Y+$80)&$ff
     * (PlayerPosSPlatData: flag 1 adds $80, flag 2 adds 0; PositionPlayerOnS_Plat). */
    int small, col_flag;
    /* Balance platforms ($24 InitBalPlatform: two platforms linked by a rope, 3-3/4-3/6-3)
     * and drop platforms ($29 InitDropPlatform: falls once the player stands on it,
     * 3-3/6-3/7-4): mode 5 = balance platform, 6 = drop platform (see update_platforms).
     *   pair      - balance pair: index of the other platform (-1 = none);
     *   is_active - balance pair: 1 = the active slot (original enemy state >= 0: the slot
     *               that carries out BalancePlatform / checks both boxes), 0 = passive slot
     *               (original state = $ff: only checks Y_HighPos == 3 and offscreen bounds);
     *   y_high    - original Enemy_Y_HighPos: 1 = on screen (Y_Position is the screen Y),
     *               2/3 = below (screen Y = (y_high - 1) * 256 + Y_Position), 3 = erased;
     *   rope      - index into Game.ropes of this platform's rope column (-1 = none). */
    int pair, is_active, y_high, rope;
} Platform;

/* Balance platform rope overlay (DrawEraseRope 10746 / SetupPlatformRope 10806): the rope is
 * a 16-px wide pair of BG tiles ($a2 left, $a3 right, palette 1) at an even world tile
 * column; row[] remembers what was last written to each screen tile row of that column:
 * 0 = untouched (the level grid shows through), 1 = rope, 2 = blank ($24/$24). */
typedef struct {
    int col;
    uint8_t row[32];
} RopeCol;

/* Jumpspring (original JumpspringObject $32, "Jumpspring" area object 4147 / JumpspringHandler
 * 6628): a 16x24 spring standing on the floor (2 metatiles $67 top + $68 base).  x/fixed_y are
 * the original Enemy_X_Position (col * 16) / Jumpspring_FixedYPos (176 = top of the sprite). */
typedef struct {
    bool active;
    int col;
    float x;
    int fixed_y;
} Spring;

typedef struct Game {
    int mode, mode_timer;
    int num_players, cur_player;
    int score[2], coins[2], lives[2];
    int world, level, level_index;
    const LevelDef *lvl;
    int width, end_col;
    float level_w;
    uint8_t grid[MAX_CELLS];   /* visual metatiles */
    uint8_t cell[MAX_CELLS];   /* CT_* behaviour */
    uint8_t content[MAX_CELLS];/* ITEM_* hidden in blocks */
    int8_t bump[MAX_CELLS];
    Bump bumps[MAX_BUMPS];

    float cam_x;
    Player p;
    int time_left, timer_ticks;
    /* Time-running-out / hurry-up state: set when the timer counts 100 -> 99 (hurry_timer = 168
     * frames of the TimeRunningOutMusic jingle); once it reaches 0 the area music plays at the
     * faster tempo.  hurry_up survives area changes inside the level (bonus room, 1-2 ending
     * area) and is cleared when a level starts or the player dies. */
    bool hurry_up;
    int hurry_timer;
    int star_music_timer;
    /* Stomp chain (original StompChainCounter $0484 / StompTimer $0791): every stomp of a
     * Goomba, Koopa or Buzzy Beetle (walking or sliding shell) increments stomp_chain and
     * queues a floatey number for index stomp_chain + stomp_timer, then increments
     * stomp_timer (an 8-bit frame timer that counts down every tick).  Index 1..10 awards
     * 100, 200, 400, 500, 800, 1000, 2000, 4000, 5000, 8000 points and every index >= 11
     * (the 11th and all following stomps) awards a 1-UP.  Touching the ground resets
     * stomp_chain to 0 (LandPlyr); StompTimer also lets a side contact in the frame(s)
     * after a stomp count as a stomp (ChkETmrs). */
    int stomp_chain;
    int stomp_timer;
    /* Multi-coin bricks (original BrickWithCoins, metatiles $58/$5d): the first bump
     * loads BrickCoinTimer ($079d) with $0b and sets BrickCoinTimerFlag ($06bc); the
     * timer is an interval timer decremented by DecTimers only when IntervalTimerControl
     * ($077f) expires, i.e. once every 21 frames (reload $14). */
    int brick_coin_timer;
    int brick_coin_flag;
    /* Pages (16 columns each) of the current area holding a BrickWithCoins object:
     * bit p is set when the object lies in columns 16p..16p+15.  The original decodes
     * area objects page by page (ProcessAreaData -> DecodeAreaData); every decoded
     * BrickWithCoins object clears BrickCoinTimerFlag ($06bc), so scrolling into the
     * page of a later coin brick re-arms the 10-coin window.  coin_brick_page_cur is
     * the last renderer page already handled (-1 before the first tick of the area). */
    uint32_t coin_brick_pages;
    int coin_brick_page_cur;
    int interval_ctrl;

    Enemy enemies[MAX_ENEMIES];
    Hammer hammers[9];
    Cannon cannons[6];
    int cannon_offset;
    CannonDef cannon_defs[MAX_CANNONS];
    int ncannons, next_cannon;
    Item items[MAX_ITEMS];
    Fireball fireballs[MAX_FIREBALLS];
    Firework fireworks[MAX_FIREWORKS];
    Popup popups[MAX_POPUPS];
    BrickChunks brick_chunks;
    Platform platforms[8];
    int bal_align; /* BalPlatformAlignment ($03a0): -1, or the slot index of a passive balance platform */
    RopeCol ropes[8];
    int nropes;
    Spring springs[MAX_SPRINGS];
    int nsprings;
    /* Jumpspring animation state (original JumpspringAnimCtrl $070e, JumpspringTimer $0786,
     * JumpspringForce $06db): js_anim 0 = idle, 1..4 = animation steps with the
     * Jumpspring_Y_PosData index js_anim - 1; js_timer counts down every frame (reloaded with 4
     * when it expires while animating, which advances js_anim); js_force_hi is set when A is
     * freshly pressed during compression (JumpspringForce $f4 instead of the default $f9);
     * js_spring is the animating spring index + 1.  In the original the animation step advances
     * after the handler has drawn the frame, so js_draw_anim / js_draw_y remember what the
     * handler drew this tick. */
    int js_anim, js_timer, js_force_hi, js_spring, js_draw_anim, js_draw_y;

    /* Water areas (2-2, 7-2): area objects and enemies.
     *   whirlpools  - Hole_Empty in a water area (ProcessWhirlpools): left extent = col*16 - 16
     *                 and Whirlpool_Length (96/160/128); the player inside [left, left+len] is
     *                 pulled 1 px towards the centre on odd frames and receives extra gravity
     *                 force $10 with the vertical speed clamped at 1 (Whirlpool_Flag).
     *   frenzy_buf  - EnemyFrenzyBuffer ($06cb): 18 = $12 (Spiny: dropped by a live Lakitu,
     *                 handled by LakituAndSpinyHandler), 20 = $14 (FlyingCheepCheep of
     *                 2-3/7-3/8-4), 23 = $17 (BulletBillCheepCheep: swimming cheep cheeps in
     *                 water), 0 = none.
     *   lakitu_reappear - LakituReappearTimer ($06d1): incremented at every 128-frame
     *                 FrenzyEnemyTimer expiry while no Lakitu is in slots 0..4; at 7 a new
     *                 Lakitu is created at ScreenRight + $20, Y = $20 (4-1, 6-1, 8-2).
     *   scroll_amount - ScrollAmount ($0775): whole pixels the camera scrolled this frame
     *                 (0..2), used by PlayerLakituDiff together with the player's X speed.
     *   frenzy_trig - AreaFrenzy area objects: they fire once when the renderer reaches their
     *                 column (camera left = (col - 22) * 16), like ScrollLockObject.
     *   bitm_filter - BitMFilter ($06dd): cycles through the 8 Enemy17YPosData rows before a
     *                 cheep spawn Y is reused.
     *   bubbles     - ProcAirBubbles: three decorative bubbles ($74, palette 2) rising from
     *                 the player's mouth; air_bubble_timer = AirBubbleTimer ($0792).
     *   water_pipe_* - PipeDwnS on the sideways water pipe (metatile $6c): pipe_scene 11
     *                 (SideExitPipeEntry) walks the player right at 0.5 px/frame until the
     *                 16-px boundary (stop x = pipe column * 16 + 2) while ChangeAreaTimer counts
     *                 down; then the flagpole ending area loads at entrance page 11. */
    struct { float left; int len; } whirlpools[5];
    int nwhirl;
    int frenzy_buf;
    struct { float trigger_x; int kind; int done; } frenzy_trig[8];
    int nfrenzy;
    int bitm_filter;
    int lakitu_reappear;
    int scroll_amount;
    struct { float x; int y, dummy, on; } bubbles[3];
    int air_bubble_timer;
    float water_pipe_stop_x;
    int water_pipe_col;

    EnemyDef spawns[MAX_SPAWNS];
    uint8_t spawn_done[MAX_SPAWNS];
    int nspawns, spawn_next;

    /* level end / castle */
    bool has_flag;
    float flag_x, flag_y; /* flag_y: Y of the flag on the pole: 48 at the top, slides down 2 px/frame to 171 */
    /* flag_phase: 0 = not grabbed, 1 = FlagpoleSlide: the player slides down to Player_Y_Position
     * $9e (feet 190) and waits until the flag has reached the bottom ($aa = 170); 2 = PlayerEndLevel:
     * hop off the pole (+14 px, 24 frames, +4 px, drop to the ground) and walk to the castle;
     * 3 = inside the castle (star flag, timer drain, fireworks).  flag_timer counts frames
     * inside phases 1/2. */
    int flag_col, flag_base_row, flag_phase, flag_timer, flag_bonus;
    /* Flagpole floatey number (FlagpoleRoutine / FlagpoleGfxHandler):
     *   flag_score_idx  - FlagpoleScore (0..4 -> 5000 / 2000 / 800 / 400 / 100 points),
     *                     chosen in FlagpoleCollision by the Player_Y_Position thresholds
     *                     FlagpoleYPosData ($18, $22, $50, $68, $90);
     *   flag_fnum_y     - FlagpoleFNum_Y_Pos: 176 ($b0) when the flagpole is decoded, rises
     *                     2 px/frame (FlagpoleFNum_YMFDummy) while the flag slides down, and
     *                     stops at GiveFPScr (52 after the regular 62-frame slide);
     *   flag_score_paid - the points were awarded by GiveFPScr (AddToScore) once. */
    int flag_score_idx, flag_score_paid;
    float flag_fnum_y;
    bool has_castle;
    int castle_col, castle_row;
    bool has_bridge;
    int bridge_col, bridge_row, bridge_len;
    bool bridge_collapsed;
    int bridge_timer;
    bool has_axe;
    int axe_col, axe_row, axe_taken;
    bool has_exit_pipe;
    int exit_pipe_col, exit_pipe_row, exit_pipe_area, exit_pipe_page;
    bool has_star_flag;
    float star_flag_x, star_flag_y;
    int star_flag_y_cur;
    int clear_timer;
    int fireworks_left, fireworks_timer;
    int star_flag_state; /* 5 / 3 / 0 for timer digit 1 / 3 / 6: offsets the firework launch pattern */
    bool level_finished;
    int next_world, next_level;
    int ending_phase, ending_timer;
    /* Castle ending of x-4 (original VictoryMode after HandleAxeMetatile, 12127):
     *   victory_phase 0 = none, 1 = BridgeCollapse + Bowser fall (VictoryMode task 0),
     *   2 = PlayerVictoryWalk: auto-walk right while the screen scrolls one page right
     *       at 1.5 px/frame (task 2), 3 = PrintVictoryMessages at the mushroom retainer /
     *       princess object (task 3):
     *         worlds 1-7 - "THANK YOU MARIO!" then "BUT OUR PRINCESS IS IN / ANOTHER
     *         CASTLE!"; after 380 frames player_end_world loads the next world's card;
     *         world 8 - "THANK YOU MARIO! / YOUR QUEST IS OVER. / WE PRESENT YOU A NEW
     *         QUEST. / PUSH BUTTON B / TO SELECT A WORLD"; when the primary message counter
     *         reaches 7 (frame 447) phase 4 begins.
     *   4 = PlayerEndWorld for world 8 (task 4): WorldEndTimer = 6 interval-timer units
     *       counts down in victory_end_timer (about 126 frames); after it expires B starts
     *       TerminateGame -> title screen with PrimaryHardMode set (WorldSelectEnableFlag).
     *   (player_end_world's GM_VICTORY branch remains the fallback when finish_level ends
     *   world 8-4 without the axe.)
     *   collapse_step = BridgeCollapseOffset (0 axe, 1 chain, 2..14 bridge tiles right to
     *       left); victory_dest_x = DestinationPageLoc * 256; victory_scroll_frac =
     *       ScrollFractional; victory_timer counts frames of the current phase;
     *       victory_end_timer = WorldEndTimer ($07a1, an interval timer). */
    int victory_phase, victory_timer, collapse_step, victory_scroll_frac;
    int victory_end_timer;
    /* World 4-4 loop commands (ProcLoopCommand 7826 / ExecGameLoopback 7796): 0 = waiting
     * for the page-5 check (top path, Player_Y_Position $40), 1 = passed it / waiting for
     * the page-9 check (lowest floor, $b0; repeats after a failed rewind), 2 = both passed
     * (the next screen is Bowser's bridge). */
    int loop44;
    /* World 7-4 loop commands (LoopCmdWorldNumber 6, pages 4/5/6 then 8/9/10; multi-part
     * checks in groups of three): loop74_stage = passed group (0/1/2), loop74_tries = checks
     * seen in the current group (0..2), loop74_ok = passed checks in the current group. */
    int loop74_stage, loop74_tries, loop74_ok;
    /* Seamless loop tape of 4-4 / 7-4 (ExecGameLoopback 7796): the original rewinds the area
     * parser four pages and keeps the screen/player pixels untouched; the already rendered
     * columns stay in the nametables, and the columns re-rendered at the parser front come
     * from the rewound data pages.  The port models that by keeping the physical camera and
     * player coordinates in place and materialising the future columns from the pristine
     * logical level:
     *   loop_base_grid/cell/content - pristine area columns 0..lvl->width-1 (saved after the
     *                                 area objects are applied, before any block is bumped);
     *   loop_ready                  - 1 for 4-4 / 7-4 (base arrays valid);
     *   loop_shift                  - physical column = logical column + loop_shift for the
     *                                 current tail (64 columns = 4 pages; every further loopback
     *                                 rebases the whole world 4 pages to the left so the tape
     *                                 never grows and the physical coordinates stay bounded);
     *   loop_r_col                  - logical column re-rendered at the start of that tail
     *                                 (16 * target page: 1 or 5 in 4-4, 2 or 6 in 7-4). */
    uint8_t loop_base_grid[LOOP_BASE_W * MAX_ROWS];
    uint8_t loop_base_cell[LOOP_BASE_W * MAX_ROWS];
    uint8_t loop_base_content[LOOP_BASE_W * MAX_ROWS];
    int loop_ready, loop_shift, loop_r_col;
    float victory_dest_x;
    /* $35 retainer object of the castle ending: mushroom retainer / Toad in worlds 1-7
     * (EnemyGraphicsTable row $a2) and Princess Peach in world 8 (row $9c). */
    bool has_toad;
    float toad_x, toad_y;

    /* Bowser flame timers shared by the whole area (original FrenzyEnemyTimer $078f and
     * BowserFlameTimerCtrl $0367): the 1-4 enemy stream contains a $15 Bowser-flame frenzy
     * record at x=1664 that launches a flame from the right screen edge before Bowser arrives
     * and advances BowserFlameTimerCtrl once, so Bowser's first mouth flame uses index 1. */
    int frenzy_timer, bowser_flame_ctrl;
    /* Scripted pipe / area transitions:
     *   0 = none
     *   1..3 = pipe-intro scene before 1-2 (original L_GroundArea10): 1 walking right,
     *          2 behind the pipe, 3 inside the pipe waiting for the area change
     *   4 = sinking into an enterable vertical pipe (1-1 fourth pipe -> bonus coin room)
     *   5..6 = bonus room exit pipe: 5 walking into the sideways pipe, 6 waiting inside
     *   7,9 = 1-2 exit pipe: 7 walking into the sideways pipe, 9 waiting inside
     *   8 = rising out of the pipe in 1-1 after the bonus room / the 1-2 exit pipe
     *       (AltEntranceControl = 2, EntrMode2) */
    int pipe_scene, pipe_timer;
    float emerge_stop_y;        /* pipe top Y where the player stops rising in scene 8 */
    EnterPipe enter_pipes[8];   /* enterable vertical pipes of the current area (1-1 col 57, 1-2 col 103) */
    int n_enter_pipes, bonus_room; /* bonus_room: area 66 coin room 0..4 selected by the current pipe */
    int bonus_water;               /* 1: the current bonus sink/completion is the underwater area 0 */
    int pipe_area, pipe_page;      /* 8-4 pipe route: destination of the pipe being sunk into
                                    * (area 101 page P or area 2 = underwater tunnel) */

    /* Cloud bonus areas and vines (original CloudTypeOverride, AltEntranceControl, JoypadOverride,
     * VineFlagOffset / VineHeight / VineStart_Y_Position, Setup_Vine / VineObjectHandler):
     *  - cloud_override / cloud_area / bg_ctrl come from the loaded area (CLOUD_LEVEL_DAY/NIGHT);
     *  - alt_entrance: 2 = VineEntr (entered the cloud through the vine), 3 = CloudExit (fell
     *    out of the cloud sky and dropped back into the main area from the top);
     *  - vine_flag: VineFlagOffset = number of vine pieces (1 = main area 48 px vine,
     *    2 = cloud 96 px vine); vine_top: top Y of the growing piece; vine_height: 0..48/96;
     *  - vine_block_col / vine_dest_area: main-area vine block column and its destination area
     *    (43 = day sky, 52 = night sky); vine_blocked_cell: cloud hole cell that never turns
     *    into a climbing metatile;
     *  - cam_max_x: rightmost camera scroll (the cloud areas end at their scroll lock object). */
    int cloud_override, cloud_area, bg_ctrl, alt_entrance;
    int vine_flag, vine_height;
    float vine_top, vine_start_y;
    int vine_block_col, vine_dest_area, vine_blocked_cell;
    float cam_max_x;

    /* Secret warp zone (World 1-2: the sideways exit pipe leads to the warp room on page 11 of
     * the same underground area, columns 176..191: three warp pipes at columns 178/182/186 on
     * the floor, the "WELCOME TO WARP ZONE!" banner and numbers 4-3-2).
     *   warp_room   - 1 while the player is in the warp room: the camera is locked on the room
     *                 (cam_max_x = 2816), the piranha plants of the pipes are not spawned and
     *                 the banner is drawn over the black background;
     *   warp_zone   - WarpZoneControl (ScrollLockObject_Warp, 3566): 4 for world 1 (numbers
     *                 4-3-2), 5 for other underground warp rooms, 6 for ground ones (8-7-6);
     *                 non-zero makes the three pipes enterable warp pipes;
     *   warp_pipe_idx - which of the three pipes the player is sinking into (0 = left, 1 =
     *                 middle, 2 = right): HandlePipeEntry picks the world from the
     *                 WarpZoneNumbers table at (warp_zone & 3) * 4 + index. */
    int warp_room, warp_zone, warp_pipe_idx;

    /* Pause (original PauseRoutine 851 + SoundEngine pause mode 15054):
     *   paused      - GamePauseStatus d0: while set, game_tick skips the timers, FrameCounter and
     *                 the whole game logic (the picture, timer, enemies and music stay frozen);
     *   pause_timer - GamePauseTimer ($0777): reloaded with $2b (43) on every toggle, decrements
     *                 every frame and ignores Start while it runs;
     *   pause_snd   - frames left of the 42-frame pause/resume blip (PauseSoundQueue 1/2,
     *                 PlayPause: square 1 tones $44/$64).  During the blip, and for as long as
     *                 the game stays paused, the SFX voices are silent and the music is frozen
     *                 (PauseModeFlag); after the resume blip the music continues from its position. */
    int paused, pause_timer, pause_snd;

    /* title/menu */
    int title_sel; /* 0 = 1 PLAYER GAME, 1 = 2 PLAYER GAME */
    int top_score;
    int tick;
    bool pad_prev_a, pad_prev_b, pad_prev_start, pad_prev_select; /* edge detection in game_tick */
    uint32_t rng;
    int transition;
    bool hard_mode;

    /* stats for tests */
    int stat_frames, stat_max_x, stat_enemies_killed, stat_blocks_hit, stat_coins;
    /* last sound-effect request (for tests) */
    int last_sfx, last_sfx_tick, sfx_count;
} Game;

void game_init(Game *g);
void game_return_to_title(Game *g);
void game_start(Game *g, int two_players, int world, int level);
void game_begin_level(Game *g, int world, int level);
void game_tick(Game *g, GameInput in);
/* Music track (MUSIC_* id from sounds.h, or MUSIC_NONE = -1) the current state should play:
 * area theme, star power, pipe-intro jingle, the time-running-out jingle and the fast
 * hurry-up variants of the area themes. */
int game_music_track(const Game *g);

/* shared helpers (render/test) */
/* Firebar helpers (ProcFirebar / GetFirebarPosition): is_firebar(type) covers the five original
 * firebar identifiers; game_firebar_ball writes the signed offset of ball `idx` from the centre
 * (idx 0..4 short, 0..10 long) and returns the number of balls. */
bool game_is_firebar(int type);
int game_firebar_balls(const Enemy *e);
void game_firebar_ball(const Enemy *e, int idx, int *dx, int *dy);
bool game_cell_solid(const Game *g, int c, int r);
int game_tile_at(const Game *g, int c, int r);
/* Screen X of a world-space sprite.  The background grid is painted at
 * c * TS - (int)floorf(cam_x), so sprites subtract the same integer camera and integer
 * world X (the original keeps positions in whole pixels).  floorf(x - cam_x) rounds
 * differently whenever cam_x has a fractional part and leaves a sprite one pixel off
 * the tiles it is supposed to hide behind. */
int game_world_sx(const Game *g, float x);
/* Point value and tile text for a floatey number control index (1..11): 100, 200, 400,
 * 500, 800, 1000, 2000, 4000, 5000, 8000; index FLOATEY_CONTROL_1UP (11) = 1-UP. */
int game_floatey_points(int control);
/* World number (1..8) the warp zone pipe `pipe` (0 = left, 1 = middle, 2 = right) leads to for
 * the active WarpZoneControl (original WarpZoneNumbers table + HandlePipeEntry, 12270). */
int game_warp_number(const Game *g, int pipe);
/* Fill pal[32] with the current area's 32-byte NES palette (4 BG + 4 sprite palettes): the
 * base palette of the area type, the level's BackgroundColorCtrl / AreaStyle overrides
 * (per-level day / night / snow / mushroom looks) and ColorRotation on BG palette 3. */
void game_area_palette(const Game *g, uint8_t pal[32]);

#endif
