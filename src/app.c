#include "app.h"
#if defined(_WIN32)
#include <SDL2/SDL_syswm.h> /* defines WIN32_LEAN_AND_MEAN + NOMINMAX and includes <windows.h> */
#endif
#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
static BOOL CALLBACK first_icon_proc(HMODULE mod, LPCWSTR type, LPWSTR name, LONG_PTR param) {
    (void)mod;
    (void)type;
    *(LPCWSTR *)param = name; /* resource names are ID pointers (MAKEINTRESOURCE) */
    return FALSE;             /* stop at the first icon group */
}

/* Icon embedded in the exe (src\*.rc: `1 ICON "app.ico"`), scaled to cx x cy; NULL if the exe has none. */
static HICON load_exe_icon(int cx, int cy) {
    HMODULE mod = GetModuleHandleW(NULL);
    HICON ico = (HICON)LoadImageW(mod, MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
    if (ico == NULL) {
        LPCWSTR id = NULL;
        EnumResourceNamesW(mod, (LPCWSTR)RT_GROUP_ICON, first_icon_proc, (LONG_PTR)&id);
        if (id != NULL) {
            ico = (HICON)LoadImageW(mod, id, IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        }
    }
    return ico;
}

/* Give the window the exe's icon: title bar, Alt+Tab and the taskbar button. The Explorer
   file icon comes from the same resource. No resource -> nothing happens. */
static void apply_exe_icon(App *app) {
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (SDL_GetWindowWMInfo(app->win, &wm) != SDL_TRUE || wm.subsystem != SDL_SYSWM_WINDOWS) {
        return;
    }
    HWND hwnd = wm.info.win.window;
    HICON big = load_exe_icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    HICON small = load_exe_icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
    if (big != NULL) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
    }
    if (small != NULL) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small);
    }
}
#endif

static bool has_arg(int argc, char *argv[], const char *arg) {
    if (argv == NULL) {
        return false;
    }
    for (int i = 1; i < argc; i++) {
        if (argv[i] != NULL && strcmp(argv[i], arg) == 0) {
            return true;
        }
    }
    return false;
}

/* Initial window size: fits the desktop, snapped to clean steps so the logical
   canvas maps to a whole number of pixels where possible. */
static void choose_window_size(int log_w, int log_h, int *out_w, int *out_h) {
    float k = 1.0f;
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.h > 0) {
        k = (float)usable.h * 0.92f / (float)log_h;
        if (k >= 1.0f) {
            k = floorf(k * 4.0f) / 4.0f;   /* 1.0, 1.25, 1.5, 1.75, ... */
            if (k > 3.0f) {
                k = 3.0f;
            }
        } else {
            k = floorf(k * 20.0f) / 20.0f; /* 0.05 steps below 1.0 */
            if (k < 0.5f) {
                k = 0.5f;
            }
        }
    }
    *out_w = (int)lroundf((float)log_w * k);
    *out_h = (int)lroundf((float)log_h * k);
}

bool app_init(App *app, int argc, char *argv[], const char *title, int log_w, int log_h) {
    if (app == NULL || log_w <= 0 || log_h <= 0) {
        return false;
    }
    memset(app, 0, sizeof(*app));
    app->log_w = log_w;
    app->log_h = log_h;
    app->smoke = has_arg(argc, argv, "--smoke-test");

    /* Must be set before SDL_Init: crisp pixels on scaled (HiDPI) displays. */
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }

    int win_w = log_w;
    int win_h = log_h;
    if (!app->smoke) {
        choose_window_size(log_w, log_h, &win_w, &win_h);
    }
    Uint32 flags = SDL_WINDOW_ALLOW_HIGHDPI;
    flags |= app->smoke ? SDL_WINDOW_HIDDEN : (SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);

    app->win = SDL_CreateWindow(title != NULL ? title : "", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                win_w, win_h, flags);
    if (app->win == NULL) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }

    if (app->smoke) {
        /* hidden window + software renderer: fast, deterministic, no GPU needed */
        app->ren = SDL_CreateRenderer(app->win, -1, SDL_RENDERER_SOFTWARE);
        app->software = true;
    } else {
        app->ren = SDL_CreateRenderer(app->win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (app->ren == NULL) {
            app->ren = SDL_CreateRenderer(app->win, -1, SDL_RENDERER_SOFTWARE);
            app->software = true;
        }
    }
    if (app->ren == NULL) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(app->win);
        app->win = NULL;
        SDL_Quit();
        return false;
    }

    SDL_SetRenderDrawBlendMode(app->ren, SDL_BLENDMODE_BLEND);
    SDL_RenderSetLogicalSize(app->ren, log_w, log_h);
#if defined(_WIN32)
    if (!app->smoke) {
        apply_exe_icon(app); /* uses the icon resource embedded in the exe, if any */
    }
#endif
    app->perf_freq = (double)SDL_GetPerformanceFrequency();
    app->prev_counter = SDL_GetPerformanceCounter();
    app->dt = 0.0f;
    app->time = 0.0f;
    return true;
}

bool app_event(App *app, SDL_Event *ev) {
    if (ev->type == SDL_QUIT) {
        return false;
    }
    if (ev->type == SDL_KEYDOWN && !ev->key.repeat) {
        SDL_Keycode sym = ev->key.keysym.sym;
        bool alt_enter = (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && (ev->key.keysym.mod & KMOD_ALT) != 0;
        if (sym == SDLK_F11 || alt_enter) {
            Uint32 fs = SDL_GetWindowFlags(app->win) & SDL_WINDOW_FULLSCREEN;
            SDL_SetWindowFullscreen(app->win, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
            ev->type = 0; /* consumed: the app must not treat F11/Alt+Enter as a game key */
        }
    }
    return true;
}

float app_begin_frame(App *app) {
    Uint64 now = SDL_GetPerformanceCounter();
    float dt = (float)((double)(now - app->prev_counter) / app->perf_freq);
    app->prev_counter = now;
    if (dt < 0.0f) {
        dt = 0.0f;
    }
    if (dt > 0.1f) {
        dt = 0.1f; /* a hitch must not teleport the game */
    }
    app->dt = dt;
    app->time += dt;
    return dt;
}

void app_present(App *app) {
    SDL_RenderPresent(app->ren);
    if (app->software && !app->smoke) {
        SDL_Delay(15); /* no VSYNC in software mode: pace to ~60 FPS */
    }
}

bool app_save_screenshot(SDL_Renderer *ren, const char *path) {
    int w = 0;
    int h = 0;
    if (ren == NULL || path == NULL) {
        return false;
    }
    if (SDL_GetRendererOutputSize(ren, &w, &h) != 0 || w <= 0 || h <= 0) {
        return false;
    }
    int pitch = w * (int)sizeof(Uint32);
    Uint32 *pixels = (Uint32 *)SDL_malloc((size_t)pitch * (size_t)h);
    if (pixels == NULL) {
        return false;
    }
    bool ok = false;
    if (SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, pixels, pitch) == 0) {
        SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormatFrom(pixels, w, h, 32, pitch,
                                                               SDL_PIXELFORMAT_ARGB8888);
        if (surf != NULL) {
            ok = (SDL_SaveBMP(surf, path) == 0);
            SDL_FreeSurface(surf);
        }
    }
    SDL_free(pixels);
    return ok;
}

bool app_window_to_logical(const App *app, int wx, int wy, int *lx, int *ly) {
    float fx = (float)wx;
    float fy = (float)wy;
    if (app != NULL && app->ren != NULL) {
        SDL_RenderWindowToLogical(app->ren, wx, wy, &fx, &fy);
    }
    if (lx != NULL) {
        *lx = (int)floorf(fx);
    }
    if (ly != NULL) {
        *ly = (int)floorf(fy);
    }
    if (app == NULL) {
        return false;
    }
    return fx >= 0.0f && fy >= 0.0f && fx < (float)app->log_w && fy < (float)app->log_h;
}

void app_logical_to_window(const App *app, int lx, int ly, int *wx, int *wy) {
    int x = lx;
    int y = ly;
    if (app != NULL && app->ren != NULL) {
        SDL_RenderLogicalToWindow(app->ren, (float)lx, (float)ly, &x, &y);
    }
    if (wx != NULL) {
        *wx = x;
    }
    if (wy != NULL) {
        *wy = y;
    }
}

void app_shutdown(App *app) {
    if (app == NULL) {
        return;
    }
    if (app->ren != NULL) {
        SDL_DestroyRenderer(app->ren);
        app->ren = NULL;
    }
    if (app->win != NULL) {
        SDL_DestroyWindow(app->win);
        app->win = NULL;
    }
    SDL_Quit();
}
