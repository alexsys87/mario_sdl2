#include "sfx.h"
#include <SDL2/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * Polyphonic SDL2 audio mixer with built-in Microsoft IMA ADPCM WAV streaming/decoding.
 *  - Output format: 22.05 kHz mono S16 (matches assets/audio WAVs and wav2h.py).
 *  - SFX slots are decoded once into RAM at startup (~1 MB total for all SMB effects).
 *  - Music is streamed sample-by-sample directly from compact 4-bit IMA ADPCM WAV data
 *    (zero heap allocation on track switch, sample-accurate seamless loops).
 */
#define SFX_RATE        SFX_SAMPLE_RATE
#define SFX_TWO_PI      6.283185307179586f
#define SFX_MIX_CHUNK   512
#define SFX_MASTER_GAIN 0.86f

/* ------------------------------------------------------------------ IMA ADPCM WAV */

static const int8_t IMA_INDEX_TABLE[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t IMA_STEP_TABLE[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static Uint16 rd_u16le(const uint8_t *p) {
    return (Uint16)((Uint16)p[0] | ((Uint16)p[1] << 8));
}

static Sint16 rd_s16le(const uint8_t *p) {
    return (Sint16)rd_u16le(p);
}

static Uint32 rd_u32le(const uint8_t *p) {
    return (Uint32)p[0] | ((Uint32)p[1] << 8) | ((Uint32)p[2] << 16) | ((Uint32)p[3] << 24);
}

static int ima_decode_nibble(int nibble, int predictor, int *index) {
    int step = IMA_STEP_TABLE[*index];
    int diff = step >> 3;
    if (nibble & 4) diff += step;
    if (nibble & 2) diff += step >> 1;
    if (nibble & 1) diff += step >> 2;
    if (nibble & 8) predictor -= diff;
    else            predictor += diff;
    if (predictor > 32767) predictor = 32767;
    else if (predictor < -32768) predictor = -32768;
    int idx = *index + IMA_INDEX_TABLE[nibble & 15];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    *index = idx;
    return predictor;
}

typedef struct {
    const uint8_t *data;       /* pointer to WAV data chunk payload */
    Uint32 data_size;
    Uint32 total_samples;      /* exact sample count (honors 'fact' chunk) */
    Uint32 sample_rate;
    Uint16 fmt_tag;            /* 1 = PCM S16, 0x0011 = IMA ADPCM */
    Uint16 block_align;
    Uint16 samples_per_block;
} WavInfo;

static bool wav_parse(const uint8_t *raw, Uint32 size, WavInfo *out) {
    if (raw == NULL || out == NULL || size < 12) return false;
    if (memcmp(raw, "RIFF", 4) != 0 || memcmp(raw + 8, "WAVE", 4) != 0) return false;
    memset(out, 0, sizeof(*out));

    Uint32 pos = 12;
    Uint16 channels = 0, bits = 0;
    Uint32 fact_samples = 0;
    bool has_fact = false, has_fmt = false, has_data = false;

    while (pos + 8 <= size) {
        const uint8_t *hdr = raw + pos;
        Uint32 csz = rd_u32le(hdr + 4);
        Uint32 cstart = pos + 8;
        if (cstart > size) break;
        Uint32 avail = size - cstart;
        if (csz > avail) csz = avail;

        if (memcmp(hdr, "fmt ", 4) == 0 && csz >= 16) {
            out->fmt_tag = rd_u16le(raw + cstart);
            channels = rd_u16le(raw + cstart + 2);
            out->sample_rate = rd_u32le(raw + cstart + 4);
            out->block_align = rd_u16le(raw + cstart + 12);
            bits = rd_u16le(raw + cstart + 14);
            if (out->fmt_tag == 0x0011 && csz >= 20) {
                out->samples_per_block = rd_u16le(raw + cstart + 18);
            }
            has_fmt = true;
        } else if (memcmp(hdr, "fact", 4) == 0 && csz >= 4) {
            fact_samples = rd_u32le(raw + cstart);
            has_fact = true;
        } else if (memcmp(hdr, "data", 4) == 0) {
            out->data = raw + cstart;
            out->data_size = csz;
            has_data = true;
        }
        Uint32 step = csz + (csz & 1u);
        if (step > size - cstart) break;
        pos = cstart + step;
    }

    if (!has_fmt || !has_data || channels != 1) return false;

    if (out->fmt_tag == 1) {
        if (bits != 16) return false;
        out->total_samples = out->data_size / 2u;
        return out->total_samples > 0;
    }
    if (out->fmt_tag == 0x0011) {
        if (bits != 4 || out->block_align < 4) return false;
        if (out->samples_per_block == 0) {
            out->samples_per_block = (Uint16)((out->block_align - 4u) * 2u + 1u);
        }
        Uint32 n_blocks = out->data_size / out->block_align;
        Uint32 max_samples = n_blocks * out->samples_per_block;
        out->total_samples = (has_fact && fact_samples > 0 && fact_samples <= max_samples)
                                 ? fact_samples
                                 : max_samples;
        return out->total_samples > 0;
    }
    return false;
}

typedef struct {
    WavInfo info;
    Uint32 pos;
    int predictor;
    int step_index;
    Uint32 byte_pos;
    Uint8 hi_nibble;
} WavStream;

static void wav_stream_reset(WavStream *st) {
    st->pos = 0;
    st->predictor = 0;
    st->step_index = 0;
    st->byte_pos = 4;
    st->hi_nibble = 0;
}

static Sint16 wav_stream_next(WavStream *st) {
    if (st->pos >= st->info.total_samples) return 0;
    if (st->info.fmt_tag == 1) {
        const uint8_t *p = st->info.data + (size_t)st->pos * 2u;
        st->pos++;
        return rd_s16le(p);
    }
    Uint32 spb = st->info.samples_per_block;
    Uint32 block_idx = st->pos / spb;
    Uint32 in_block = st->pos % spb;
    const uint8_t *blk = st->info.data + (size_t)block_idx * st->info.block_align;
    st->pos++;
    if (in_block == 0) {
        st->predictor = (int)rd_s16le(blk);
        st->step_index = (int)blk[2];
        if (st->step_index < 0) st->step_index = 0;
        if (st->step_index > 88) st->step_index = 88;
        st->byte_pos = 4;
        st->hi_nibble = 0;
        return (Sint16)st->predictor;
    }
    uint8_t byte = blk[st->byte_pos];
    int nibble;
    if (!st->hi_nibble) {
        nibble = byte & 0x0F;
        st->hi_nibble = 1;
    } else {
        nibble = (byte >> 4) & 0x0F;
        st->hi_nibble = 0;
        st->byte_pos++;
    }
    st->predictor = ima_decode_nibble(nibble, st->predictor, &st->step_index);
    return (Sint16)st->predictor;
}

bool sfx_wav_decode(const uint8_t *wav_data, Uint32 wav_size,
                    Sint16 **out_samples, Uint32 *out_count, Uint32 *out_rate) {
    if (out_samples) *out_samples = NULL;
    if (out_count) *out_count = 0;
    if (out_rate) *out_rate = 0;
    if (wav_data == NULL || out_samples == NULL || out_count == NULL) return false;

    WavStream st;
    memset(&st, 0, sizeof(st));
    if (!wav_parse(wav_data, wav_size, &st.info)) return false;
    wav_stream_reset(&st);

    Sint16 *buf = (Sint16 *)SDL_malloc((size_t)st.info.total_samples * sizeof(Sint16));
    if (buf == NULL) return false;
    for (Uint32 i = 0; i < st.info.total_samples; i++) {
        buf[i] = wav_stream_next(&st);
    }
    *out_samples = buf;
    *out_count = st.info.total_samples;
    if (out_rate) *out_rate = st.info.sample_rate;
    return true;
}

/* ------------------------------------------------------------------ mixer state */

typedef struct {
    Sint16 *pcm;
    Uint32 len; /* bytes */
} SfxSlot;

static SDL_AudioDeviceID g_dev = 0;
static SfxSlot g_slots[SFX_SLOTS];
static Uint8 g_voice_on[SFX_SLOTS];
static Uint32 g_voice_pos[SFX_SLOTS];

/* BGM source (mixed in the same callback after the SFX voices). */
enum { MUSIC_MODE_LOOP = 0, MUSIC_MODE_INTRO, MUSIC_MODE_ONCE, MUSIC_MODE_ENDED };

typedef struct {
    bool is_wav;
    /* Raw PCM pointers (used when is_wav == false) */
    const Sint16 *pcm;
    Uint32 total, pos;
    const Sint16 *chain;
    Uint32 chain_total;
    /* Streaming WAV pointers + state (used when is_wav == true) */
    const uint8_t *wav_id;       /* identity pointer for same-track checks */
    const uint8_t *chain_wav_id;
    WavStream stream;
    WavInfo chain_info;
    uint8_t mode;                /* MUSIC_MODE_* */
    float gain;                  /* current volume (ramped) */
    float target;                /* wanted volume */
} MusicVoice;

static MusicVoice g_music;
static MusicVoice g_music_next;
static Uint8 g_music_on = 0;
static Uint8 g_music_next_valid = 0;
/* Ramp steps tuned for 22.05 kHz (~15 ms crossfade, ~3 ms pause fade). */
#define MUSIC_RAMP_STEP  0.0030f
static Uint8 g_music_frozen = 0;
static float g_music_pause_mix = 1.0f;
#define MUSIC_PAUSE_STEP 0.0150f

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void music_begin_pcm(MusicVoice *m, const Sint16 *pcm, Uint32 total, Uint8 mode,
                            const Sint16 *chain, Uint32 chain_total, float gain) {
    memset(m, 0, sizeof(*m));
    m->is_wav = false;
    m->pcm = pcm; m->total = total; m->pos = 0;
    m->chain = chain; m->chain_total = chain_total; m->mode = mode;
    m->gain = 0.0f; m->target = gain;
}

static void music_begin_wav(MusicVoice *m, const uint8_t *wav_ptr, const WavInfo *info, Uint8 mode,
                            const uint8_t *chain_ptr, const WavInfo *chain_info, float gain) {
    memset(m, 0, sizeof(*m));
    m->is_wav = true;
    m->wav_id = wav_ptr;
    m->chain_wav_id = chain_ptr;
    m->stream.info = *info;
    wav_stream_reset(&m->stream);
    if (chain_info) m->chain_info = *chain_info;
    m->mode = mode;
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

static void music_request_pcm(const Sint16 *pcm, int total, Uint8 mode,
                              const Sint16 *chain, int chain_total, float gain) {
    float g = clampf(gain, 0.0f, 1.0f);
    if (pcm == NULL || total <= 0) {
        g_music_next_valid = 0;
        if (g_music_on) g_music.target = 0.0f;
        return;
    }
    if (g_music_on && !g_music.is_wav && g_music.pcm == pcm && g_music.chain == chain && g_music.mode == mode) {
        g_music_next_valid = 0;
        g_music.target = g;
        return;
    }
    if (g_music_next_valid && !g_music_next.is_wav && g_music_next.pcm == pcm && g_music_next.chain == chain &&
        g_music_next.mode == mode) {
        g_music_next.target = g;
        return;
    }
    if (!g_music_on) {
        music_begin_pcm(&g_music, pcm, (Uint32)total, mode, chain, (Uint32)chain_total, g);
        g_music_on = 1;
        g_music_next_valid = 0;
    } else {
        music_begin_pcm(&g_music_next, pcm, (Uint32)total, mode, chain, (Uint32)chain_total, g);
        g_music_next_valid = 1;
        g_music.target = 0.0f;
    }
}

static void music_request_wav(const uint8_t *wav, Uint32 wav_size, Uint8 mode,
                              const uint8_t *chain_wav, Uint32 chain_size, float gain) {
    float g = clampf(gain, 0.0f, 1.0f);
    if (wav == NULL || wav_size == 0) {
        g_music_next_valid = 0;
        if (g_music_on) g_music.target = 0.0f;
        return;
    }
    WavInfo info;
    if (!wav_parse(wav, wav_size, &info)) {
        g_music_next_valid = 0;
        if (g_music_on) g_music.target = 0.0f;
        return;
    }
    WavInfo chain_info;
    memset(&chain_info, 0, sizeof(chain_info));
    const WavInfo *c_ptr = NULL;
    if (mode == MUSIC_MODE_INTRO && chain_wav != NULL && chain_size > 0 && wav_parse(chain_wav, chain_size, &chain_info)) {
        c_ptr = &chain_info;
    } else if (mode == MUSIC_MODE_INTRO) {
        mode = MUSIC_MODE_LOOP;
        chain_wav = NULL;
    }

    if (g_music_on && g_music.is_wav && g_music.wav_id == wav && g_music.chain_wav_id == chain_wav &&
        g_music.mode == mode) {
        g_music_next_valid = 0;
        g_music.target = g;
        return;
    }
    if (g_music_next_valid && g_music_next.is_wav && g_music_next.wav_id == wav &&
        g_music_next.chain_wav_id == chain_wav && g_music_next.mode == mode) {
        g_music_next.target = g;
        return;
    }
    if (!g_music_on) {
        music_begin_wav(&g_music, wav, &info, mode, chain_wav, c_ptr, g);
        g_music_on = 1;
        g_music_next_valid = 0;
    } else {
        music_begin_wav(&g_music_next, wav, &info, mode, chain_wav, c_ptr, g);
        g_music_next_valid = 1;
        g_music.target = 0.0f;
    }
}

static void device_lock(void) {
    if (g_dev != 0) SDL_LockAudioDevice(g_dev);
}

static void device_unlock(void) {
    if (g_dev != 0) SDL_UnlockAudioDevice(g_dev);
}

/* ------------------------------------------------------------------ synthesis helpers */

static float wave_sample(SfxWave wave, float phase) {
    float p = phase - floorf(phase);
    switch (wave) {
    case SFX_WAVE_SQUARE:   return (p < 0.5f) ? 1.0f : -1.0f;
    case SFX_WAVE_TRIANGLE: return 4.0f * fabsf(p - 0.5f) - 1.0f;
    case SFX_WAVE_SAW:      return 2.0f * p - 1.0f;
    default:                return sinf(SFX_TWO_PI * p);
    }
}

static void mix_into(Sint16 *pcm, int total, int idx, float add) {
    if (idx < 0 || idx >= total) return;
    float v = (float)pcm[idx] / 32767.0f + add;
    if (v > 1.0f) v = 1.0f;
    else if (v < -1.0f) v = -1.0f;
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

static Sint16 *slot_pcm(int id, int *total) {
    if (id < 0 || id >= SFX_SLOTS || g_slots[id].pcm == NULL) return NULL;
    *total = (int)(g_slots[id].len / sizeof(Sint16));
    return g_slots[id].pcm;
}

bool sfx_create(int id, float seconds) {
    if (id < 0 || id >= SFX_SLOTS || seconds <= 0.0f) return false;
    int samples = (int)(seconds * (float)SFX_RATE);
    if (samples < 1) samples = 1;
    Sint16 *pcm = (Sint16 *)SDL_calloc((size_t)samples, sizeof(Sint16));
    if (pcm == NULL) return false;
    device_lock();
    if (g_slots[id].pcm != NULL) SDL_free(g_slots[id].pcm);
    g_slots[id].pcm = pcm;
    g_slots[id].len = (Uint32)samples * (Uint32)sizeof(Sint16);
    g_voice_on[id] = 0;
    device_unlock();
    return true;
}

bool sfx_load_pcm(int id, const Sint16 *samples, int count) {
    if (id < 0 || id >= SFX_SLOTS || samples == NULL || count <= 0) return false;
    Sint16 *pcm = (Sint16 *)SDL_malloc((size_t)count * sizeof(Sint16));
    if (pcm == NULL) return false;
    memcpy(pcm, samples, (size_t)count * sizeof(Sint16));
    device_lock();
    if (g_slots[id].pcm != NULL) SDL_free(g_slots[id].pcm);
    g_slots[id].pcm = pcm;
    g_slots[id].len = (Uint32)count * (Uint32)sizeof(Sint16);
    g_voice_on[id] = 0;
    device_unlock();
    return true;
}

bool sfx_load_wav(int id, const uint8_t *wav_data, Uint32 wav_size) {
    if (id < 0 || id >= SFX_SLOTS || wav_data == NULL || wav_size == 0) return false;
    Sint16 *pcm = NULL;
    Uint32 count = 0, rate = 0;
    if (!sfx_wav_decode(wav_data, wav_size, &pcm, &count, &rate)) return false;
    device_lock();
    if (g_slots[id].pcm != NULL) SDL_free(g_slots[id].pcm);
    g_slots[id].pcm = pcm;
    g_slots[id].len = count * (Uint32)sizeof(Sint16);
    g_voice_on[id] = 0;
    device_unlock();
    (void)rate;
    return true;
}

void sfx_tone(int id, float start, float dur, float f0, float f1, float vol, SfxWave wave, float decay) {
    int total = 0;
    Sint16 *pcm = slot_pcm(id, &total);
    if (pcm == NULL || dur <= 0.0f || start < 0.0f || f0 <= 0.0f || f1 <= 0.0f) return;
    int wi = (int)wave;
    if (wi < 0 || wi > (int)SFX_WAVE_SAW) wi = (int)SFX_WAVE_SINE;
    int st = (int)(start * (float)SFX_RATE);
    int n = (int)(dur * (float)SFX_RATE);
    if (st >= total) return;
    if (st + n > total) n = total - st;
    if (n <= 0) return;
    render_tone(pcm, total, st, n, f0, f1, clampf(vol, 0.0f, 1.0f), (SfxWave)wi, decay);
}

void sfx_noise(int id, float start, float dur, float vol, float decay, float lowpass) {
    int total = 0;
    Sint16 *pcm = slot_pcm(id, &total);
    if (pcm == NULL || dur <= 0.0f || start < 0.0f) return;
    int st = (int)(start * (float)SFX_RATE);
    int n = (int)(dur * (float)SFX_RATE);
    if (st >= total) return;
    if (st + n > total) n = total - st;
    if (n <= 0) return;
    render_noise(pcm, total, st, n, clampf(vol, 0.0f, 1.0f), decay, clampf(lowpass, 0.01f, 1.0f));
}

void sfx_notes(int id, float start, float note_dur, const float *freqs, int count,
               float vol, SfxWave wave, float decay) {
    if (freqs == NULL || count <= 0 || note_dur <= 0.0f || start < 0.0f) return;
    for (int k = 0; k < count; k++) {
        sfx_tone(id, start + (float)k * note_dur, note_dur, freqs[k], freqs[k], vol, wave, decay);
    }
}

/* ------------------------------------------------------------------ audio callback */

static void SDLCALL mix_callback(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    Sint16 *out = (Sint16 *)stream;
    int frames = len / (int)sizeof(Sint16);
    if (frames <= 0) return;
    memset(stream, 0, (size_t)len);

    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > SFX_MIX_CHUNK) n = SFX_MIX_CHUNK;
        Sint32 acc[SFX_MIX_CHUNK];
        for (int i = 0; i < n; i++) acc[i] = 0;

        for (int id = 0; id < SFX_SLOTS; id++) {
            if (!g_voice_on[id]) continue;
            const SfxSlot *s = &g_slots[id];
            if (s->pcm == NULL || s->len == 0) { g_voice_on[id] = 0; continue; }
            Uint32 total = s->len / (Uint32)sizeof(Sint16);
            Uint32 pos = g_voice_pos[id];
            for (int i = 0; i < n; i++) {
                if (pos >= total) { g_voice_on[id] = 0; break; }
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
                if (g_music_frozen && g_music_pause_mix <= 0.0f) continue;

                if (g_music.gain < g_music.target) {
                    g_music.gain += MUSIC_RAMP_STEP;
                    if (g_music.gain > g_music.target) g_music.gain = g_music.target;
                } else if (g_music.gain > g_music.target) {
                    g_music.gain -= MUSIC_RAMP_STEP;
                    if (g_music.gain < g_music.target) g_music.gain = g_music.target;
                }

                if (g_music.gain > 0.0f) {
                    if (g_music.is_wav) {
                        if (g_music.stream.info.total_samples > 0) {
                            if (g_music.stream.pos >= g_music.stream.info.total_samples) {
                                if (g_music.mode == MUSIC_MODE_INTRO) {
                                    if (g_music.chain_info.total_samples > 0) {
                                        g_music.stream.info = g_music.chain_info;
                                        wav_stream_reset(&g_music.stream);
                                        g_music.wav_id = g_music.chain_wav_id;
                                        g_music.mode = MUSIC_MODE_LOOP;
                                    } else {
                                        g_music.mode = MUSIC_MODE_ENDED;
                                    }
                                } else if (g_music.mode == MUSIC_MODE_ONCE) {
                                    g_music.mode = MUSIC_MODE_ENDED;
                                } else {
                                    wav_stream_reset(&g_music.stream);
                                }
                            }
                            if (g_music.mode != MUSIC_MODE_ENDED) {
                                Sint16 smp = wav_stream_next(&g_music.stream);
                                acc[i] += (Sint32)((float)smp * g_music.gain * g_music_pause_mix);
                            }
                        }
                    } else if (g_music.total > 0) {
                        if (g_music.pos >= g_music.total) {
                            if (g_music.mode == MUSIC_MODE_INTRO) {
                                if (g_music.chain != NULL && g_music.chain_total > 0) {
                                    g_music.pcm = g_music.chain;
                                    g_music.total = g_music.chain_total;
                                    g_music.pos = 0;
                                    g_music.mode = MUSIC_MODE_LOOP;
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
                }

                if (g_music.mode == MUSIC_MODE_ENDED && g_music.target > 0.0f) {
                    g_music.target = 0.0f;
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
            if (v > 32767) v = 32767;
            else if (v < -32768) v = -32768;
            out[done + i] = (Sint16)v;
        }
        done += n;
    }
}

bool sfx_init(void) {
    if (g_dev != 0) return true;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return false;
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = SFX_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = mix_callback;
    want.userdata = NULL;
    g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_dev == 0) return false;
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
    if (g_dev == 0 || id < 0 || id >= SFX_SLOTS) return;
    if (g_slots[id].pcm == NULL || g_slots[id].len == 0) return;
    device_lock();
    g_voice_pos[id] = 0;
    g_voice_on[id] = 1;
    device_unlock();
}

void sfx_play(int id)          { start_voice(id); }
void sfx_play_priority(int id) { start_voice(id); }

void sfx_music_play(const Sint16 *samples, int count, float gain) {
    device_lock();
    music_request_pcm(samples, count, MUSIC_MODE_LOOP, NULL, 0, gain);
    device_unlock();
}

void sfx_music_play_intro(const Sint16 *intro, int intro_count, const Sint16 *samples, int count, float gain) {
    device_lock();
    if (intro == NULL || intro_count <= 0) {
        music_request_pcm(samples, count, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else if (samples == NULL || count <= 0) {
        music_request_pcm(intro, intro_count, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else {
        music_request_pcm(intro, intro_count, MUSIC_MODE_INTRO, samples, count, gain);
    }
    device_unlock();
}

void sfx_music_play_once(const Sint16 *samples, int count, float gain) {
    device_lock();
    music_request_pcm(samples, count, MUSIC_MODE_ONCE, NULL, 0, gain);
    device_unlock();
}

void sfx_music_play_wav(const uint8_t *wav, Uint32 wav_size, float gain) {
    device_lock();
    music_request_wav(wav, wav_size, MUSIC_MODE_LOOP, NULL, 0, gain);
    device_unlock();
}

void sfx_music_play_wav_intro(const uint8_t *intro_wav, Uint32 intro_size,
                              const uint8_t *loop_wav, Uint32 loop_size, float gain) {
    device_lock();
    if (intro_wav == NULL || intro_size == 0) {
        music_request_wav(loop_wav, loop_size, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else if (loop_wav == NULL || loop_size == 0) {
        music_request_wav(intro_wav, intro_size, MUSIC_MODE_LOOP, NULL, 0, gain);
    } else {
        music_request_wav(intro_wav, intro_size, MUSIC_MODE_INTRO, loop_wav, loop_size, gain);
    }
    device_unlock();
}

void sfx_music_play_wav_once(const uint8_t *wav, Uint32 wav_size, float gain) {
    device_lock();
    music_request_wav(wav, wav_size, MUSIC_MODE_ONCE, NULL, 0, gain);
    device_unlock();
}

void sfx_music_stop(void) {
    device_lock();
    g_music_next_valid = 0;
    if (g_music_on) g_music.target = 0.0f;
    device_unlock();
}

void sfx_music_set_frozen(int frozen) {
    device_lock();
    g_music_frozen = frozen ? 1 : 0;
    device_unlock();
}

void sfx_stop_voices(void) {
    device_lock();
    for (int i = 0; i < SFX_SLOTS; i++) g_voice_on[i] = 0;
    device_unlock();
}
