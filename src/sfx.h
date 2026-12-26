#ifndef SFX_H
#define SFX_H

/*
 * sfx.h -- sound effects for SDL2 core audio (no files, no SDL_mixer).
 *
 * A sound is a slot (0 .. SFX_SLOTS-1) holding a mono 44.1 kHz S16 PCM buffer.
 * You create a blank sound with sfx_create(id, seconds) and mix layers into it
 * with sfx_tone / sfx_noise / sfx_notes; layers may overlap in time and are
 * summed (clamped to [-1, 1]).  Alternatively sfx_load_pcm() loads a finished
 * PCM buffer (this is how the exact NES Battle City sounds from sfx_pcm.h are
 * installed by sounds.c).
 *
 *   enum { SND_SHOOT = 0, SND_EXPLODE, SND_COUNT };
 *
 *   sfx_init();                                  // once at startup; false = no audio device
 *   sfx_create(SND_SHOOT, 0.10f);
 *   sfx_tone(SND_SHOOT, 0.0f, 0.10f, 1500.0f, 320.0f, 0.22f, SFX_WAVE_SQUARE, 1.2f);
 *   sfx_load_pcm(SND_EXPLODE, pcm, sample_count);
 *   ...
 *   sfx_play(SND_SHOOT);                         // in the game loop
 *   sfx_play_priority(SND_EXPLODE);              // important sounds
 *   sfx_shutdown();                              // before exit
 *
 * Playback is polyphonic: all triggered slots are mixed in an SDL audio
 * callback (overlapping effects are heard together). If there is no audio
 * device every playback call is a harmless no-op. Do NOT call sfx_init() in
 * --smoke-test mode (audio is not needed to render frames and can stall on
 * headless machines).
 */

#include <SDL2/SDL.h>
#include <stdbool.h>

#define SFX_SLOTS 32

typedef enum {
    SFX_WAVE_SINE = 0,
    SFX_WAVE_SQUARE,
    SFX_WAVE_TRIANGLE,
    SFX_WAVE_SAW
} SfxWave;

/* Open the audio device (44.1 kHz, mono, S16). Returns true if playback is available. */
bool sfx_init(void);
/* True while an audio device is open. */
bool sfx_available(void);
/* Stop audio, close the device and free all sound buffers. */
void sfx_shutdown(void);
/* Free all sound buffers (keeps the device open); slots become reusable. */
void sfx_reset(void);

/* Allocate a blank sound in slot id with the given duration (replaces any previous sound). */
bool sfx_create(int id, float seconds);

/* Load a finished mono 44.1 kHz S16 PCM buffer into slot id (replaces any previous sound).
 * The buffer is copied, so the caller's array may be read-only/static. */
bool sfx_load_pcm(int id, const Sint16 *samples, int count);

/* Mix a tone/sweep layer into sound id, starting at `start` seconds and lasting `dur` seconds.
 * Frequency sweeps exponentially from f0 to f1 Hz. vol = 0..1, decay = envelope power
 * (0 = flat, 1..2 = percussive fade, larger = shorter). */
void sfx_tone(int id, float start, float dur, float f0, float f1, float vol, SfxWave wave, float decay);

/* Mix low-passed white noise: vol = 0..1, decay as above, lowpass = 0.01 (dull) .. 1 (bright hiss). */
void sfx_noise(int id, float start, float dur, float vol, float decay, float lowpass);

/* Mix a melody: `count` steady notes of note_dur seconds starting at `start` seconds. */
void sfx_notes(int id, float start, float note_dur, const float *freqs, int count,
               float vol, SfxWave wave, float decay);

/* Queue sound id for playback. sfx_play drops the request when ~70 ms of audio is
 * already queued (keeps rapid fire sounds crisp); sfx_play_priority allows ~1.2 s
 * of backlog for important sounds (explosions, deaths, fanfares). */
void sfx_play(int id);
void sfx_play_priority(int id);

/* Background music mixed alongside the one-shot voices.  Track changes crossfade (~15 ms).
 *   sfx_music_play       - loop `samples` forever;
 *   sfx_music_play_intro - play `intro` once, then loop `samples` (ground theme lead-in);
 *   sfx_music_play_once  - play `samples` once and stop (event jingle);
 *   sfx_music_stop       - fade out (a new request cancels the fade-out). */
void sfx_music_play(const Sint16 *samples, int count, float gain);
void sfx_music_play_intro(const Sint16 *intro, int intro_count, const Sint16 *samples, int count, float gain);
void sfx_music_play_once(const Sint16 *samples, int count, float gain);
void sfx_music_stop(void);

/* Pause mode (original PauseModeFlag): while frozen the music keeps its play position and
 * fades to silence within a few ms; unfreezing fades it back in from the same sample (the
 * original simply stops running the music handler while the game is paused, and resumes it
 * afterwards).  Track switches requested while frozen are applied once unfrozen. */
void sfx_music_set_frozen(int frozen);
/* Stop all one-shot SFX voices at once (the original clears the sound buffers on a pause). */
void sfx_stop_voices(void);

#endif /* SFX_H */
