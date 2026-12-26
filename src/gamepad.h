#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include "game.h"

/*
 * SDL2 GameController (gamepad / joystick) support, up to two pads:
 *   pad 1 (first opened controller) -> player 1 input
 *   pad 2 (second opened controller) -> player 2 input
 * The keyboard stays active in parallel: gamepad_poll() only ORs the pad state into the
 * GameInput structs already filled from the keyboard by read_pad().
 *
 * Mapping (documented in the F1 help overlay and README):
 *   D-pad / left stick (deadzone 0.5) -> NES D-pad (up/down/left/right)
 *   A (bottom face button)            -> NES A (jump)
 *   B (right) / X (left) / LB / RB / triggers -> NES B (run / fire)
 *   START                              -> Start (start / pause)
 *   BACK (Select)                      -> Select
 *
 * Hot-plugging is handled from the SDL_CONTROLLERDEVICEADDED / REMOVED events forwarded to
 * gamepad_handle_event().  Everything is safe when SDL controller support or hardware is
 * unavailable (the functions simply report no pad input).
 */

typedef struct {
    bool up, down, left, right;
    bool a, b;
    bool start, select;
} GamepadState;

/* Pure mapping helpers (exposed for the automated tests).  All of them OR into the output
 * (they never clear bits that are already set), matching the keyboard+gamepad merge. */
void gamepad_stick_to_dpad(float x, float y, GamepadState *st);
void gamepad_map_state(const GamepadState *st, GameInput *out);

/* Initialize the controller subsystem and open the first two connected game controllers.
 * Returns false if SDL controller support is unavailable (no hardware is not an error). */
bool gamepad_init(void);
void gamepad_shutdown(void);

/* Feed one SDL event: opens pads on SDL_CONTROLLERDEVICEADDED (device index) and closes the
 * matching pad on SDL_CONTROLLERDEVICEREMOVED (instance id).  Other events are ignored. */
void gamepad_handle_event(const SDL_Event *ev);

/* OR pad 1 into p1 and pad 2 into p2 (NULL pointers are allowed and ignored). */
void gamepad_poll(GameInput *p1, GameInput *p2);

/* Number of currently opened controllers (0..2). */
int gamepad_count(void);

#endif /* GAMEPAD_H */
