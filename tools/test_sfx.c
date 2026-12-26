/* Sound bank sanity test (no audio device needed): decodes every 22.05 kHz 4-bit IMA ADPCM
 * WAV embedded in sfx_pcm.h / music_pcm.h and checks lengths, sample rates, peaks and seams. */
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "sounds.h"
#include "sfx.h"
#include "sfx_pcm.h"
#include "music_pcm.h"

static const char *SFX_NAMES[SND_COUNT] = {
    "jump_small", "jump_big", "coin", "bump", "stomp", "break", "powerup_appear",
    "powerup", "fireball", "oneup", "shrink", "death", "flagpole", "stage_clear",
    "game_over", "kick(smack)", "pipe(shrink)", "pause(blip)", "fireworks",
    "bowser_fall", "bowser_fire", "intro(silent)", "timer_tick", "grow_vine"
};

typedef struct { const char *name; double min_s, max_s; int loop; } MusicExpect;
static const MusicExpect MUSIC_EXPECT[MUSIC_COUNT] = {
    { "ground", 85.0, 88.0, 1 },
    { "underground", 12.0, 13.5, 1 },
    { "castle", 7.5, 8.5, 1 },
    { "star", 3.0, 3.4, 1 },
    { "pipe_intro", 5.5, 6.5, 1 },
    { "ground_hurry", 57.0, 58.5, 1 },
    { "underground_hurry", 8.0, 8.8, 1 },
    { "castle_hurry", 6.0, 6.8, 1 },
    { "star_hurry", 1.5, 1.8, 1 },
    { "time_running_out", 2.7, 2.9, 0 },
    { "ground_leadin", 2.3, 2.5, 0 },
    { "ground_leadin_hurry", 1.5, 1.7, 0 },
    { "water", 25.0, 26.5, 1 },
    { "water_hurry", 18.5, 20.0, 1 },
};

static int sfx_peak(const Sint16 *d, Uint32 n) {
    int pk = 0;
    for (Uint32 i = 0; i < n; i++) {
        int v = d[i] < 0 ? -d[i] : d[i];
        if (v > pk) pk = v;
    }
    return pk;
}

int main(void) {
    int pass = 0, fail = 0;
    printf("SND_COUNT=%d MUSIC_COUNT=%d RATE=%d\n", SND_COUNT, MUSIC_COUNT, SFX_SAMPLE_RATE);

    for (int i = 0; i < SND_COUNT; i++) {
        const SndWav *c = &SND_WAV_TABLE[i];
        if (i == SND_INTRO) {
            int ok = (c->data == NULL && c->size == 0);
            printf("  SFX %2d %-15s (intentionally silent: %s)\n", i, SFX_NAMES[i], ok ? "ok" : "UNEXPECTED DATA");
            if (ok) pass++; else fail++;
            continue;
        }
        Sint16 *pcm = NULL; Uint32 count = 0, rate = 0;
        if (!c->data || !c->size || !sfx_wav_decode(c->data, c->size, &pcm, &count, &rate)) {
            printf("  SFX %2d %-15s DECODE FAILED\n", i, SFX_NAMES[i]);
            fail++;
            continue;
        }
        double dur = (double)count / (double)rate;
        int pk = sfx_peak(pcm, count);
        int ok = (rate == SFX_SAMPLE_RATE && count == c->samples &&
                  dur >= 0.10 && dur <= 6.0 && pk >= 5000 && pk <= 32767 && abs(pcm[0]) < 4000);
        printf("  SFX %2d %-15s %6.3f s  %6u B  %6u smp  peak %5d  %s\n",
               i, SFX_NAMES[i], dur, c->size, count, pk, ok ? "ok" : "BAD");
        SDL_free(pcm);
        if (ok) pass++; else fail++;
    }

    for (int i = 0; i < MUSIC_COUNT; i++) {
        const MusicWav *m = &MUSIC_WAV_TABLE[i];
        const MusicExpect *ex = &MUSIC_EXPECT[i];
        Sint16 *pcm = NULL; Uint32 count = 0, rate = 0;
        if (!m->data || !m->size || !sfx_wav_decode(m->data, m->size, &pcm, &count, &rate)) {
            printf("  MUSIC %2d %-19s DECODE FAILED\n", i, ex->name);
            fail++;
            continue;
        }
        double dur = (double)count / (double)rate;
        int pk = sfx_peak(pcm, count);
        int seam = abs(pcm[0] - pcm[count - 1]);
        int max_step = 0;
        for (Uint32 k = 1; k < count; k++) {
            int st = abs(pcm[k] - pcm[k - 1]);
            if (st > max_step) max_step = st;
        }
        int ok = (rate == SFX_SAMPLE_RATE && count == m->samples &&
                  dur >= ex->min_s && dur <= ex->max_s && pk >= 10000 && pk <= 26000);
        if (ex->loop) ok = ok && (seam <= max_step);
        printf("  MUSIC %2d %-19s %6.2f s  %7u B  %7u smp  peak %5d  seam %4d (max %5d)  %-8s %s\n",
               i, ex->name, dur, m->size, count, pk, seam, max_step, ex->loop ? "loop" : "one-shot", ok ? "ok" : "BAD");
        SDL_free(pcm);
        if (ok) pass++; else fail++;
    }

    /* API safety without an audio device */
    int api_ok = 1;
    if (sfx_available()) api_ok = 0;
    sfx_play(SND_COIN); sfx_play(-1); sfx_play(9999); sfx_play_priority(SND_DEATH);
    sfx_music_play_wav(MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size, 0.5f);
    sfx_music_play_wav_intro(MUSIC_WAV_TABLE[MUSIC_GROUND_LEADIN].data, MUSIC_WAV_TABLE[MUSIC_GROUND_LEADIN].size,
                             MUSIC_WAV_TABLE[MUSIC_GROUND].data, MUSIC_WAV_TABLE[MUSIC_GROUND].size, 1.0f);
    sfx_music_play_wav_once(MUSIC_WAV_TABLE[MUSIC_TIME_RUNNING_OUT].data, MUSIC_WAV_TABLE[MUSIC_TIME_RUNNING_OUT].size, 1.0f);
    sfx_music_play_wav_intro(NULL, 0, MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size, 0.5f);
    sfx_music_play_wav_intro(MUSIC_WAV_TABLE[MUSIC_GROUND_LEADIN].data, MUSIC_WAV_TABLE[MUSIC_GROUND_LEADIN].size, NULL, 0, 0.5f);
    sfx_music_play_wav_once(NULL, 0, 0.5f);
    sfx_music_play_wav(NULL, 0, 0.5f);
    sfx_music_stop();
    if (sfx_load_wav(-1, MUSIC_WAV_TABLE[0].data, MUSIC_WAV_TABLE[0].size) ||
        sfx_load_wav(0, NULL, 10) || sfx_load_wav(0, MUSIC_WAV_TABLE[0].data, 0)) api_ok = 0;
    if (!sfx_load_wav(0, SND_WAV_TABLE[0].data, SND_WAV_TABLE[0].size)) api_ok = 0;
    sfx_play(0);
    sfx_reset();
    sfx_shutdown();
    printf("  API safety without device: %s\n", api_ok ? "ok" : "BAD");
    if (api_ok) pass++; else fail++;

    printf("RESULT: pass=%d fail=%d\n", pass, fail);
    return fail ? 1 : 0;
}
