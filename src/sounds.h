#ifndef SOUNDS_H
#define SOUNDS_H

enum {
    SND_JUMP = 0, SND_JUMP_BIG, SND_COIN, SND_BUMP, SND_STOMP, SND_BREAK,
    SND_POWERUP_APPEAR, SND_POWERUP, SND_FIREBALL, SND_1UP, SND_SHRINK,
    SND_DEATH, SND_FLAGPOLE, SND_STAGE_CLEAR, SND_GAME_OVER, SND_KICK,
    SND_PIPE, SND_PAUSE, SND_FIREWORKS, SND_BOWSER_FALL, SND_BOWSER_FIRE,
    SND_INTRO, /* intentionally silent: the WORLD x-y intro screen has no jingle in the original */
    SND_TICK,  /* timer tick while the remaining time drains at the end of a level */
    SND_GROW_VINE, /* PlayGrowVine: Setup_Vine (Sfx_GrowVine on square 2, $20 frames) */
    SND_COUNT
};

enum {
    MUSIC_NONE = -1,
    MUSIC_GROUND = 0,        /* GroundMusic: 144-frame lead-in once, then the 5184-frame loop */
    MUSIC_UNDERGROUND,       /* UndergroundMusic: 756-frame loop */
    MUSIC_CASTLE,            /* CastleMusic: 480-frame loop */
    MUSIC_STAR,              /* StarPowerMusic (area queue $fb = $40): 192-frame loop */
    MUSIC_PIPE_INTRO,        /* PipeIntroMusic: 145-frame jingle padded with silence, looped for the scene */
    MUSIC_GROUND_FAST,       /* hurry-up (NoteLengthTblAdder = 8): 96-frame fast lead-in, then 3456-frame loop */
    MUSIC_UNDERGROUND_FAST,  /* 504-frame loop */
    MUSIC_CASTLE_FAST,       /* 384-frame loop */
    MUSIC_STAR_FAST,         /* 96-frame loop */
    MUSIC_TIME_RUNNING_OUT,  /* TimeRunningOutMusic: one-shot 168-frame event jingle (timer 100 -> 99) */
    MUSIC_GROUND_LEADIN,     /* 144-frame lead-in prelude of MUSIC_GROUND (not a stand-alone track) */
    MUSIC_GROUND_LEADIN_FAST,/* 96-frame hurry-up lead-in prelude of MUSIC_GROUND_FAST */
    MUSIC_WATER,             /* WaterMusic (area queue $fb = $02, areas 2-2 and 7-2): 1536-frame loop */
    MUSIC_WATER_FAST,        /* hurry-up water music: 1152-frame loop */
    MUSIC_COUNT
};

void sounds_build(void);
void sounds_play(int id);
void sounds_play_priority(int id);
void sounds_music(int id);
/* Pause toggle (original PauseSoundQueue = 1/2 + PauseModeFlag): clears the SFX voices and
 * plays the pause blip (SND_PAUSE, PlayPause).  sfx_music_set_frozen keeps the music track
 * frozen (position kept) while the game is paused or the blip is still running. */
void sounds_pause_begin(void);
void sounds_music_frozen(int frozen);

#endif
