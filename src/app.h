#ifndef APP_H
#define APP_H

/*
 * app.h -- SDL2 window + renderer + main-loop helper (sdl2-windows-static skill).
 *
 * One call creates a crisp, DPI-aware, resizable window with a fixed logical
 * canvas (letterboxed on resize), VSYNC (software fallback), F11 / Alt+Enter
 * fullscreen toggle and the --smoke-test convention (hidden window + software
 * renderer, so it also works on machines without a GPU / display session).
 * If the exe embeds an icon resource (src\*.rc made by scripts\make-icon.ps1),
 * app_init also sets it as the window icon (title bar, Alt+Tab, taskbar).
 *
 *   App app;
 *   if (!app_init(&app, argc, argv, "My Game", 640, 800)) return 1;
 *   if (app.smoke) { ...render a few frames, printf, app_shutdown, return 0; }
 *   while (running) {
 *       SDL_Event ev;
 *       while (SDL_PollEvent(&ev)) {
 *           if (!app_event(&app, &ev)) running = false;   // SDL_QUIT; F11/Alt+Enter handled
 *           else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) { ... }
 *           else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
 *               int lx, ly;
 *               if (app_window_to_logical(&app, ev.button.x, ev.button.y, &lx, &ly)) { ...click at lx, ly... }
 *           }
 *       }
 *       app_begin_frame(&app);        // updates app.dt (seconds, clamped <= 0.1) and app.time
 *       update(&app, app.dt);         // your logic
 *       render(app.ren);              // draw in logical coordinates (log_w x log_h)
 *       app_present(&app);            // SDL_RenderPresent (+ frame pacing for software mode)
 *   }
 *   app_shutdown(&app);
 */

#include <SDL2/SDL.h>
#include <stdbool.h>

typedef struct {
    SDL_Window *win;
    SDL_Renderer *ren;
    bool smoke;          /* "--smoke-test" was passed: hidden window, software renderer */
    bool software;       /* software renderer is in use (no accelerated/VSYNC renderer) */
    int log_w, log_h;    /* logical canvas size; draw in these coordinates */
    float dt;            /* seconds since previous app_begin_frame(), clamped to 0.1 */
    float time;          /* total time since app_init(), seconds */
    Uint64 prev_counter; /* internal */
    double perf_freq;    /* internal */
} App;

/* Create window + renderer. Handles: DPI awareness, nearest scaling, desktop-fit
   initial size, logical size = (log_w x log_h), blend mode, --smoke-test, and
   the exe icon resource (if any) as the window icon.
   Prints the reason to stderr and returns false on failure. */
bool app_init(App *app, int argc, char *argv[], const char *title, int log_w, int log_h);

/* Feed one SDL_Event. Returns false on SDL_QUIT (time to exit the loop).
   F11 or Alt+Enter toggles borderless fullscreen and is consumed (ev->type = 0);
   every other event is left untouched for the caller. */
bool app_event(App *app, SDL_Event *ev);

/* Call once per frame before update/render. Updates app->dt and app->time, returns dt. */
float app_begin_frame(App *app);

/* Present the frame; adds a small delay when the software renderer is active. */
void app_present(App *app);

/* Save the current frame as a BMP (output resolution; 640x800 in --smoke-test).
   Handy for automated visual checks: render a frame, call
   app_save_screenshot(app.ren, "shot.bmp"), then app_present(). Returns true on success. */
bool app_save_screenshot(SDL_Renderer *ren, const char *path);

/* Mouse coordinates. SDL mouse events (ev.button.x/y, ev.motion.x/y) are in window
   coordinates, but the canvas is scaled and letterboxed (logical size log_w x log_h).
   These helpers map between the two (SDL_RenderWindowToLogical / SDL_RenderLogicalToWindow):
       int lx, ly;
       if (app_window_to_logical(&app, ev.button.x, ev.button.y, &lx, &ly)) {
           // the click is on the canvas: (lx, ly) in 0..log_w-1 x 0..log_h-1
       }
   app_window_to_logical always writes *lx and *ly (may be outside the canvas) and
   returns false when the point lies on the letterbox border. */
bool app_window_to_logical(const App *app, int wx, int wy, int *lx, int *ly);
void app_logical_to_window(const App *app, int lx, int ly, int *wx, int *wy);

/* Destroy renderer + window and call SDL_Quit(). */
void app_shutdown(App *app);

#endif /* APP_H */
