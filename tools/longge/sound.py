#!/usr/bin/env python3
# Longge SC: the boot and the auto sleep sounds (played with the boot logo animation).
#
# Guqin harmonics follow the ink dragon while it swims in (rising at boot, falling before the
# sleep), the last note rings on, then a stone chime (boot) or a low gong (sleep) once the dragon
# stops and the red line is drawn. Times are those of the animation (see boot_logo_anim).
#
# Writes res/longge-boot.snd and res/longge-sleep.snd: signed 8-bit mono samples at 13379 Hz
# (DirectSound A, timer 0 reload 65536-1254), followed by 2048 zero bytes (LSND_PAD). Needs numpy.
#
#   tools/longge/sound.py [--wav]      (--wav also writes .wav previews next to them)
import sys, wave
import numpy as np

SR = 44100
RATE = 13379
SWIM, LINE0, VER = 1.5, 1.633, 1.93      # dragon stops, red line starts, version shows
BOOT_END = 2.85                          # the boot logo waits for the sound to end
SLEEP_OFF = 3.43                         # screen off after the auto sleep animation

NOTE = {n: i for i, n in enumerate(['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'])}
def hz(s):
    return 440 * 2 ** ((NOTE[s[:-1]] + 12 * (int(s[-1]) - 4) - 9) / 12)

def bell(f, dur, vol, dec, ratios, amps):
    t = np.arange(int(dur * SR)) / SR
    o = np.zeros(len(t))
    for r, a in zip(ratios, amps):
        o += a * np.sin(2 * np.pi * f * r * t) * np.exp(-t / (dec / r ** 0.5))
    return o * vol * np.minimum(1, t / 0.002)

def qin(f, dur, vol, dec):        # guqin harmonic (泛音): nearly pure
    return bell(f, dur, vol, dec, (1, 2, 3), (1, .15, .05))
def qing(f, dur, vol, dec):       # stone chime (磬)
    return bell(f, dur, vol, dec, (1, 2.0, 2.76, 4.1), (1, .35, .3, .12))
def gong(f, dur, vol):            # low gong, two close tones beat slowly
    g = bell(f, dur, vol, 2.4, (1, 1.47, 2.0, 2.73, 3.9), (1, .6, .5, .3, .2))
    return g + bell(f * 1.008, dur, vol * 0.5, 2.2, (1, 2.0), (1, .4))

def mix(total, parts):
    out = np.zeros(int(total * SR) + SR)
    for at, x in parts:
        i = int(at * SR)
        out[i:i + len(x)] += x[:len(out) - i]
    return out[:int(total * SR)]

def fade(x, a, b):                # fades to silence between a and b seconds
    t = np.arange(len(x)) / SR
    return x * np.clip((b - t) / (b - a), 0, 1)

def times(n, last=1.32):          # front loaded like the swim (it slows down to a stop)
    return [last * (1 - (1 - i / (n - 1)) ** 1.6) for i in range(n)]

def phrase(notes, vol, total, last_len, last_dec):
    P = []
    for t, nm in zip(times(len(notes)), notes):
        end = nm == notes[-1]
        P.append((t, qin(hz(nm), last_len if end else 1.1, vol, last_dec if end else 0.7)))
    return mix(total, P)

def boot():
    x = phrase(['C5', 'D5', 'G5', 'C6', 'D6', 'G6'], 0.5, BOOT_END, 2.0, 1.4)
    x += mix(BOOT_END, [(LINE0, qing(hz('G5'), 1.2, 0.9, 1.1)), (LINE0 + 0.08, qing(hz('C6'), 1.0, 0.5, 0.9)),
                        (VER, qing(hz('G6'), 0.6, 0.3, 0.5))])
    return fade(x, BOOT_END - 0.45, BOOT_END)

def sleep():
    x = phrase(['G6', 'D6', 'C6', 'G5', 'D5', 'C5'], 0.85, SLEEP_OFF, 2.2, 1.6)
    x += mix(SLEEP_OFF, [(LINE0 - 0.05, gong(hz('C3'), 2.2, 1.2))])
    return fade(x, SLEEP_OFF - 1.0, SLEEP_OFF)

def to_s8(x):
    x = x / np.abs(x).max() * 0.9
    k = int(SR / RATE)
    c = np.convolve(x, np.ones(k) / k, 'same')            # (a little anti-aliasing)
    idx = (np.arange(int(len(x) * RATE / SR)) * SR / RATE).astype(int)
    return np.clip(np.round(c[idx] * 127), -128, 127).astype(np.int8)

def write_wav(s8, path):
    n = int(len(s8) * 44100 / RATE)
    y = s8.astype(float)[(np.arange(n) * RATE / 44100).astype(int)] / 128
    with wave.open(path, 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(44100)
        w.writeframes((y * 30000).astype('<i2').tobytes())

if __name__ == '__main__':
    for name, fn in (('boot', boot), ('sleep', sleep)):
        s8 = to_s8(fn())
        path = 'res/longge-%s.snd' % name
        open(path, "wb").write(s8.tobytes() + bytes(2048))   # (LSND_PAD in main.c)
        if '--wav' in sys.argv:
            write_wav(s8, path[:-4] + '.wav')
        print('%s: %d bytes, %.2f s' % (path, len(s8) + 2048, len(s8) / RATE))
