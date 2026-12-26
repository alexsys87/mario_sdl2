#ifndef DEVMENU_H
#define DEVMENU_H

/*
 * Developer / Engineering menu for testing.
 * Set ENABLE_DEV_MENU to 0 (or pass -DENABLE_DEV_MENU=0) to strip the entire
 * developer menu and all cheats from release builds.
 */
#ifndef ENABLE_DEV_MENU
#define ENABLE_DEV_MENU 1
#endif

#if ENABLE_DEV_MENU

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

struct Game;

/* Target types for warping (used by devmenu.c and game_dev_warp in game.c). */
enum {
    DEV_WARP_MAIN = 0,
    DEV_WARP_BONUS,
    DEV_WARP_PIPE_INTRO,
    DEV_WARP_CLOUD_DAY,
    DEV_WARP_CLOUD_NIGHT,
    DEV_WARP_EXIT_AREA
};

/* Handle one SDL event. Returns true if consumed by the dev menu.
 * F9 toggles the menu open/closed (F1 is the controls help overlay, see help.h). */
bool devmenu_handle_event(const SDL_Event *ev, struct Game *g);

/* Returns true while the dev menu overlay is open (main loop pauses simulation). */
bool devmenu_is_open(void);

/* Draw the dev menu overlay when open, or a compact corner badge when any cheat is active. */
void devmenu_render(SDL_Renderer *ren, const struct Game *g);

/* Cheat flag queries used by game.c. */
bool devmenu_god_mode(void);
bool devmenu_inf_lives(void);
bool devmenu_high_jump(void);

/* SHOW SECRETS overlay flag (dev menu item before HARD MODE).  Purely visual: when enabled,
 * devmenu_render() draws item badges over every block that still hides something, frames the
 * invisible hidden blocks and puts arrows over the enterable pipes (see devmenu.c). */
bool devmenu_show_secrets(void);

/* Markers of the SHOW SECRETS overlay, exposed for the automated tests.  Both functions only
 * report something while a level is on screen (GM_PLAY / GM_DEAD) and return the number of
 * entries written to out (at most max).
 *   DevSecretMark - a block cell that still hides an item: question block with something other
 *     than a single coin (mushroom / flower, star, 1-UP), brick item block (star, vine, ...),
 *     multi-coin brick or invisible hidden block (CT_HIDDEN, 1-UP or coin), content != ITEM_NONE.
 *     content is the ITEM_* that will actually come out: a super mushroom block reports
 *     ITEM_FLOWER while Mario is big/fiery.  sx/sy = screen pixels of the cell's top-left corner
 *     (camera applied).
 *   DevPipeArrow - an enterable pipe.  dir 0 = vertical pipe (stand on top, press Down):
 *     sx = pipe centre, sy = pipe top.  dir 1 = sideways pipe (walk/swim right into it):
 *     sx = left edge of the mouth, sy = vertical centre of the mouth (screen pixels).
 *     On 8-4 the four trap pipes (cols 51/132/212/266, which reload page 1) are not listed
 *     here: devmenu_maze_hints() reports them as red RESET tags instead.
 *   DevMazeHint - maze guidance on 4-4 / 7-4 / 8-4 (see below). */
typedef struct {
    int sx, sy;
    uint8_t cell, content;
} DevSecretMark;

typedef struct {
    int sx, sy;
    uint8_t dir;
} DevPipeArrow;

/* Maze guidance hints of the SHOW SECRETS overlay for the loop/maze levels 4-4, 7-4, 8-4
 * (and the 8-4 underwater tunnel).  Purely visual, exposed for the automated tests:
 *   dir  0 = down, 1 = right, 2 = up, 3 = left (direction to move);
 *   kind 0 = route arrow (gold: run/jump this way), 1 = reset trigger (red RESET tag: a failed
 *            loop check / trap pipe here rewinds the maze or the 8-4 section to its start);
 *   sx,sy = screen pixels of the arrow/tag centre (camera applied).  The 4-4/7-4 loop-check
 *           tags are pinned to the right screen edge while the check is still ahead and sit at
 *           the height of the required platform; 8-4 trap-pipe tags sit above the pipe mouth.
 *           Route arrows are culled once they leave the screen. */
typedef struct {
    int sx, sy;
    uint8_t dir, kind;
} DevMazeHint;

int devmenu_secret_marks(const struct Game *g, DevSecretMark *out, int max);
int devmenu_pipe_arrows(const struct Game *g, DevPipeArrow *out, int max);
int devmenu_maze_hints(const struct Game *g, DevMazeHint *out, int max);

/* Jump directly to any main level (1-1..8-4) or sublevel (implemented in game.c). */
void game_dev_warp(struct Game *g, int target_kind, int world, int level);

/* Optional programmatic helpers (e.g. for automated tests). */
void devmenu_set_open(bool open);
void devmenu_set_god_mode(bool on);
void devmenu_set_inf_lives(bool on);
void devmenu_set_high_jump(bool on);
void devmenu_set_show_secrets(bool on);

#else /* !ENABLE_DEV_MENU */

#define devmenu_handle_event(ev, g) (false)
#define devmenu_is_open()           (false)
#define devmenu_render(ren, g)      ((void)0)
#define devmenu_god_mode()          (false)
#define devmenu_inf_lives()         (false)
#define devmenu_high_jump()         (false)
#define devmenu_show_secrets()      (false)
#define devmenu_secret_marks(g, out, max) (0)
#define devmenu_pipe_arrows(g, out, max)  (0)
#define devmenu_maze_hints(g, out, max)   (0)
#define devmenu_set_open(open)      ((void)0)
#define devmenu_set_god_mode(on)    ((void)0)
#define devmenu_set_inf_lives(on)   ((void)0)
#define devmenu_set_high_jump(on)   ((void)0)
#define devmenu_set_show_secrets(on) ((void)0)

#endif /* ENABLE_DEV_MENU */

#endif /* DEVMENU_H */
