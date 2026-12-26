/* Dev helper: render a level frame to BMP without showing a window.
 * Usage: shotlevel <world> <level> <frames> <out.bmp> [player_x] [cam_x] [player_y]
 * If player_y > 0 the player is dropped from that screen y (to test landing on lifts).
 */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "game.h"
#include "render.h"

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: shotlevel W L frames out.bmp [px] [cam] [py]\n"); return 2; }
    int world = atoi(argv[1]), level = atoi(argv[2]), frames = atoi(argv[3]);
    const char *out = argv[4];
    int px = argc > 5 ? atoi(argv[5]) : 0;
    int cam = argc > 6 ? atoi(argv[6]) : 0;
    int py = argc > 7 ? atoi(argv[7]) : 0;
    char *fake_argv[] = { (char *)"shotlevel", (char *)"--smoke-test", NULL };
    App app;
    if (!app_init(&app, 2, fake_argv, "shotlevel", SCREEN_W, SCREEN_H)) return 1;
    if (!render_init(app.ren)) { app_shutdown(&app); return 1; }
    static Game g;
    game_init(&g);
    game_start(&g, 1, world, level);
    GameInput in; memset(&in, 0, sizeof(in));
    for (int i = 0; i < 115; i++) game_tick(&g, in); /* pass intro */
    if (cam > 0) { g.cam_x = (float)cam; if (px <= 0) px = cam + 60; }
    if (px > 0) { g.p.x = (float)px; if (cam > 0) g.cam_x = (float)cam; else { float t = (float)px - 112.0f; if (t > g.cam_x) g.cam_x = t; } }
    if (py > 0) { g.p.y = (float)py; g.p.vy = 0; g.p.on_ground = 0; g.p.ride = 0; }
    for (int i = 0; i < frames; i++) game_tick(&g, in);
    render_frame(app.ren, &g);
    SDL_RenderPresent(app.ren);
    bool ok = app_save_screenshot(app.ren, out);
    if (getenv("SHOT_DEBUG")) {
        printf("  cam=%.0f enemies:", g.cam_x);
        for (int i = 0; i < MAX_ENEMIES; i++) if (g.enemies[i].active)
            printf(" [t%d x=%.0f y=%.0f sx=%.0f st=%d]", g.enemies[i].type, g.enemies[i].x, g.enemies[i].y, g.enemies[i].x - g.cam_x, g.enemies[i].state);
        printf("\n  platforms:");
        for (int i = 0; i < 8; i++) if (g.platforms[i].active)
            printf(" [k%d x=%.0f y=%.0f mode=%d]", g.platforms[i].kind, g.platforms[i].x - g.cam_x, g.platforms[i].y, g.platforms[i].mode);
        printf("\n");
    }
    printf("shotlevel %d-%d x=%.0f y=%.0f ground=%d ride=%d lift=(%.0f,%.0f) mode=%d -> %s (%s)\n",
           world, level, g.p.x, g.p.y, g.p.on_ground, g.p.ride, g.platforms[0].x, g.platforms[0].y,
           g.mode, out, ok ? "ok" : "FAILED");
    render_shutdown();
    app_shutdown(&app);
    return ok ? 0 : 1;
}
