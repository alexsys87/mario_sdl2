#include "sounds.h"
#include "sfx.h"
#include "sfx_pcm.h"
#include "music_pcm.h"

void sounds_build(void) {
    for (int i = 0; i < SND_COUNT; i++) {
        if (SND_PCM_TABLE[i].data != 0 && SND_PCM_TABLE[i].count > 0) {
            sfx_load_pcm(i, SND_PCM_TABLE[i].data, SND_PCM_TABLE[i].count);
        }
    }
}

void sounds_play(int id) {
    if (id >= 0 && id < SND_COUNT) {
        sfx_play(id);
    }
}

void sounds_play_priority(int id) {
    if (id >= 0 && id < SND_COUNT) {
        sfx_play_priority(id);
    }
}

void sounds_pause_begin(void) {
    /* SoundEngine pause mode: the sound buffers are cleared (StopSquare1/2/NoiseSfx) and the
     * pause blip (square 1: tones $64, $44, $64, $44 over 42 frames) is played. */
    sfx_stop_voices();
    sfx_play(SND_PAUSE);
}

void sounds_music_frozen(int frozen) {
    sfx_music_set_frozen(frozen);
}

void sounds_music(int id) {
    if (id < 0 || id >= MUSIC_COUNT || id >= (int)(sizeof(MUSIC_PCM_TABLE) / sizeof(MUSIC_PCM_TABLE[0]))) {
        sfx_music_stop();
        return;
    }
    const MusicPcm *m = &MUSIC_PCM_TABLE[id];
    switch (id) {
    case MUSIC_GROUND:
    case MUSIC_GROUND_FAST: {
        /* The ground theme plays its lead-in once and then loops the main body; the hurry-up
         * version has its own (faster) 96-frame lead-in. */
        const MusicPcm *in = &MUSIC_PCM_TABLE[id == MUSIC_GROUND ? MUSIC_GROUND_LEADIN : MUSIC_GROUND_LEADIN_FAST];
        sfx_music_play_intro(in->data, in->count, m->data, m->count, 1.0f);
        break;
    }
    case MUSIC_TIME_RUNNING_OUT:
        /* Event music: plays once, then update_music switches to the fast area track. */
        sfx_music_play_once(m->data, m->count, 1.0f);
        break;
    default:
        sfx_music_play(m->data, m->count, 1.0f);
        break;
    }
}
