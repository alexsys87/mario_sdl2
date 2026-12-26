#include "sfx.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * Polyphonic variant of the starter-kit sfx module:
 *  - the same slot API (sfx_create / sfx_tone / sfx_noise / sfx_notes / sfx_play),
 *    so synthesized sounds still work;
 *  - new sfx_load_pcm() to load ready PCM buffers (used by the exact NES sounds);
 *  - playback mixes all active slots in an SDL audio callback, so overlapping
 *    sound effects are heard together instead of being queued one after another.
 */
#define SFX_RATE 44100
#define SFX_TWO_PI 6.283185307179586f
#define SFX_MIX_CHUNK 512
#define SFX_MASTER_GAIN 0.86f

typedef struct {
    Sint16 *pcm;
    Uint32 len; /* bytes */
} SfxSlot;

static SDL_AudioDeviceID g_dev = 0;
static SfxSlot g_slots[SFX_SLOTS];
static Uint8 g_voice_on[SFX_SLOTS];
static Uint32 g_voice_pos[SFX_SLOTS];

/* BGM source (mixed in the same callback after the SFX voices).
 * A track is a looping clip, a one-shot intro followed by a looping clip (the ground theme's
 * lead-in) or a one-shot jingle (the time-running-out event music).  Track changes fade the
 * old track out and the new one in (~15 ms ramps) so switching between themes never clicks. */
enum { MUSIC_MODE_LOOP = 0, MUSIC_MODE_INTRO, MUSIC_MODE_ONCE, MUSIC_MODE_ENDED };

typedef struct {
    const Sint16 *pcm;      /* segment being played */
    Uint32 total, pos;      /* segment length (samples) and current position */
    const Sint16 *chain;    /* loop that follows the intro segment (MUSIC_MODE_INTRO) */
    Uint32 chain_total;
    Uint8 mode;             /* MUSIC_MODE_* */
    float gain;             /* current volume (ramped) */
    float target;           /* wanted volume: 1 = audible, 0 = fade out */
} MusicVoice;

static MusicVoice g_music;        /* active track (kept while it fades out) */
static MusicVoice g_music_next;   /* pending track, started once the active one is silent */
static Uint8 g_music_on = 0;      /* 1 while g_music holds a track */
static Uint8 g_music_next_valid = 0;
#define MUSIC_RAMP_STEP 0.0015f
/* Pause mode: g_music_frozen holds the track in place (position is not advanced); pause_mix
 * ramps the music down to silence on freeze and back up on unfreeze (about 3 ms, no click). */
static Uint8 g_music_frozen = 0;
static float g_music_pause_mix = 1.0f;
#define MUSIC_PAUSE_STEP 0.0075f

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void music_begin(MusicVoice *m, const Sint16 *pcm, Uint32 total, Uint8 mode,
                        const Sint16 *chain, Uint32 chain_total, float gain) {
    m->pcm = pcm; m->total = total; m->pos = 0;
    m->chain = chain; m->chain_total = chain_total; m->mode = mode;
    m->gain = 0.0f; m->target = gain;
}

static void music_clear(void) {
    memset(&g_music, 0, sizeof(g_music));
    memset(&g_music_next, 0, sizeof(g_music_next));
    g_music_on = 0;
    g_music_next_valid = 0;
    g_music_frozen = 0;
    g_music_pause_mix = 1.0f;
}

/* Called with the audio device locked. */
static void music_request(const Sint16 *pcm, int total, Uint8 mode,
                          const Sint16 *chain, int chain_total, float gain) {
    float g = clampf(gain, 0.0f, 1.0f);
    if (pcm == NULL || total <= 0) {
        g_music_next_valid = 0;
        if (g_music_on) {
            g_music.target = 0.0f;
        }
        return;
    }
    if (g_music_on && g_music.pcm == pcm && g_music.chain == chain && g_music.mode == mode) {
        /* Same track already playing: keep its position, just make sure it is audible. */
        g_music_next_valid = 0;
        g_music.target = g;
        return;
    }
    if (g_music_next_valid && g_music_next.pcm == pcm && g_music_next.chain == chain &&
        g_music_next.mode == mode) {
        g_music_next.target = g;
        return;
    }
    if (!g_music_on) {
        music_begin(&g_music, pcm, (Uint32)total, mode, chain, (Uint32)chain_total, g);
        g_music_on = 1;
        g_music_next_valid = 0;
    } else {
        /* Fade the current track out, then start the pending one from the top. */
        music_begin(&g_music_next, pcm, (Uint32)total, mode, chain, (Uint32)chain_total, g);
        g_music_next_valid = 1;
        g_music.target = 0.0f;
    }
}

static void device_lock(void) {
    if (g_dev != 0) {
        SDL_LockAudioDevice(g_dev);
    }
}

static void device_unlock(void) {
    if (g_dev != 0) {
        SDL_UnlockAudioDevice(g_dev);
    }
}

static float wave_sample(SfxWave wave, float phase) {
    /* phase in cycles; fractional part 0..1 */
    float p = phase - floorf(phase);
    switch (wave) {
    case SFX_WAVE_SQUARE:
        return (p < 0.5f) ? 1.0f : -1.0f;
    case SFX_WAVE_TRIANGLE:
        return 4.0f * fabsf(p - 0.5f) - 1.0f;
    case SFX_WAVE_SAW:
        return 2.0f * p - 1.0f;
    default:
        return sinf(SFX_TWO_PI * p);
    }
}

static void mix_into(Sint16 *pcm, int total, int idx, float add) {
    if (idx < 0 || idx >= total) {
        return;
    }
    float v = (float)pcm[idx] / 32767.0f + add;
    if (v > 1.0f) {
        v = 1.0f;
    } else if (v < -1.0f) {
        v = -1.0f;
    }
    pcm[idx] = (Sint16)(v * 32767.0f);
}

static void render_tone(Sint16 *pcm, int total, int start, int n, float f0, float f1,
                        float vol, SfxWave wave, float decay) {
    double phase = 0.0;
    for (int i = 0; i < n; i++) {
        float t = (float)i / (float)n;
        float f = f0 * powf(f1 / f0, t);
        phase += (double)f / (double)SFX_RATE;
        float env = powf(1.0f - t, decay);
        mix_into(pcm, total, start + i, wave_sample(wave, (float)(phase - floor(phase))) * env * vol);
    }
}

static void render_noise(Sint16 *pcm, int total, int start, int n, float vol,
                         float decay, float lowpass) {
    Uint32 rng = 0x1234567u + (Uint32)start;
    float lp = 0.0f;
    for (int i = 0; i < n; i++) {
        rng = rng * 1664525u + 1013904223u;
        float r = (float)((rng >> 8) & 0xFFFFu) / 32768.0f - 1.0f;
        lp += (r - lp) * lowpass;
        float t = (float)i / (float)n;
        float env = powf(1.0f - t, decay);
        mix_into(pcm, total, start + i, lp * env * vol);
    }
}

/* Buffer of sound id and its length in samples, or NULL if the slot is empty. */
static Sint16 *slot_pcm(int id, int *total) {
    if (id < 0 || id >= SFX_SLOTS || g_slots[id].pcm == NULL) {
        return NULL;
    }
    *total = (int)(g_slots[id].len / sizeof(Sint16));
    return g_slots[id].pcm;
}

bool sfx_create(int id, float seconds) {
    if (id < 0 || id >= SFX_SLOTS || seconds <= 0.0f) {
        return false;
    }
    int samples = (int)(seconds * (float)SFX_RATE);
    if (samples < 1) {
        samples = 1;
    }
    Sint16 *pcm = (Sint16 *)SDL_calloc((size_t)samples, sizeof(Sint16));
    if (pcm == NULL) {
        return false;
    }
    device_lock();
    if (g_slots[id].pcm != NULL) {
        SDL_free(g_slots[id].pcm);
    }
    g_slots[id].pcm = pcm;
    g_slots[id].len = (Uint32)samples * (Uint32)sizeof(Sint16);
    g_voice_on[id] = 0;
    device_unlock();
    return true;
}

bool sfx_load_pcm(int id, const Sint16 *samples, int count) {
    if (id < 0 || id >= SFX_SLOTS || samples == NULL || count <= 0) {
        return false;
    }
    Sint16 *pcm = (Sint16 *)SDL_malloc((size_t)count * sizeof(Sint16));
    if (pcm == NULL) {
        return false;
    }
    memcpy(pcm, samples, (size_t)count * sizeof(Sint16));
    device_lock();
    if (g_slots[id].pcm != NULL) {
        SDL_free(g_slots[id].pcm);
    }
    g_slots[id].pcm = pcm;
    g_slots[id].len = (Uint32)count * (Uint32)sizeof(Sint16);
    g_voice_on[id] = 0;
    device_unlock();
    return true;
}

void sfx_tone(int id, float start, float dur, float f0, float f1, float vol, SfxWave wave, float decay) {
    int total = 0;
    Sint16 *pcm = slot_pcm(id, &total);
    if (pcm == NULL || dur <= 0.0f || start < 0.0f || f0 <= 0.0f || f1 <= 0.0f) {
        return;
    }
    int wi = (int)wave;
    if (wi < 0 || wi > (int)SFX_WAVE_SAW) {
        wi = (int)SFX_WAVE_SINE;
    }
    int st = (int)(start * (float)SFX_RATE);
    int n = (int)(dur * (float)SFX_RATE);
    if (st >= total) {
        return;
    }
    if (st + n > total) {
        n = total - st;
    }
    if (n <= 0) {
        return;
    }
    render_tone(pcm, total, st, n, f0, f1, clampf(vol, 0.0f, 1.0f), (SfxWave)wi, decay);
}

void sfx_noise(int id, float start, float dur, float vol, float decay, float lowpass) {
    int total = 0;
    Sint16 *pcm = slot_pcm(id, &total);
    if (pcm == NULL || dur <= 0.0f || start < 0.0f) {
        return;
    }
    int st = (int)(start * (float)SFX_RATE);
    int n = (int)(dur * (float)SFX_RATE);
    if (st >= total) {
        return;
    }
    if (st + n > total) {
        n = total - st;
    }
    if (n <= 0) {
        return;
    }
    render_noise(pcm, total, st, n, clampf(vol, 0.0f, 1.0f), decay, clampf(lowpass, 0.01f, 1.0f));
}

void sfx_notes(int id, float start, float note_dur, const float *freqs, int count,
               float vol, SfxWave wave, float decay) {
    if (freqs == NULL || count <= 0 || note_dur <= 0.0f || start < 0.0f) {
        return;
    }
    for (int k = 0; k < count; k++) {
        sfx_tone(id, start + (float)k * note_dur, note_dur, freqs[k], freqs[k], vol, wave, decay);
    }
}

/* Audio callback: sum all active voices, clip once per output sample. */
static void SDLCALL mix_callback(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    Sint16 *out = (Sint16 *)stream;
    int frames = len / (int)sizeof(Sint16);
    if (frames <= 0) {
        return;
    }
    memset(stream, 0, (size_t)len);

    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > SFX_MIX_CHUNK) {
            n = SFX_MIX_CHUNK;
        }
        Sint32 acc[SFX_MIX_CHUNK];
        for (int i = 0; i < n; i++) {
            acc[i] = 0;
        }
        for (int id = 0; id < SFX_SLOTS; id++) {
            if (!g_voice_on[id]) {
                continue;
            }
            const SfxSlot *s = &g_slots[id];
            if (s->pcm == NULL || s->len == 0) {
                g_voice_on[id] = 0;
                continue;
            }
            Uint32 total = s->len / (Uint32)sizeof(Sint16);
            Uint32 pos = g_voice_pos[id];
            for (int i = 0; i < n; i++) {
                if (pos >= total) {
                    g_voice_on[id] = 0;
                    break;
                }
                acc[i] += (Sint32)s->pcm[pos++];
            }
            g_voice_pos[id] = pos;
        }
        if (g_music_on) {
            for (int i = 0; i < n; i++) {
                if (g_music_frozen) {
                    if (g_music_pause_mix > 0.0f) {
                        g_music_pause_mix -= MUSIC_PAUSE_STEP;
                        if (g_music_pause_mix < 0.0f) g_music_pause_mix = 0.0f;
                    }
                } else if (g_music_pause_mix < 1.0f) {
                    g_music_pause_mix += MUSIC_PAUSE_STEP;
                    if (g_music_pause_mix > 1.0f) g_music_pause_mix = 1.0f;
                }
                if (g_music_frozen && g_music_pause_mix <= 0.0f) {
                    continue; /* paused: hold the track position and stay silent */
                }
                if (g_music.gain < g_music.target) {
                    g_music.gain += MUSIC_RAMP_STEP;
                    if (g_music.gain > g_music.target) g_music.gain = g_music.target;
                } else if (g_music.gain > g_music.target) {
                    g_music.gain -= MUSIC_RAMP_STEP;
                    if (g_music.gain < g_music.target) g_music.gain = g_music.target;
                }
                if (g_music.gain > 0.0f && g_music.total > 0) {
                    if (g_music.pos >= g_music.total) {
                        if (g_music.mode == MUSIC_MODE_INTRO) {
                            /* lead-in finished: continue with the loop right away */
                            if (g_music.chain != NULL && g_music.chain_total > 0) {
                                g_music.pcm = g_music.chain; g_music.total = g_music.chain_total;
                                g_music.pos = 0; g_music.mode = MUSIC_MODE_LOOP;
                            } else {
                                g_music.mode = MUSIC_MODE_ENDED;
                            }
                        } else if (g_music.mode == MUSIC_MODE_ONCE) {
                            g_music.mode = MUSIC_MODE_ENDED;
                        } else {
                            g_music.pos = 0;
                        }
                    }
                    if (g_music.mode != MUSIC_MODE_ENDED) {
                        acc[i] += (Sint32)((float)g_music.pcm[g_music.pos++] * g_music.gain * g_music_pause_mix);
                    }
                }
                if (g_music.mode == MUSIC_MODE_ENDED && g_music.target > 0.0f) {
                    g_music.target = 0.0f; /* one-shot clip finished: fade the channel to rest */
                }
                if (g_music.target <= 0.0f && g_music.gain <= 0.0005f) {
                    if (g_music_next_valid) {
                        g_music = g_music_next;
                        g_music_next_valid = 0;
                    } else {
                        music_clear();
                        break;
                    }
                }
            }
        }
        for (int i = 0; i < n; i++) {
            Sint32 v = (Sint32)((float)acc[i] * SFX_MASTER_GAIN);
            if (v > 32767) {
                v = 32767;
            } else if (v < -32768) {
                v = -32768;
            }
            out[done + i] = (Sint16)v;
        }
        done += n;
    }
}

bool sfx_init(void) {
    if (g_dev != 0) {
        return true;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        return false;
    }
    SDL_AudioSpec want;
    SDL_AudioSpec have;
    SDL_zero(want);
    want.freq = SFX_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = mix_callback;
    want.userdata = NULL;
    g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_dev == 0) {
        return false;
    }
    memset(g_voice_on, 0, sizeof(g_voice_on));
    memset(g_voice_pos, 0, sizeof(g_voice_pos));
    SDL_PauseAudioDevice(g_dev, 0);
    return true;
}

bool sfx_available(void) {
    return g_dev != 0;
}

void sfx_reset(void) {
    device_lock();
    music_clear();
    for (int i = 0; i < SFX_SLOTS; i++) {
        if (g_slots[i].pcm != NULL) {
            SDL_free(g_slots[i].pcm);
            g_slots[i].pcm = NULL;
            g_slots[i].len = 0;
        }
        g_voice_on[i] = 0;
        g_voice_pos[i] = 0;
    }
    device_unlock();
}

void sfx_shutdown(void) {
    if (g_dev != 0) {
        SDL_PauseAudioDevice(g_dev, 1);
        SDL_CloseAudioDevice(g_dev);
        g_dev = 0;
    }
    music_clear();
    for (int i = 0; i < SFX_SLOTS; i++) {
        if (g_slots[i].pcm != NULL) {
            SDL_free(g_slots[i].pcm);
            g_slots[i].pcm = NULL;
            g_slots[i].len = 0;
        }
        g_voice_on[i] = 0;
        g_voice_pos[i] = 0;
    }
}

static void start_voice(int id) {
    if (g_dev == 0 || id < 0 || id >= SFX_SLOTS) {
        return;
    }
    if (g_slots[id].pcm == NULL || g_slots[id].len == 0) {
        return;
    }
    device_lock();
    g_voice_pos[id] = 0;
    g_voice_on[id] = 1;
    device_unlock();
}

void sfx_play(int id) {
    start_voice(id);
}

void sfx_play_priority(int id) {
    start_voice(id);
}

void sfx_music_play(const Sint16 *samples, int count, float gain) {
    device_lock();
    music_request(samples, count, MUSIC_MODE_LOOP, NULL, 0, gain);
    device_unlock();
}

void sfx_music_play_intro(const Sint16 *intro, int intro_count, const Sint16 *samples, int count, float gain) {
    device_lock();
    if (intro == NULL || intro_count <= 0) {
        music_request(samples, count, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else if (samples == NULL || count <= 0) {
        music_request(intro, intro_count, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else {
        music_request(intro, intro_count, MUSIC_MODE_INTRO, samples, count, gain);
    }
    device_unlock();
}

void sfx_music_play_once(const Sint16 *samples, int count, float gain) {
    device_lock();
    music_request(samples, count, MUSIC_MODE_ONCE, NULL, 0, gain);
    device_unlock();
}

void sfx_music_stop(void) {
    device_lock();
    g_music_next_valid = 0;
    if (g_music_on) {
        g_music.target = 0.0f;
    }
    device_unlock();
}

void sfx_music_set_frozen(int frozen) {
    device_lock();
    g_music_frozen = frozen ? 1 : 0;
    device_unlock();
}

void sfx_stop_voices(void) {
    device_lock();
    for (int i = 0; i < SFX_SLOTS; i++) {
        g_voice_on[i] = 0;
    }
    device_unlock();
}
