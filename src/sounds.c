#include "sounds.h"
#include "sfx.h"
#include "sfx_pcm.h"
#include "music_pcm.h"

void sounds_build(void) {
    for (int i = 0; i < SND_COUNT; i++) {
        if (SND_WAV_TABLE[i].data != 0 && SND_WAV_TABLE[i].size > 0) {
            sfx_load_wav(i, SND_WAV_TABLE[i].data, SND_WAV_TABLE[i].size);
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
    /* SoundEngine pause mode: clear SFX voices and play the pause blip. */
    sfx_stop_voices();
    sfx_play(SND_PAUSE);
}

void sounds_music_frozen(int frozen) {
    sfx_music_set_frozen(frozen);
}

void sounds_music(int id) {
    if (id < 0 || id >= MUSIC_COUNT || id >= (int)(sizeof(MUSIC_WAV_TABLE) / sizeof(MUSIC_WAV_TABLE[0]))) {
        sfx_music_stop();
        return;
    }
    const MusicWav *m = &MUSIC_WAV_TABLE[id];
    switch (id) {
    case MUSIC_GROUND:
    case MUSIC_GROUND_FAST: {
        const MusicWav *in = &MUSIC_WAV_TABLE[id == MUSIC_GROUND ? MUSIC_GROUND_LEADIN : MUSIC_GROUND_LEADIN_FAST];
        sfx_music_play_wav_intro(in->data, in->size, m->data, m->size, 1.0f);
        break;
    }
    case MUSIC_TIME_RUNNING_OUT:
        sfx_music_play_wav_once(m->data, m->size, 1.0f);
        break;
    default:
        sfx_music_play_wav(m->data, m->size, 1.0f);
        break;
    }
}
