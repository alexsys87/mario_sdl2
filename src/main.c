/*
 * Super Mario Bros. (World) -- own C11 + SDL2 port.
 * No emulator, no third-party libraries except SDL2 core; no ROM is present at runtime.
 * CHR/palettes/level data and sound PCM were extracted from the original game data
 * at development time into assets.h / levels.h / sfx_pcm.h.
 */
#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "devmenu.h"
#include "filter.h"
#include "game.h"
#include "modpack.h"
#include "gamepad.h"
#include "help.h"
#include "render.h"
#include "sfx.h"
#include "sounds.h"

#define APP_TITLE "Super Mario Bros."
#define HISCORE_NAME "MarioSDL2C"

static void read_pad(const Uint8 *ks, GameInput *p1, GameInput *p2) {
    memset(p1, 0, sizeof(*p1));
    memset(p2, 0, sizeof(*p2));
    p1->up = ks[SDL_SCANCODE_UP]; p1->down = ks[SDL_SCANCODE_DOWN];
    p1->left = ks[SDL_SCANCODE_LEFT]; p1->right = ks[SDL_SCANCODE_RIGHT];
    p1->a = ks[SDL_SCANCODE_X]; p1->b = ks[SDL_SCANCODE_Z];
    p1->start = ks[SDL_SCANCODE_RETURN];
    p1->select = ks[SDL_SCANCODE_BACKSPACE] || ks[SDL_SCANCODE_RSHIFT];
    p2->up = ks[SDL_SCANCODE_W]; p2->down = ks[SDL_SCANCODE_S];
    p2->left = ks[SDL_SCANCODE_A]; p2->right = ks[SDL_SCANCODE_D];
    p2->a = ks[SDL_SCANCODE_PERIOD]; p2->b = ks[SDL_SCANCODE_COMMA];
    p2->start = ks[SDL_SCANCODE_K]; p2->select = ks[SDL_SCANCODE_J];
}

static void tick_and_render(App *app, Game *g, GameInput in) {
    game_tick(g, in);
    render_frame(app->ren, g);
}

/* Background music: the track wanted by the game state (see game_music_track in game.c) is
 * started whenever it changes; the audio callback crossfades between tracks.  Pause mode
 * (original PauseModeFlag): while the game is paused, or while the 42-frame pause/resume blip
 * is still playing, the music is frozen at its current position and resumes from there. */
static int g_music_current = MUSIC_NONE;
static int g_music_frozen = 0;
static void update_music(const Game *g) {
    int want = game_music_track(g);
    if (want != g_music_current) {
        g_music_current = want;
        sounds_music(want);
    }
    int frozen = ((g->mode == GM_PLAY || g->mode == GM_DEAD) && (g->paused || g->pause_snd > 0)) ? 1 : 0;
    if (frozen != g_music_frozen) {
        g_music_frozen = frozen;
        sounds_music_frozen(frozen);
    }
}

static int run_smoke(App *app, const char *shot_path, const char *shot_title_path) {
    static Game g;
    game_init(&g);
    int frames = 0, game_frames = 0, max_x = 0, shots = 0, title_shot = 0;
    int jumping = 0, release_timer = 0;
    bool started = false;
    if (shot_title_path) {
        render_frame(app->ren, &g);
        SDL_RenderPresent(app->ren);
        if (app_save_screenshot(app->ren, shot_title_path)) {
            printf("Smoke title screenshot: %s\n", shot_title_path);
            title_shot = 1;
        }
    }
    for (int f = 0; f < 2500; f++) {
        GameInput in;
        memset(&in, 0, sizeof(in));
        if (g.mode == GM_TITLE) {
            if ((f % 8) == 4) in.start = true;
        } else if (g.mode == GM_PLAY) {
            in.right = true;
            in.b = true;
            /* wait while a piranha plant is sticking out of (or rising from) a pipe ahead */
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
                if (need && release_timer == 0) jumping = 1;
            }
            if (release_timer > 0 && !(jumping && !g.p.on_ground)) release_timer--;
            in.a = (jumping && (g.p.on_ground || (g.p.vy < 0 && release_timer == 0)));
            if (g.p.on_ground && jumping && release_timer > 0) in.a = 0;
        } else {
            jumping = 0; release_timer = 0;
        }
        tick_and_render(app, &g, in);
        frames = f + 1;
        if (g.mode == GM_PLAY) {
            if (!started) { started = true; game_frames = 0; }
            game_frames++;
            if ((int)g.p.x > max_x) max_x = (int)g.p.x;
            if (shot_path && !shots && g.p.x >= 330.0f) {
                SDL_RenderPresent(app->ren);
                if (app_save_screenshot(app->ren, shot_path)) {
                    printf("Smoke screenshot: %s (x=%d)\n", shot_path, (int)g.p.x);
                    shots = 1;
                }
            }
            if (game_frames >= 900) break;
        }
    }
    printf("Smoke test: frames=%d mode=%d level=%d-%d game_frames=%d max_x=%d enemies_killed=%d blocks=%d\n",
           frames, g.mode, g.world, g.level, game_frames, max_x, g.stat_enemies_killed, g.stat_blocks_hit);
    bool ok = started && game_frames >= 300 && max_x >= 200 && (g.mode == GM_PLAY || g.mode == GM_DEAD);
    if (!ok) {
        fprintf(stderr, "Smoke test FAILED\n");
        return 1;
    }
    printf("Smoke test passed: title -> 1-1 -> player ran to x=%d (max_x=%d)\n", (int)g.p.x, max_x);
    (void)title_shot;
    return 0;
}

int main(int argc, char *argv[]) {
    bool noaudio = false, maxspeed = false, hard_mode = false;
    int max_frames = 0, start_world = 0, start_level = 0;
    const char *shot = NULL, *shot_title = NULL, *start_mod = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("Super Mario Bros. (own C11 + SDL2 port)\n"
                   "  --level W-L        start on world W (1-8), level L (1-4)\n"
                   "  --hard             PrimaryHardMode (world-select hard mode: hard-mode enemies\n"
                   "                     everywhere, e.g. Podoboos and extra firebars in 1-4)\n"
                   "  --noaudio          disable sound\n"
                   "  --maxspeed         no frame pacing\n"
                   "  --frames N         quit after N frames\n"
                   "  --smoke-test       deterministic hidden-window smoke test\n"
                   "  --filter NAME      video filter: off, linear, sharp, scanlines, scale2x, xbr2x, crt\n"
                   "  --mod NAME         start with PNG mod pack from mods/NAME (or 'original')\n"
                   "  --shot FILE        smoke-test BMP screenshot of 1-1\n"
                   "  --shot-title FILE  smoke-test BMP screenshot of title\n"
                   "Player 1: arrows, Z = B (run/fire), X = A (jump), Enter = Start, Backspace/RShift = Select\n"
                   "Player 2: W/A/S/D, comma = B, period = A, K = Start, J = Select\n"
                   "Gamepad (SDL2 GameController, pad 1 = P1, pad 2 = P2): D-pad/left stick = move, "
                   "A = jump, B/X/LB/RB/triggers = run/fire, Start = Start/pause, Back = Select\n"
                   "F1 = controls help (press F1 or any key to close), F2 = video filter, F3 = mod pack, "
#if ENABLE_DEV_MENU
                   "F9 = developer menu, "
#endif
                   "F11 / Alt+Enter = fullscreen, Esc = quit\n");
            return 0;
        } else if (!strcmp(argv[i], "--hard")) hard_mode = true;
        else if (!strcmp(argv[i], "--noaudio")) noaudio = true;
        else if (!strcmp(argv[i], "--maxspeed")) maxspeed = true;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) max_frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--filter") && i + 1 < argc) filter_set_by_name(argv[++i]);
        else if (!strcmp(argv[i], "--mod") && i + 1 < argc) start_mod = argv[++i];
        else if (!strcmp(argv[i], "--shot-title") && i + 1 < argc) shot_title = argv[++i];
        else if (!strcmp(argv[i], "--level") && i + 1 < argc) {
            int w = 0, l = 0;
            if (sscanf(argv[++i], "%d-%d", &w, &l) == 2 && w >= 1 && w <= 8 && l >= 1 && l <= 4) {
                start_world = w; start_level = l;
            }
        }
    }

    App app;
    if (!app_init(&app, argc, argv, APP_TITLE, SCREEN_W, SCREEN_H)) return 1;
    if (!render_init(app.ren)) {
        fprintf(stderr, "render_init failed: %s\n", SDL_GetError());
        app_shutdown(&app);
        return 1;
    }
    if (app.smoke) {
        int rc = run_smoke(&app, shot, shot_title);
        render_shutdown();
        app_shutdown(&app);
        return rc;
    }

    SDL_RenderSetVSync(app.ren, 0);
    bool audio_ok = false;
    if (!noaudio) {
        audio_ok = sfx_init();
        if (audio_ok) sounds_build();
    }
    static Game g;
    game_init(&g);
    if (hard_mode) g.hard_mode = true;
    if (start_world > 0) game_start(&g, 1, start_world, start_level);
    gamepad_init(); /* optional SDL2 GameControllers (hot-plug handled in the event loop) */
    modpack_init();
    if (start_mod) modpack_select_by_name(start_mod);

    bool running = true;
    int frames = 0;
    const double fps = 60.0; /* playfield/timers at 60 Hz */
    Uint64 freq = SDL_GetPerformanceFrequency();
    Uint64 period = (Uint64)((double)freq / fps);
    Uint64 next = SDL_GetPerformanceCounter() + period;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (!app_event(&app, &ev)) { running = false; break; }
            gamepad_handle_event(&ev);
            /* F1 = controls help (never while the dev menu is open: the menu swallows F1);
             * F9 = dev menu.  Both overlays freeze the game and consume Esc while open. */
            if (filter_handle_event(&ev)) continue;
            if (modpack_handle_event(&ev)) continue;
            if (!devmenu_is_open() && help_handle_event(&ev)) continue;
            if (devmenu_handle_event(&ev, &g)) continue;
            if (ev.type == SDL_KEYDOWN && !ev.key.repeat && ev.key.keysym.sym == SDLK_ESCAPE) { running = false; break; }
        }
        if (!running) break;
        const Uint8 *ks = SDL_GetKeyboardState(NULL);
        GameInput p1, p2;
        read_pad(ks, &p1, &p2);
        gamepad_poll(&p1, &p2); /* OR connected pads into the keyboard state (pad 1 = P1, pad 2 = P2) */
        GameInput use = p1;
        if (g.mode == GM_PLAY && (g.cur_player & 1) == 1) use = p2;
        else if (g.mode == GM_TITLE || g.mode == GM_GAMEOVER || g.mode == GM_VICTORY || g.mode == GM_INTRO) {
            /* On title/gameover any player's Start works; Select/Start on P2 also accepted. */
            use.start = p1.start || p2.start;
            use.select = p1.select || p2.select;
            use.left = p1.left || p2.left; use.right = p1.right || p2.right;
        }
        /* PauseRoutine reads SavedJoypad1Bits: only player 1's Start toggles the pause, also
         * when it is Luigi's turn in 2P. */
        if (g.mode == GM_PLAY || g.mode == GM_DEAD) use.start = p1.start;
        if (devmenu_is_open() || help_is_open()) {
            render_frame(app.ren, &g);
            if (help_is_open()) help_render(app.ren);
            else devmenu_render(app.ren, &g);
            if (audio_ok && !g_music_frozen) {
                g_music_frozen = 1;
                sounds_music_frozen(1);
            }
        } else {
            tick_and_render(&app, &g, use);
            devmenu_render(app.ren, &g);
            if (audio_ok) update_music(&g);
        }
        filter_draw_toast(app.ren);
        modpack_draw_toast(app.ren);
        SDL_RenderPresent(app.ren);
        frames++;
        if (max_frames > 0 && frames >= max_frames) break;
        if (!maxspeed) {
            Uint64 now = SDL_GetPerformanceCounter();
            if (now < next) {
                Uint32 ms = (Uint32)(((next - now) * 1000 + freq - 1) / freq);
                if (ms > 0) SDL_Delay(ms);
            } else if (now - next > period * 4) next = now + period;
            next += period;
        }
    }
    gamepad_shutdown();
    modpack_shutdown();
    if (sfx_available()) sfx_shutdown();
    render_shutdown();
    app_shutdown(&app);
    (void)HISCORE_NAME;
    return 0;
}

