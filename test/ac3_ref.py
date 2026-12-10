#!/usr/bin/env python3
"""Compare src/ac3.c with ffmpeg's AC-3 decoder on streams ffmpeg encodes.

Both decoders fill zero-bit mantissas with random dither, so their outputs
cannot match exactly. Each channel is decoded by ./test_ac3 with dither off
and compared with ffmpeg: the difference must be ffmpeg's dither alone, i.e.
have the same power (within 1.5 dB, "dith+x.x") as the difference between our
own dithered and undithered outputs. Channels without dither (LFE) must match
to better than 90 dB.

For each case: synthesise a test signal (different tones, noise and bursts on
each channel), encode it with ffmpeg's ac3 encoder, decode it with ./test_ac3
and with ffmpeg, and compare channel by channel. Needs ffmpeg and numpy.
Run from test/ after building test_ac3:  python3 ac3_ref.py
"""
import os
import subprocess
import sys
import tempfile

import numpy as np

# (name, ffmpeg layout, channel names in ffmpeg's order, our output index for each)
OUT = {"FL": 0, "FR": 1, "FC": 2, "LFE": 3, "SL": 4, "SR": 5, "BL": 4, "BR": 5}
CASES = [
    ("5.1(side)", ["FL", "FR", "FC", "LFE", "SL", "SR"], 48000, "448k", []),
    ("5.1(side)", ["FL", "FR", "FC", "LFE", "SL", "SR"], 48000, "640k", []),
    ("5.1(side)", ["FL", "FR", "FC", "LFE", "SL", "SR"], 44100, "384k", []),
    ("5.1(side)", ["FL", "FR", "FC", "LFE", "SL", "SR"], 32000, "192k", []),
    ("5.1(side)", ["FL", "FR", "FC", "LFE", "SL", "SR"], 48000, "192k", ["-channel_coupling", "1"]),
    ("5.0(side)", ["FL", "FR", "FC", "SL", "SR"], 48000, "384k", []),
    ("quad(side)", ["FL", "FR", "SL", "SR"], 48000, "320k", []),
    ("3.0", ["FL", "FR", "FC"], 48000, "256k", []),
    ("2.1", ["FL", "FR", "LFE"], 48000, "192k", []),
    ("stereo", ["FL", "FR"], 48000, "192k", []),
    ("stereo", ["FL", "FR"], 48000, "96k", ["-channel_coupling", "1"]),
    ("stereo", ["FL", "FR"], 44100, "128k", []),
    ("stereo", ["FL", "FR"], 48000, "64k", ["-stereo_rematrixing", "1"]),
    ("mono", ["FC"], 48000, "96k", []),
]


def signal(nch, fs, secs=3.0, seed=1):
    rng = np.random.default_rng(seed)
    t = np.arange(int(fs * secs)) / fs
    x = np.zeros((len(t), nch), np.float32)
    for c in range(nch):
        f = 110.0 * (c + 1) * 1.5
        s = 0.25 * np.sin(2 * np.pi * f * t) + 0.08 * np.sin(2 * np.pi * (3000 + 1700 * c) * t)
        s += 0.05 * rng.standard_normal(len(t))
        # bursts (transients) and a sweep on alternate channels
        burst = (np.floor(t * (3 + c)) % 2 == 0) * (np.mod(t * (3 + c), 1) < 0.02)
        s += 0.4 * burst * rng.standard_normal(len(t))
        if c % 2:
            s += 0.1 * np.sin(2 * np.pi * (200 + 4000 * t) * t)
        x[:, c] = s
    return x


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        raise SystemExit(f"failed: {' '.join(cmd)}")
    return r


def main():
    tool = os.path.abspath("test_ac3")
    worst = 1e9
    ok = True
    with tempfile.TemporaryDirectory() as d:
        for layout, names, fs, rate, extra in CASES:
            x = signal(len(names), fs)
            raw = os.path.join(d, "in.f32")
            x.tofile(raw)
            ac3 = os.path.join(d, "x.ac3")
            run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", str(fs), "-ch_layout", layout, "-i", raw,
                 "-c:a", "ac3", "-b:a", rate] + extra + [ac3])
            ref = os.path.join(d, "ref.f32")
            run(["ffmpeg", "-v", "error", "-y", "-drc_scale", "0", "-i", ac3, "-f", "f32le", "-c:a", "pcm_f32le",
                 ref])
            ours = os.path.join(d, "ours.f32")
            r = run([tool, ac3, ours])
            nod = os.path.join(d, "nodither.f32")
            subprocess.run([tool, ac3, nod], env=dict(os.environ, AC3_NODITHER="1"), capture_output=True)
            a = np.fromfile(ours, np.float32).reshape(-1, 6)
            z = np.fromfile(nod, np.float32).reshape(-1, 6)
            b = np.fromfile(ref, np.float32).reshape(-1, len(names))
            n = min(len(a), len(b))
            line = []
            for i, nm in enumerate(names):
                ref_ch = b[:n, i].astype(np.float64)
                o = OUT[nm]
                # Our undithered output against ffmpeg: the only difference should
                # be ffmpeg's dither. Compare its power with our own dither's.
                e_ref = np.mean((z[:n, o] - ref_ch) ** 2)
                e_dith = np.mean((a[:n, o] - z[:n, o]) ** 2)
                sig = np.mean(ref_ch ** 2)
                snr = 10 * np.log10(sig / max(e_ref, 1e-30))
                ratio = 10 * np.log10(max(e_ref, 1e-30) / max(e_dith, 1e-30)) if e_dith > 1e-20 else None
                worst = min(worst, snr if ratio is None else -abs(ratio))
                if ratio is None:
                    line.append(f"{nm} {snr:5.1f} dB")
                    ok &= snr > 90
                else:
                    line.append(f"{nm} dith{ratio:+.1f}")
                    ok &= abs(ratio) < 1.5
            # channels the stream doesn't have must be silent
            used = {OUT[nm] for nm in names}
            silent = all(np.max(np.abs(a[:n, c])) == 0 for c in range(6) if c not in used)
            ok &= silent
            print(f"{layout:11s} {fs:5d} Hz {rate:>5s} {' '.join(extra):24s} vs ffmpeg: {', '.join(line)}"
                  f"{'' if silent else '  (unused channel not silent!)'}   [{r.stderr.strip()}]")
    print("AC-3 REFERENCE COMPARISON " + ("PASSED" if ok else "FAILED"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
