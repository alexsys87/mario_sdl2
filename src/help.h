#ifndef HELP_H
#define HELP_H

#include <SDL2/SDL.h>
#include <stdbool.h>

/* Controls help overlay (F1).  Purely visual and available in every build (not a dev cheat):
 *   F1 while closed -> open the controls panel (the main loop pauses the game while open);
 *   any non-repeat key press while open (F1, Esc or any other key) -> close it; the key is
 *   consumed so Esc closes the help, not the game.  Key releases while open are consumed too.
 * help_handle_event returns true when it consumed the event. */
bool help_handle_event(const SDL_Event *ev);
bool help_is_open(void);
void help_render(SDL_Renderer *ren);
void help_set_open(bool open);

#endif /* HELP_H */
