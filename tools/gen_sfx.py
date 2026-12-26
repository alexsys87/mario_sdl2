#!/usr/bin/env python3
"""Render original Super Mario Bros. SFX/jingles/music to PCM using captured NES APU register writes.

Input : nes_disasm_kit/work/smb_audio/*.txt  (frame, APU register, value logged from FCEUX while playing
        the original game and triggering its own sound queues; see capture_smb_audio.lua,
        capture_music.lua and capture_hurry.lua in nes_disasm_kit/work/movies)
Output: src/sfx_pcm.h, src/music_pcm.h (44.1 kHz mono S16 PCM arrays) and build/sfx_wav/*.wav for inspection.

The APU model (2 pulse channels, triangle, noise, frame sequencer, nonlinear mixer) and the output
high-pass/low-pass filter are the same generic NES 2A03 model used for our Battle City port.
"""
import math
import struct
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CAP = ROOT.parent / 'nes_disasm_kit' / 'work' / 'smb_audio'
OUT_H = ROOT / 'src' / 'sfx_pcm.h'
WAV_DIR = ROOT / 'build' / 'sfx_wav'

CPU_HZ = 1789773.0
FRAME_CPU = 29780.5
FRAME_SEQ_CYCLES = CPU_HZ / 240.0
OUT_RATE = 44100
OVERSAMPLE = 4
FADE_SAMPLES = 96

LENGTH_TABLE = [
    10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
    12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30,
]
DUTY = (
    (0, 1, 0, 0, 0, 0, 0, 0),
    (0, 1, 1, 0, 0, 0, 0, 0),
    (0, 1, 1, 1, 1, 0, 0, 0),
    (1, 0, 0, 1, 1, 1, 1, 1),
)
TRI_SEQ = tuple(range(15, -1, -1)) + tuple(range(0, 16))
NOISE_PERIODS = (4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068)


class Envelope:
    __slots__ = ("start", "decay", "divider", "loop", "const", "vol")
    def __init__(self):
        self.start = False; self.decay = 0; self.divider = 0; self.loop = 0; self.const = 0; self.vol = 0
    def clock(self):
        if self.start:
            self.start = False; self.decay = 15; self.divider = self.vol
        elif self.divider == 0:
            self.divider = self.vol
            if self.decay > 0: self.decay -= 1
            elif self.loop: self.decay = 15
        else:
            self.divider -= 1
    def output(self):
        return self.vol if self.const else self.decay


class Pulse:
    __slots__ = ("ch", "duty", "halt", "env", "sweep_enable", "sweep_period", "sweep_negate",
                 "sweep_shift", "sweep_reload", "sweep_counter", "period", "phase", "duty_pos", "length",
                 "enabled")
    def __init__(self, ch):
        self.ch = ch; self.duty = 0; self.halt = 0; self.env = Envelope()
        self.sweep_enable = 0; self.sweep_period = 0; self.sweep_negate = 0; self.sweep_shift = 0
        self.sweep_reload = False; self.sweep_counter = 0; self.period = 0; self.phase = 0.0
        self.duty_pos = 0; self.length = 0; self.enabled = False
    def write0(self, v):
        self.duty = (v >> 6) & 3; self.halt = (v >> 5) & 1; self.env.loop = self.halt
        self.env.const = (v >> 4) & 1; self.env.vol = v & 15
    def write1(self, v):
        self.sweep_enable = (v >> 7) & 1; self.sweep_period = (v >> 4) & 7
        self.sweep_negate = (v >> 3) & 1; self.sweep_shift = v & 7; self.sweep_reload = True
    def write2(self, v):
        self.period = (self.period & 0x700) | v
    def write3(self, v):
        self.period = (self.period & 0xFF) | ((v & 7) << 8)
        self.length = LENGTH_TABLE[(v >> 3) & 0x1F]
        self.env.start = True; self.duty_pos = 0; self.phase = 0.0; self.sweep_reload = True
    def target_period(self):
        change = self.period >> self.sweep_shift
        if self.sweep_negate:
            t = self.period - change - (1 if self.ch == 0 else 0)
        else:
            t = self.period + change
        return 0 if t < 0 else t
    def muted(self):
        return self.period < 8 or self.target_period() > 0x7FF
    def clock_quarter(self):
        self.env.clock()
    def clock_half(self):
        if self.enabled and not self.halt and self.length > 0: self.length -= 1
        if self.sweep_counter == 0 and self.sweep_enable and self.sweep_shift > 0 and not self.muted():
            self.period = self.target_period()
        if self.sweep_counter == 0 or self.sweep_reload:
            self.sweep_counter = self.sweep_period; self.sweep_reload = False
        else:
            self.sweep_counter -= 1
    def clock_timer(self, apu_cycles):
        self.phase += apu_cycles
        p = self.period + 1
        if self.phase >= p:
            wraps = int(self.phase // p)
            self.phase -= wraps * p
            self.duty_pos = (self.duty_pos + wraps) & 7
    def output(self):
        if not self.enabled or self.length == 0 or self.period < 8 or self.muted(): return 0
        if not DUTY[self.duty][self.duty_pos]: return 0
        return self.env.output()


class Triangle:
    __slots__ = ("control", "reload", "linear", "reload_flag", "period", "phase", "seq_pos", "length",
                 "enabled")
    def __init__(self):
        self.control = 0; self.reload = 0; self.linear = 0; self.reload_flag = False
        self.period = 0; self.phase = 0.0; self.seq_pos = 16; self.length = 0; self.enabled = False
    def write0(self, v):
        # $4008 only sets the control flag and reload value; the reload flag itself is
        # armed by $400B (see write3), so writing $4008 alone does not restart the
        # linear counter (confirmed against FCEUX: underground frame 54 writes $4008=$1F
        # with no $400B and the triangle stays silent).
        self.control = (v >> 7) & 1; self.reload = v & 0x7F
    def write2(self, v):
        self.period = (self.period & 0x700) | v
    def write3(self, v):
        self.period = (self.period & 0xFF) | ((v & 7) << 8)
        self.length = LENGTH_TABLE[(v >> 3) & 0x1F]; self.reload_flag = True; self.phase = 0.0
    def clock_quarter(self):
        if self.reload_flag: self.linear = self.reload
        elif self.linear > 0: self.linear -= 1
        if not self.control: self.reload_flag = False
    def clock_half(self):
        if self.enabled and not self.control and self.length > 0: self.length -= 1
    def clock_timer(self, cpu_cycles):
        self.phase += cpu_cycles
        p = self.period + 1
        if self.phase >= p:
            wraps = int(self.phase // p)
            self.phase -= wraps * p
            if self.enabled and self.length > 0 and self.linear > 0:
                self.seq_pos = (self.seq_pos + wraps) & 31
    def output(self):
        return TRI_SEQ[self.seq_pos]


class Noise:
    __slots__ = ("halt", "env", "mode", "period_idx", "phase", "lfsr", "length", "enabled")
    def __init__(self):
        self.halt = 0; self.env = Envelope(); self.mode = 0; self.period_idx = 0
        self.phase = 0.0; self.lfsr = 1; self.length = 0; self.enabled = False
    def write0(self, v):
        self.halt = (v >> 5) & 1; self.env.loop = self.halt; self.env.const = (v >> 4) & 1; self.env.vol = v & 15
    def write2(self, v):
        self.mode = (v >> 7) & 1; self.period_idx = v & 15; self.phase = 0.0
    def write3(self, v):
        self.length = LENGTH_TABLE[(v >> 3) & 0x1F]; self.env.start = True
    def clock_quarter(self):
        self.env.clock()
    def clock_half(self):
        if self.enabled and not self.halt and self.length > 0: self.length -= 1
    def clock_timer(self, cpu_cycles):
        self.phase += cpu_cycles
        p = NOISE_PERIODS[self.period_idx]
        if self.phase >= p:
            wraps = int(self.phase // p)
            self.phase -= wraps * p
            tap = 6 if self.mode else 1
            lfsr = self.lfsr
            for _ in range(wraps):
                fb = (lfsr ^ (lfsr >> tap)) & 1
                lfsr = (lfsr >> 1) | (fb << 14)
            self.lfsr = lfsr
    def output(self):
        if not self.enabled or self.length == 0 or (self.lfsr & 1): return 0
        return self.env.output()


# APU frame sequencer ($4017): steps are (CPU cycles, quarter-clocks?, half-clocks?).
# The game writes $4017 = $FF (mode 1, reset + immediate quarter+half clock) every frame
# and then $4015 = $0F, so in practice the sequencer is restarted once per 60 Hz frame:
# 4 quarter clocks and 2 half clocks per frame (240 Hz envelopes / 120 Hz length+sweep).
FRAME_STEPS = (
    ((7457.0, 1, 0), (14913.0, 1, 1), (22371.0, 1, 0), (29829.0, 1, 1)),   # mode 0: 4-step
    ((7457.0, 1, 0), (14913.0, 1, 1), (22371.0, 1, 0), (29829.0, 0, 0),
     (37281.0, 1, 1)),                                                       # mode 1: 5-step
)
FRAME_WRAP = (29830.0, 37282.0)


class APU:
    def __init__(self):
        self.p1 = Pulse(0); self.p2 = Pulse(1); self.tri = Triangle(); self.noise = Noise()
        self.frame_cycles = 0.0; self.frame_mode = 0; self.frame_step = 0
    def write(self, reg, val):
        val &= 0xFF
        if reg == 0x4000: self.p1.write0(val)
        elif reg == 0x4001: self.p1.write1(val)
        elif reg == 0x4002: self.p1.write2(val)
        elif reg == 0x4003: self.p1.write3(val)
        elif reg == 0x4004: self.p2.write0(val)
        elif reg == 0x4005: self.p2.write1(val)
        elif reg == 0x4006: self.p2.write2(val)
        elif reg == 0x4007: self.p2.write3(val)
        elif reg == 0x4008: self.tri.write0(val)
        elif reg == 0x400A: self.tri.write2(val)
        elif reg == 0x400B: self.tri.write3(val)
        elif reg == 0x400C: self.noise.write0(val)
        elif reg == 0x400E: self.noise.write2(val)
        elif reg == 0x400F: self.noise.write3(val)
        elif reg == 0x4015:
            # Channel enables: clearing a bit immediately silences the channel by
            # zeroing its length counter (StopSquare1Sfx / StopSquare2Sfx write $0E/$0D,
            # LoadHeader writes $0B).  A set bit only enables the channel.
            for ch, bit in ((self.p1, 0x01), (self.p2, 0x02), (self.tri, 0x04), (self.noise, 0x08)):
                ch.enabled = bool(val & bit)
                if not ch.enabled:
                    ch.length = 0
        elif reg == 0x4017:
            # Frame counter control: reset the sequencer; bit 7 selects 5-step
            # external-sync mode and clocks quarter + half immediately.
            self.frame_mode = 1 if (val & 0x80) else 0
            self.frame_cycles = 0.0; self.frame_step = 0
            if val & 0x80:
                self.quarter_frame(); self.half_frame()
    def quarter_frame(self):
        self.p1.env.clock(); self.p2.env.clock(); self.tri.clock_quarter(); self.noise.env.clock()
    def half_frame(self):
        self.p1.clock_half(); self.p2.clock_half(); self.tri.clock_half(); self.noise.clock_half()
    def clock_subsample(self, cpu_cycles):
        half = cpu_cycles * 0.5
        self.p1.clock_timer(half); self.p2.clock_timer(half)
        self.tri.clock_timer(cpu_cycles); self.noise.clock_timer(cpu_cycles)
        self.frame_cycles += cpu_cycles
        steps = FRAME_STEPS[self.frame_mode]
        while True:
            if self.frame_step < len(steps) and self.frame_cycles >= steps[self.frame_step][0]:
                _, q, h = steps[self.frame_step]
                if q: self.quarter_frame()
                if h: self.half_frame()
                self.frame_step += 1
                continue
            if self.frame_step >= len(steps) and self.frame_cycles >= FRAME_WRAP[self.frame_mode]:
                self.frame_cycles -= FRAME_WRAP[self.frame_mode]
                self.frame_step = 0
                continue
            break
        p = self.p1.output() + self.p2.output()
        pulse_out = 95.88 / (8128.0 / p + 100.0) if p else 0.0
        tnd = self.tri.output() / 8227.0 + self.noise.output() / 12241.0
        tnd_out = 159.79 / (1.0 / tnd + 100.0) if tnd else 0.0
        return pulse_out + tnd_out


def load_capture(name):
    events = []
    for line in (CAP / (name + '.txt')).read_text().splitlines():
        p = line.split()
        if len(p) != 3: continue
        f = int(p[0]); reg = int(p[1], 16); val = int(p[2], 16)
        if 0x4000 <= reg <= 0x4017:  # channel registers + $4015 enable / $4017 frame counter
            events.append((f, reg, val))
    if not events:
        raise RuntimeError('no APU events in ' + name)
    return events


def render_capture(name, frames, tail_frames=0, trim=True, start_frame=None, preroll=0, marks=None):
    """Render `frames` (+ tail) from a capture.  By default the clip starts at the first APU
    write; start_frame selects an absolute frame of the capture (used to cut exact music loops
    and the time-running-out jingle out of the longer captures).  preroll > 0 first simulates
    that many frames BEFORE start_frame with the capture's own register writes and discards
    their output, so the APU and filter state at sample 0 is the natural continuation of the
    preceding audio.  If `marks` is a dict, marks[F] records the raw sample count after F frames."""
    events = load_capture(name)
    if start_frame is not None:
        f0 = start_frame
        total = frames + tail_frames
        events = [e for e in events if f0 - preroll <= e[0] < f0 + total]
    else:
        f0 = events[0][0]
        preroll = 0
    by_frame = {}
    for f, reg, val in events:
        by_frame.setdefault(f - f0, []).append((reg, val))
    total_frames = frames + tail_frames
    apu = APU()
    int_rate = OUT_RATE * OVERSAMPLE
    cps = CPU_HZ / int_rate
    raw = []
    sub_sum = 0.0; sub_n = 0
    a_hp = math.exp(-2.0 * math.pi * 90.0 / OUT_RATE)
    a_lp = 1.0 - math.exp(-2.0 * math.pi * 14000.0 / OUT_RATE)
    hp_x = 0.0; hp_y = 0.0; lp_y = 0.0
    sim_cycles = -preroll * FRAME_CPU
    # Render every frame completely (an earlier version stopped one frame early, cutting the
    # last frame of each clip and making music loops one frame short).
    for fr in range(-preroll, total_frames):
        for reg, val in by_frame.get(fr, []):
            apu.write(reg, val)
        target = (fr + 1) * FRAME_CPU
        while sim_cycles < target:
            v = apu.clock_subsample(cps)
            sub_sum += v; sub_n += 1
            if sub_n == OVERSAMPLE:
                x = sub_sum / OVERSAMPLE
                y = x - hp_x + a_hp * hp_y
                hp_x = x; hp_y = y
                lp_y += a_lp * (y - lp_y)
                if fr >= 0:
                    raw.append(lp_y)
                sub_sum = 0.0; sub_n = 0
            sim_cycles += cps
        if marks is not None and fr >= 0:
            marks[fr + 1] = len(raw)
    if trim and raw:
        peak = max(abs(v) for v in raw)
        thr = max(peak * 0.0012, 1e-4)
        end = len(raw) - 1
        while end > 0 and abs(raw[end]) < thr: end -= 1
        end = min(len(raw), end + int(0.025 * OUT_RATE))
        raw = raw[:end]
        n = min(FADE_SAMPLES, len(raw))
        for i in range(n): raw[len(raw) - 1 - i] *= i / float(n)
    return raw


def render_loop(name, frames, start_frame, preroll, extra_frames=4, xfade_sec=0.04):
    """Render a seamless loop of exactly `frames` frames.

    The capture's APU register stream is periodic with `frames`, but the free-running triangle
    sequencer / noise LFSR phase is not reset by register writes, so consecutive iterations
    differ slightly in oscillator phase.  Render the loop plus a few extra frames (the start of
    the next iteration) and blend that continuation into the head (circular crossfade):
    out[-1]=raw[n-1] flows into out[0]=raw[n] sample-exactly, and the 40 ms blend absorbs the
    phase offset without shortening the loop.
    """
    marks = {}
    raw = render_capture(name, frames + extra_frames, 0, False, start_frame=start_frame,
                         preroll=preroll, marks=marks)
    n = marks[frames]
    x = min(int(xfade_sec * OUT_RATE), n // 4, len(raw) - n)
    if x <= 1:
        return raw[:n]
    out = list(raw[:n])
    for i in range(x):
        t = i / float(x)
        a = math.sin(t * math.pi * 0.5)
        b = math.cos(t * math.pi * 0.5)
        out[i] = raw[i] * a + raw[n + i] * b
    return out


def write_wav(name, pcm):
    WAV_DIR.mkdir(parents=True, exist_ok=True)
    with wave.open(str(WAV_DIR / (name + '.wav')), 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(OUT_RATE)
        w.writeframes(struct.pack('<%dh' % len(pcm), *pcm))


# (enum index, capture name, frames, tail, trim, kind)
SFX_LIST = [
    (0, 'jump_small', 40, 8, True, 'sfx'),        # PlaySmallJump: $28 frames
    (1, 'jump_big', 40, 8, True, 'sfx'),          # PlayBigJump: $28 frames
    (2, 'coin', 53, 8, True, 'sfx'),              # PlayCoinGrab: $35 frames
    (3, 'bump', 10, 8, True, 'sfx'),              # PlayBump: $0a frames
    (4, 'stomp', 14, 8, True, 'sfx'),             # PlaySwimStomp: $0e frames
    (5, 'break', 32, 8, True, 'sfx'),             # PlayBrickShatter: $20 frames
    (6, 'powerup_appear', 32, 8, True, 'sfx'),    # PlayGrowPowerUp: $10 (secondary counter -> 32)
    (7, 'powerup', 54, 8, True, 'sfx'),           # PlayPowerUpGrab: $36 frames
    (8, 'fireball', 5, 8, True, 'sfx'),           # PlayFireballThrow: $05 frames
    (9, 'oneup', 48, 8, True, 'sfx'),             # PlayExtraLife: $30 frames
    (10, 'shrink', 47, 8, True, 'sfx'),           # PlayPipeDownInj: $2f frames
    (11, 'death', 170, 0, True, 'sfx'),           # DeathMusic jingle
    (12, 'flagpole', 64, 8, True, 'sfx'),         # PlayFlagpoleSlide: $40 frames
    (13, 'stage_clear', 330, 0, True, 'sfx'),     # VictoryMusic jingle (~325 frames)
    (14, 'game_over', 220, 0, True, 'sfx'),       # GameOverMusic jingle (~217 frames)
    (15, 'smack', 14, 8, True, 'sfx'),            # PlaySmackEnemy: $0e frames (shell kick / fireball hits)
    (16, 'shrink', 47, 8, True, 'sfx'),           # PlayPipeDownInj (alias 16)
    (17, 'pause', 48, 8, True, 'sfx'),            # PlayPause: pause/unpause blip ($44/$64 tones, 42 frames, PauseSoundQueue 1/2)
    (18, 'fireworks', 32, 8, True, 'sfx'),        # PlayBlast: $20 frames
    (19, 'bowser_fall', 56, 8, True, 'sfx'),      # PlayBowserFall: $38 frames
    (20, 'bowser_fire', 64, 8, True, 'sfx'),      # PlayBowserFlame: $40 frames
    (22, 'tick', 6, 4, True, 'sfx'),              # PlayTimerTick: $06 frames (time draining at level end)
    (23, 'grow_vine', 64, 8, True, 'sfx'),        # PlayGrowVine: $20 frames (vine block / cloud vine Setup_Vine)
]

# Music PCM: exact original loops cut from APU captures at the real loop boundaries (the
# captured APU write streams were verified to repeat frame-exactly with these periods).
#   ground: GroundMusicHeaderOfs layout $11..$31: the 144-frame GroundLevelLeadIn ($11) plays
#           once, then the 5184-frame cycle from GroundLevelPart1 ($12) loops (the original
#           wrap at $32 goes back to $12, skipping the lead-in again);
#   underground 756 frames, castle 480, star 192 (Star_Cloud via the AREA queue $fb = $40);
#   water 1536 frames (WaterMusic via the AREA queue $fb = $02, areas 2-2 and 7-2; captured in
#           water_long with the same park-the-player method);
#   pipe_intro: 145-frame jingle + silence = the 360-frame capture, looped for the scene;
#   hurry variants (TimeRunningOutMusic sets NoteLengthTblAdder = 8, which stays in effect for
#           the area music afterwards), captured after the jingle by letting RunGameTimer
#           trigger it itself:
#           ground 3456, underground 504, castle 384, star 96 frames; the resumed ground
#           music restarts at Part1, so ground_hurry starts there; water 1152 frames
#           (water_hurry capture, fast iterations at absolute frames 5176 / 6328 / 7480);
#   ground_leadin / ground_leadin_hurry: the 144 / 96-frame ground lead-in (one-shot prelude
#           of the ground theme; the fast one is captured with NoteLengthTblAdder = 8 and a
#           reload of the ground area music, exactly what happens after the star ends or when
#           Mario returns from the bonus room after the hurry-up event);
#   time_running_out: the 168-frame event jingle (TimeRunningOutMusic, EventMusicQueue $fc = $40)
#           played once; the fast area music then resumes through MusicLoopBack.
#
# Slicing: the long captures (ground_long, *_long, *_hurry, ground_hurry_start) hold several
# exact iterations of each loop, so a loop is cut from a steady-state iteration and the APU is
# primed with the preceding iteration (preroll = loop length).  Every loop is rendered with a
# 40 ms circular crossfade of the next iteration's head into its own head (same length), which
# hides the free-running triangle/noise phase drift across iterations without shortening loops.
# One-shot clips (time-running-out jingle and ground lead-ins) are rendered as captured.
# (idx, wav name, capture, start_frame or None = first write, frames, loop, preroll)
MUSIC_LIST = [
    (0, 'ground_music', 'ground_long', 262 + 144, 5184, True, 0),
    (1, 'underground_music', 'underground_long', 1018, 756, True, 756),
    (2, 'castle_music', 'castle_long', 4367, 480, True, 480),
    (3, 'star_music_area', 'star_long', 5760, 192, True, 192),
    (4, 'pipe_intro_music', 'pipe_intro_long', None, 360, True, 0),
    (5, 'ground_hurry', 'ground_hurry_start', 10087 + 96, 3456, True, 0),
    (6, 'underground_hurry', 'underground_hurry', 5116, 504, True, 0),
    (7, 'castle_hurry', 'castle_hurry', 7581 + 384, 384, True, 384),
    (8, 'star_hurry', 'star_hurry', 9226 + 96, 96, True, 96),
    (9, 'time_running_out', 'ground_hurry', 383, 168, False, 0),
    (10, 'ground_leadin', 'ground_long', 262, 144, False, 0),
    (11, 'ground_leadin_hurry', 'ground_hurry_start', 10087, 96, False, 0),
    (12, 'water_music', 'water_long', 1798, 1536, True, 1536),
    (13, 'water_hurry', 'water_hurry', 6328, 1152, True, 1152),
]


def main():
    clips = []
    for idx, name, frames, tail, trim, kind in SFX_LIST:
        raw = render_capture(name, frames, tail, trim)
        pk = max((abs(v) for v in raw), default=0.0)
        clips.append((idx, name, raw, pk, kind))
        print('  %-18s %6.3f s peak %.4f' % (name, len(raw) / OUT_RATE, pk))
    # Normalise each clip to 0.82 peak (distinct sounds may overlap and are clamped by the mixer).
    lines = []
    lines.append('/* Auto-generated by tools/gen_sfx.py from original SMB APU register captures (FCEUX).')
    lines.append(' * 44.1 kHz mono S16 PCM rendered with a generic NES 2A03 APU model. */')
    lines.append('#ifndef SFX_PCM_H')
    lines.append('#define SFX_PCM_H')
    lines.append('#include <stdint.h>')
    lines.append('')
    lines.append('typedef struct { const int16_t *data; int count; } SndPcm;')
    lines.append('')
    for idx, name, raw, pk, kind in clips:
        gain = (0.82 * 32767.0) / pk if pk > 0 else 1.0
        pcm = [max(-32768, min(32767, int(round(v * gain)))) for v in raw]
        write_wav('%02d_%s' % (idx, name), pcm)
        lines.append('/* %s: original SMB SFX, %.3f s */' % (name, len(pcm) / OUT_RATE))
        lines.append('static const int16_t SND_PCM_%d[%d] = {' % (idx, len(pcm)))
        for off in range(0, len(pcm), 20):
            lines.append('    ' + ', '.join(str(x) for x in pcm[off:off + 20]) + (',' if off + 20 < len(pcm) else ''))
        lines.append('};')
        lines.append('')
    n_table = 32
    lines.append('static const SndPcm SND_PCM_TABLE[%d] = {' % n_table)
    for idx, name, raw, pk, kind in clips:
        cnt = len(raw) * (OUT_RATE) // OUT_RATE  # same as len(raw)
        lines.append('    [%d] = { SND_PCM_%d, %d },' % (idx, idx, len(raw)))
    lines.append('};')
    lines.append('#endif /* SFX_PCM_H */')
    OUT_H.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('wrote', OUT_H, OUT_H.stat().st_size, 'bytes')

    # Music loops rendered from the same captures (separate header, optional BGM playback).
    mlines = []
    mlines.append('/* Auto-generated by tools/gen_sfx.py: original SMB music loops (44.1 kHz mono S16 PCM). */')
    mlines.append('#ifndef MUSIC_PCM_H')
    mlines.append('#define MUSIC_PCM_H')
    mlines.append('#include <stdint.h>')
    mlines.append('typedef struct { const int16_t *data; int count; } MusicPcm;')
    mlines.append('')
    mlens = []
    for idx, name, cap, start, frames, loop, preroll in MUSIC_LIST:
        if loop:
            raw = render_loop(cap, frames, start, preroll)
        else:
            raw = render_capture(cap, frames, 0, False, start_frame=start, preroll=preroll)
        pk = max((abs(v) for v in raw), default=0.0)
        gain = (0.50 * 32767.0) / pk if pk > 0 else 1.0
        pcm = [max(-32768, min(32767, int(round(v * gain)))) for v in raw]
        write_wav('music_%d_%s' % (idx, name), pcm)
        mlens.append(len(pcm))
        mlines.append('/* music %d: %s, %.3f s (%s) */' % (idx, name, len(pcm) / OUT_RATE,
                                                          'loop' if loop else 'one-shot'))
        mlines.append('static const int16_t MUSIC_PCM_%d[%d] = {' % (idx, len(pcm)))
        for off in range(0, len(pcm), 20):
            mlines.append('    ' + ', '.join(str(x) for x in pcm[off:off + 20]) + (',' if off + 20 < len(pcm) else ''))
        mlines.append('};')
        mlines.append('')
    mlines.append('static const MusicPcm MUSIC_PCM_TABLE[%d] = {' % len(MUSIC_LIST))
    for idx, name, cap, start, frames, loop, preroll in MUSIC_LIST:
        mlines.append('    [%d] = { MUSIC_PCM_%d, %d },' % (idx, idx, mlens[idx]))
    mlines.append('};')
    mlines.append('#endif /* MUSIC_PCM_H */')
    (ROOT / 'src' / 'music_pcm.h').write_text('\n'.join(mlines) + '\n', encoding='utf-8')
    n_loops = sum(1 for m in MUSIC_LIST if m[5])
    print('  music clips rendered (%d clips: %d loops, %d one-shots) -> src/music_pcm.h' % (
        len(MUSIC_LIST), n_loops, len(MUSIC_LIST) - n_loops))


if __name__ == '__main__':
    main()
