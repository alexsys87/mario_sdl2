#ifndef SFX_H
#define SFX_H

/*
 * sfx.h -- sound effects & music for SDL2 core audio (no files, no SDL_mixer).
 *
 * Output runs at 22.05 kHz mono S16.  Assets are stored as standard 4-bit IMA ADPCM
 * WAV byte arrays (sfx_pcm.h / music_pcm.h), editable in Audacity and re-packed via
 * tools/wav2h.py.  The decoder also accepts plain 16-bit mono PCM WAV files.
 */

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#define SFX_SLOTS 32
#define SFX_SAMPLE_RATE 22050

typedef enum {
    SFX_WAVE_SINE = 0,
    SFX_WAVE_SQUARE,
    SFX_WAVE_TRIANGLE,
    SFX_WAVE_SAW
} SfxWave;

/* Open the audio device (22.05 kHz, mono, S16). Returns true if playback is available. */
bool sfx_init(void);
/* True while an audio device is open. */
bool sfx_available(void);
/* Stop audio, close the device and free all sound buffers. */
void sfx_shutdown(void);
/* Free all sound buffers (keeps the device open); slots become reusable. */
void sfx_reset(void);

/* Allocate a blank sound in slot id with the given duration (replaces any previous sound). */
bool sfx_create(int id, float seconds);

/* Load a finished mono S16 PCM buffer (at SFX_SAMPLE_RATE) into slot id. */
bool sfx_load_pcm(int id, const Sint16 *samples, int count);

/* Decode a mono IMA ADPCM (or 16-bit PCM) WAV byte array into a freshly allocated S16 buffer.
 * Caller frees *out_samples with SDL_free(). Returns false on invalid/unsupported WAV. */
bool sfx_wav_decode(const uint8_t *wav_data, Uint32 wav_size,
                    Sint16 **out_samples, Uint32 *out_count, Uint32 *out_rate);

/* Decode and load a mono IMA ADPCM (or 16-bit PCM) WAV byte array into slot id. */
bool sfx_load_wav(int id, const uint8_t *wav_data, Uint32 wav_size);

/* Mix a tone/sweep layer into sound id. */
void sfx_tone(int id, float start, float dur, float f0, float f1, float vol, SfxWave wave, float decay);

/* Mix low-passed white noise. */
void sfx_noise(int id, float start, float dur, float vol, float decay, float lowpass);

/* Mix a melody of `count` steady notes. */
void sfx_notes(int id, float start, float note_dur, const float *freqs, int count,
               float vol, SfxWave wave, float decay);

/* Queue sound id for playback. */
void sfx_play(int id);
void sfx_play_priority(int id);

/* Background music (PCM API kept for compatibility). */
void sfx_music_play(const Sint16 *samples, int count, float gain);
void sfx_music_play_intro(const Sint16 *intro, int intro_count, const Sint16 *samples, int count, float gain);
void sfx_music_play_once(const Sint16 *samples, int count, float gain);

/* Background music streamed directly from embedded mono IMA ADPCM / PCM WAV arrays. */
void sfx_music_play_wav(const uint8_t *wav, Uint32 wav_size, float gain);
void sfx_music_play_wav_intro(const uint8_t *intro_wav, Uint32 intro_size,
                              const uint8_t *loop_wav, Uint32 loop_size, float gain);
void sfx_music_play_wav_once(const uint8_t *wav, Uint32 wav_size, float gain);

void sfx_music_stop(void);

/* Pause mode: hold music position and fade to silence. */
void sfx_music_set_frozen(int frozen);
/* Stop all one-shot SFX voices immediately. */
void sfx_stop_voices(void);

#endif /* SFX_H */
