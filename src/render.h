#ifndef RENDER_H
#define RENDER_H

#include <SDL2/SDL.h>
#include "game.h"

bool render_init(SDL_Renderer *ren);
void render_shutdown(void);
void render_frame(SDL_Renderer *ren, const Game *g);

#endif
