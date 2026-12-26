#include "modpack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_NO_STDIO
#include "stb_image.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#define MAX_MOD_PACKS  32
#define MAX_PACK_NAME  64
#define MAX_PATH_LEN   512
#define MAX_SHEETS     64

static const char *THEME_NAMES[MOD_THEME_COUNT] = {
    "ground", "underground", "castle", "water"
};

typedef struct {
    uint8_t *rgba;    /* 4 bytes/pixel */
    int w, h;
    int tile_px;      /* w / 16 */
    int scale;        /* 1, 2, or 4 */
} ModSheet;

typedef struct {
    char name[MAX_PACK_NAME];
    char dir[MAX_PATH_LEN];
} ModPackEntry;

static ModPackEntry g_packs[MAX_MOD_PACKS];
static int g_pack_count = 0;
static int g_cur_idx = 0;       /* 0 = ORIGINAL */
static int g_active_scale = 1;
static int g_toast_frames = 0;

/* Loaded sheets for the active pack (deduplicated so shared fallbacks load once). */
static ModSheet g_sheets[MAX_SHEETS];
static char g_sheet_paths[MAX_SHEETS][MAX_PATH_LEN];
static int g_sheet_count = 0;

/* Fast lookup table: [theme][table 0=bg,1=spr][pal 0..3] -> sheet pointer or NULL */
static const ModSheet *g_lut[MOD_THEME_COUNT][2][4];

/* ------------------------------------------------------------------ helpers */

static int eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (dst_sz == 0) return;
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static uint8_t *read_file_all(const char *path, size_t *out_size) {
    *out_size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 64 * 1024 * 1024L) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    *out_size = got;
    return buf;
}

static void clear_loaded_sheets(void) {
    for (int i = 0; i < g_sheet_count; i++) {
        if (g_sheets[i].rgba) {
            stbi_image_free(g_sheets[i].rgba);
            g_sheets[i].rgba = NULL;
        }
        g_sheet_paths[i][0] = '\0';
    }
    g_sheet_count = 0;
    memset(g_lut, 0, sizeof(g_lut));
    g_active_scale = 1;
}

static const ModSheet *load_sheet_cached(const char *path) {
    if (!path || !file_exists(path)) return NULL;
    for (int i = 0; i < g_sheet_count; i++) {
        if (strcmp(g_sheet_paths[i], path) == 0) return &g_sheets[i];
    }
    if (g_sheet_count >= MAX_SHEETS) return NULL;

    size_t fsz = 0;
    uint8_t *raw = read_file_all(path, &fsz);
    if (!raw) return NULL;

    int w = 0, h = 0, comp = 0;
    uint8_t *rgba = stbi_load_from_memory(raw, (int)fsz, &w, &h, &comp, 4);
    free(raw);
    if (!rgba) return NULL;

    /* Must be a 16x16 grid of square tiles of size 8 (1x), 16 (2x), or 32 (4x). */
    if (w != h || (w != 128 && w != 256 && w != 512)) {
        stbi_image_free(rgba);
        return NULL;
    }

    int idx = g_sheet_count++;
    g_sheets[idx].rgba = rgba;
    g_sheets[idx].w = w;
    g_sheets[idx].h = h;
    g_sheets[idx].tile_px = w / 16;
    g_sheets[idx].scale = g_sheets[idx].tile_px / 8;
    copy_str(g_sheet_paths[idx], MAX_PATH_LEN, path);
    if (g_sheets[idx].scale > g_active_scale) {
        g_active_scale = g_sheets[idx].scale;
    }
    return &g_sheets[idx];
}

static void load_active_pack(int idx) {
    clear_loaded_sheets();
    if (idx <= 0 || idx > g_pack_count) {
        g_cur_idx = 0;
        return;
    }
    g_cur_idx = idx;
    const char *dir = g_packs[idx - 1].dir;

    char p_cand[4][MAX_PATH_LEN];
    for (int theme = 0; theme < MOD_THEME_COUNT; theme++) {
        for (int table = 0; table < 2; table++) {
            const char *tname = (table == 0) ? "bg" : "spr";
            for (int pal = 0; pal < 4; pal++) {
                snprintf(p_cand[0], MAX_PATH_LEN, "%s/%s/%s_p%d.png", dir, THEME_NAMES[theme], tname, pal);
                snprintf(p_cand[1], MAX_PATH_LEN, "%s/%s/%s.png",     dir, THEME_NAMES[theme], tname);
                snprintf(p_cand[2], MAX_PATH_LEN, "%s/%s_p%d.png",    dir, tname, pal);
                snprintf(p_cand[3], MAX_PATH_LEN, "%s/%s.png",        dir, tname);
                const ModSheet *sh = NULL;
                for (int k = 0; k < 4 && !sh; k++) {
                    sh = load_sheet_cached(p_cand[k]);
                }
                g_lut[theme][table][pal] = sh;
            }
        }
    }
}

static int cmp_pack_name(const void *a, const void *b) {
    const ModPackEntry *pa = (const ModPackEntry *)a;
    const ModPackEntry *pb = (const ModPackEntry *)b;
    return strcmp(pa->name, pb->name);
}

static void scan_mods_dir(const char *root) {
#if defined(_WIN32)
    char pattern[MAX_PATH_LEN];
    snprintf(pattern, sizeof(pattern), "%s/*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (g_pack_count >= MAX_MOD_PACKS) break;
        /* Avoid duplicate entries if same folder name is already registered. */
        bool dup = false;
        for (int i = 0; i < g_pack_count; i++) {
            if (eq_ci(g_packs[i].name, fd.cFileName)) { dup = true; break; }
        }
        if (dup) continue;
        ModPackEntry *e = &g_packs[g_pack_count++];
        copy_str(e->name, MAX_PACK_NAME, fd.cFileName);
        snprintf(e->dir, MAX_PATH_LEN, "%s/%s", root, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    (void)root;
#endif
}

/* ------------------------------------------------------------------ toast font */

static const uint8_t MTOAST_FONT[43][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' 0 */
    {0x00,0x04,0x00,0x00,0x00,0x04,0x00}, /* ':' 1 */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* '0' 2 */
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* '1' 3 */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* '2' 4 */
    {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* '3' 5 */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* '4' 6 */
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* '5' 7 */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* '6' 8 */
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* '7' 9 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* '8' 10 */
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* '9' 11 */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'A' 12 */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* 'B' 13 */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* 'C' 14 */
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* 'D' 15 */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* 'E' 16 */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* 'F' 17 */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* 'G' 18 */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'H' 19 */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* 'I' 20 */
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* 'J' 21 */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* 'K' 22 */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* 'L' 23 */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* 'M' 24 */
    {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, /* 'N' 25 */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'O' 26 */
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* 'P' 27 */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* 'Q' 28 */
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* 'R' 29 */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* 'S' 30 */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* 'T' 31 */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* 'U' 32 */
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* 'V' 33 */
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* 'W' 34 */
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* 'X' 35 */
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* 'Y' 36 */
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* 'Z' 37 */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* '-' 38 */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, /* '_' 39 */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x04}, /* '.' 40 */
    {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, /* '[' 41 */
    {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}  /* ']' 42 */
};

static int mtoast_idx(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch == ' ') return 0;
    if (ch == ':') return 1;
    if (ch >= '0' && ch <= '9') return 2 + (ch - '0');
    if (ch >= 'A' && ch <= 'Z') return 12 + (ch - 'A');
    if (ch == '-') return 38;
    if (ch == '_') return 39;
    if (ch == '.') return 40;
    if (ch == '[') return 41;
    if (ch == ']') return 42;
    return 0;
}

static void mtoast_text(SDL_Renderer *ren, const char *s, int x, int y) {
    SDL_SetRenderDrawColor(ren, 128, 255, 168, 255);
    for (int i = 0; s[i] != '\0'; i++) {
        const uint8_t *g = MTOAST_FONT[mtoast_idx(s[i])];
        for (int row = 0; row < 7; row++) {
            uint8_t bits = g[row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) {
                    SDL_Rect px = { x + i * 6 + col, y + row, 1, 1 };
                    SDL_RenderFillRect(ren, &px);
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ public API */

void modpack_init(void) {
    clear_loaded_sheets();
    g_pack_count = 0;
    g_cur_idx = 0;

    char *base = SDL_GetBasePath();
    if (base) {
        char candidate[MAX_PATH_LEN];
        snprintf(candidate, sizeof(candidate), "%smods", base);
        scan_mods_dir(candidate);
        /* Also check parent folder (useful when running from dist\mario_sdl2.exe). */
        snprintf(candidate, sizeof(candidate), "%s../mods", base);
        scan_mods_dir(candidate);
        SDL_free(base);
    }
    scan_mods_dir("mods");

    if (g_pack_count > 1) {
        qsort(g_packs, (size_t)g_pack_count, sizeof(g_packs[0]), cmp_pack_name);
    }
}

void modpack_shutdown(void) {
    clear_loaded_sheets();
    g_pack_count = 0;
    g_cur_idx = 0;
}

int modpack_count(void) {
    return g_pack_count + 1; /* index 0 = ORIGINAL */
}

int modpack_get_index(void) {
    return g_cur_idx;
}

const char *modpack_current_name(void) {
    if (g_cur_idx <= 0 || g_cur_idx > g_pack_count) return "ORIGINAL";
    return g_packs[g_cur_idx - 1].name;
}

bool modpack_select_index(int idx) {
    if (idx < 0 || idx > g_pack_count) return false;
    load_active_pack(idx);
    return true;
}

bool modpack_select_by_name(const char *name) {
    if (!name) return false;
    if (eq_ci(name, "original") || eq_ci(name, "orig") || eq_ci(name, "off")) {
        load_active_pack(0);
        return true;
    }
    for (int i = 0; i < g_pack_count; i++) {
        if (eq_ci(g_packs[i].name, name)) {
            load_active_pack(i + 1);
            return true;
        }
    }
    return false;
}

void modpack_cycle(int dir) {
    int total = modpack_count();
    if (total <= 1) {
        g_toast_frames = 120;
        return;
    }
    int next = g_cur_idx + dir;
    if (next < 0) next = total - 1;
    if (next >= total) next = 0;
    load_active_pack(next);
    g_toast_frames = 120;
}

int modpack_scale(void) {
    return g_active_scale;
}

bool modpack_handle_event(const SDL_Event *ev) {
    if (!ev || ev->type != SDL_KEYDOWN || ev->key.repeat) return false;
    if (ev->key.keysym.sym == SDLK_F3) {
        int dir = (ev->key.keysym.mod & KMOD_SHIFT) ? -1 : 1;
        modpack_cycle(dir);
        return true;
    }
    return false;
}

bool modpack_draw_tile(uint8_t *dst, int dw, int dh, int dst_scale,
                       int theme, int table, int pal_idx, int tile,
                       int x, int y, int flip_h, int flip_v, int clip_y) {
    if (g_cur_idx <= 0 || theme < 0 || theme >= MOD_THEME_COUNT ||
        table < 0 || table > 1 || pal_idx < 0 || pal_idx >= 4 ||
        tile < 0 || tile >= 256) {
        return false;
    }
    const ModSheet *sh = g_lut[theme][table][pal_idx];
    if (!sh || !sh->rgba) return false;

    int tpx = sh->tile_px;
    int base_sx = (tile & 15) * tpx;
    int base_sy = (tile >> 4) * tpx;
    int step = dst_scale / sh->scale;
    if (step < 1) step = 1;
    int clip_px = (clip_y >= 0) ? clip_y * dst_scale : -1;

    for (int row = 0; row < tpx; row++) {
        int sy = base_sy + (flip_v ? (tpx - 1 - row) : row);
        for (int dr = 0; dr < step; dr++) {
            int py = y * dst_scale + row * step + dr;
            if (py < 0 || py >= dh) continue;
            if (clip_px >= 0 && py >= clip_px) continue;
            uint8_t *dst_row = dst + (size_t)py * (size_t)dw * 3u;
            for (int col = 0; col < tpx; col++) {
                int sx = base_sx + (flip_h ? (tpx - 1 - col) : col);
                const uint8_t *sp = sh->rgba + ((size_t)sy * (size_t)sh->w + (size_t)sx) * 4u;
                uint8_t a = sp[3];
                if (a == 0) continue;
                for (int dc = 0; dc < step; dc++) {
                    int px = x * dst_scale + col * step + dc;
                    if (px < 0 || px >= dw) continue;
                    uint8_t *dp = dst_row + (size_t)px * 3u;
                    if (a == 255) {
                        dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
                    } else {
                        int inv = 255 - a;
                        dp[0] = (uint8_t)((sp[0] * a + dp[0] * inv + 127) / 255);
                        dp[1] = (uint8_t)((sp[1] * a + dp[1] * inv + 127) / 255);
                        dp[2] = (uint8_t)((sp[2] * a + dp[2] * inv + 127) / 255);
                    }
                }
            }
        }
    }
    return true;
}

void modpack_draw_toast(SDL_Renderer *ren) {
    if (!ren || g_toast_frames <= 0) return;
    g_toast_frames--;

    char buf[40];
    snprintf(buf, sizeof(buf), "MOD: %s", modpack_current_name());
    if (strlen(buf) > 36) buf[36] = '\0';

    int len = (int)strlen(buf);
    int bw = len * 6 + 8;
    int bx = 256 - bw - 4;
    int by = 18;
    SDL_Rect bg = { bx, by, bw, 11 };
    SDL_SetRenderDrawColor(ren, 10, 26, 20, 232);
    SDL_RenderFillRect(ren, &bg);
    SDL_SetRenderDrawColor(ren, 112, 240, 160, 255);
    SDL_RenderDrawRect(ren, &bg);
    mtoast_text(ren, buf, bx + 4, by + 2);
}
