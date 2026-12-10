#!/usr/bin/env python3
"""Cycle-level simulation of the 8-line I2S slave PIO programs.

Runs the instruction words the firmware actually builds (via ./pio_dump) against
synthetic BCK/LRCK/data waveforms:
  * RP2350 at 150 MHz, BCK 3.072 MHz = 64 fs (48.8 cycles per bit, non-integer)
  * 2-cycle GPIO input synchroniser
  * 8 data lines in parallel, I2S framing (LRCK changes one BCK before the MSB;
    the firmware inverts LRCK so the programs see it high during the left slot)
  * start at a random point mid-frame, and a mid-stream glitch (lost BCK edge)

Checks: RX captures every sample of every line exactly, frame-aligned (decoded
with an independent bit-level reference of the raw word layout); TX produces
streams a converter (sampling on BCK rising edges) decodes exactly, with
adequate set-up and hold around each rising edge.
"""
import json
import os
import random
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SYS_HZ = 150e6
BCLK_HZ = 3.072e6
SLOTS, BITS, LANES = 2, 32, 8
CH = SLOTS * LANES
FRAME_BITS = SLOTS * BITS
WORDS = FRAME_BITS * LANES // 32
SYNC_CYCLES = 2

failures = 0


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("  FAIL:", msg)


class Waveform:
    """8-line I2S source. Bit n occupies [n*T, (n+1)*T); BCK falls at n*T
    (data and LRCK change there) and rises at n*T + T/2 (converters sample there).
    frames[f][lane*2 + slot] is a 32-bit sample."""

    def __init__(self, frames, fs_mode, glitch_at_bit=None):
        self.T = SYS_HZ / BCLK_HZ                     # in sys cycles
        self.frames = frames
        self.bits = []                                # per bit-time: 8-bit line pattern
        for fr in frames:
            for slot in range(SLOTS):
                for b in range(BITS - 1, -1, -1):
                    self.bits.append(sum(((fr[l * 2 + slot] >> b) & 1) << l for l in range(LANES)))
        self.fs_mode = fs_mode
        self.glitch = glitch_at_bit
        self.phase0 = random.uniform(0, self.T)

    def _bit_index(self, t):
        n = (t - self.phase0) / self.T
        return int(n // 1), n - int(n // 1)

    def bclk(self, t):
        n, frac = self._bit_index(t)
        if self.glitch is not None and n == self.glitch:
            return 0                                  # one missing BCLK pulse
        return 1 if frac >= 0.5 else 0

    def data_bit(self, n):
        if self.glitch is not None and n > self.glitch:
            n -= 1                                    # stream slips by one bit after a lost edge
        return self.bits[n] if 0 <= n < len(self.bits) else 0

    def din(self, t):
        n, _ = self._bit_index(t)
        return self.data_bit(n)

    def fs(self, t):
        n, _ = self._bit_index(t)
        if self.glitch is not None and n > self.glitch:
            n -= 1
        pos = (n + 1) % FRAME_BITS                    # LRCK leads the left MSB by one bit
        return 1 if pos < FRAME_BITS // 2 else 0      # (inverted) LRCK: high = left

    def rise_time(self, n):
        return self.phase0 + n * self.T + self.T / 2


def decode(word):
    op = word >> 13
    return op, word


class SM:
    def __init__(self, prog, loop, bclk_pin, fs_pin, wave, tx_words=None):
        self.prog, self.wave = prog, wave
        self.bclk_pin, self.fs_pin = bclk_pin, fs_pin
        self.pc, self.x, self.y = 0, 0, loop
        self.isr, self.isr_n = 0, 0
        self.osr, self.osr_n = 0, 32                  # empty
        self.rx_fifo = []
        self.tx_words = list(tx_words or [])
        self.out_events = []                          # (cycle, bit)
        self.out_pin = 0
        self.in_sample_times = []                     # when IN actually sampled the pad

    def gpio(self, pin, cycle):
        t = cycle - SYNC_CYCLES                       # input synchroniser delay
        if pin == self.bclk_pin:
            return self.wave.bclk(t)
        if pin == self.fs_pin:
            return self.wave.fs(t)
        return self.wave.din(t)                       # data pin

    def step(self, cycle):
        w = self.prog[self.pc]
        op = w >> 13
        nxt = (self.pc + 1) % len(self.prog)
        if op == 0:                                   # JMP
            cond, addr = (w >> 5) & 7, w & 0x1F
            take = False
            if cond == 0:
                take = True
            elif cond == 2:
                take = self.x != 0
                self.x = (self.x - 1) & 0xFFFFFFFF
            elif cond == 6:
                take = self.gpio(self.fs_pin, cycle) == 1
            else:
                raise ValueError(f"jmp cond {cond}")
            self.pc = addr if take else nxt
        elif op == 1:                                 # WAIT
            pol, src, idx = (w >> 7) & 1, (w >> 5) & 3, w & 0x1F
            assert src == 0, "only wait gpio expected"
            if self.gpio(idx, cycle) == pol:
                self.pc = nxt
        elif op == 2:                                 # IN pins, n
            src, n = (w >> 5) & 7, w & 0x1F
            assert src == 0 and n == LANES
            self.isr = ((self.isr << n) | self.gpio(-1, cycle)) & 0xFFFFFFFF
            self.in_sample_times.append(cycle - SYNC_CYCLES)
            self.isr_n += n
            if self.isr_n == 32:
                self.rx_fifo.append(self.isr)
                self.isr, self.isr_n = 0, 0
            self.pc = nxt
        elif op == 3:                                 # OUT dest, n
            dst, n = (w >> 5) & 7, w & 0x1F
            assert n == LANES and dst == 0
            if self.osr_n == 32:
                self.osr = self.tx_words.pop(0) if self.tx_words else 0
                self.osr_n = 0
            bit = (self.osr >> (32 - n)) & 0xFF
            self.osr = (self.osr << n) & 0xFFFFFFFF
            self.osr_n += n
            self.out_pin = bit
            self.out_events.append((cycle, bit))
            self.pc = nxt
        elif op == 5:                                 # MOV x, y
            dst, src = (w >> 5) & 7, w & 7
            assert dst == 1 and src == 2
            self.x = self.y
            self.pc = nxt
        else:
            raise ValueError(f"opcode {op}")


def rand_frames(n):
    return [[random.getrandbits(24) << 8 for _ in range(CH)] for _ in range(n)]


def ref_pack(fr):
    """Raw words for one frame, from the documented layout (independent of the C code)."""
    raw = [0] * WORDS
    for t in range(FRAME_BITS):
        slot, bit = t // 32, 31 - t % 32
        byte = sum(((fr[l * 2 + slot] >> bit) & 1) << l for l in range(LANES))
        raw[t // 4] |= byte << (24 - 8 * (t % 4))
    return raw


def ref_unpack(raw):
    fr = [0] * CH
    for t in range(FRAME_BITS):
        slot, bit = t // 32, 31 - t % 32
        byte = (raw[t // 4] >> (24 - 8 * (t % 4))) & 0xFF
        for l in range(LANES):
            fr[l * 2 + slot] |= ((byte >> l) & 1) << bit
    return fr


def run(sm, frames):
    cycles = int(len(frames) * FRAME_BITS * sm.wave.T) + 100
    for c in range(cycles):
        sm.step(c)


def test_rx(dump, fs_mode, glitch=False):
    frames = rand_frames(12)
    glitch_bit = 5 * FRAME_BITS + 77 if glitch else None
    wave = Waveform(frames, fs_mode, glitch_bit)
    sm = SM(dump["rx"], dump["loop"], dump["bclk"], dump["fs"], wave)
    # Start the SM at a random point in frame 0 (as when enabled mid-stream).
    start = int(random.uniform(0, FRAME_BITS) * wave.T)
    for c in range(start, int(len(frames) * FRAME_BITS * wave.T) + 100):
        sm.step(c)
    got = sm.rx_fifo
    # Sampling margin: distance from each sample instant to the nearest data transition.
    T = wave.T
    margin = min(min(((ts - wave.phase0) % T), T - ((ts - wave.phase0) % T)) for ts in sm.in_sample_times)
    margin_ns = margin / SYS_HZ * 1e9
    if not glitch:
        check(margin_ns >= 10.0, f"rx {fs_mode}: sampling only {margin_ns:.1f} ns from a data transition")
    # Captured frames must be whole frames of the source, in order.
    got_frames = [ref_unpack(got[i:i + WORDS]) for i in range(0, len(got) - WORDS + 1, WORDS)]
    if glitch:
        # After the glitch the source slips one bit; require the last 4 frames to be exact.
        tail = got_frames[-4:]
        src = [frames[i] for i in range(len(frames))]
        matched = sum(1 for f in tail if f in src)
        check(matched == len(tail), f"rx {fs_mode} after glitch: only {matched}/{len(tail)} trailing frames exact")
        return margin_ns
    check(len(got_frames) >= len(frames) - 2, f"rx {fs_mode}: only {len(got_frames)} frames captured")
    first = frames.index(got_frames[0]) if got_frames and got_frames[0] in frames else -1
    check(first >= 0, f"rx {fs_mode}: first captured frame not aligned to a source frame")
    if first >= 0:
        ok = all(got_frames[i] == frames[first + i] for i in range(len(got_frames)) if first + i < len(frames))
        check(ok, f"rx {fs_mode}: captured data differs from source")
    return margin_ns


def test_tx(dump, fs_mode):
    frames = rand_frames(10)
    wave = Waveform([[0] * CH for _ in range(len(frames) + 2)], fs_mode)
    words = [w for fr in frames for w in ref_pack(fr)]
    sm = SM(dump["tx"], dump["loop"], dump["bclk"], dump["fs"], wave, tx_words=words)
    start = int(random.uniform(0, FRAME_BITS) * wave.T)
    end = int((len(frames) + 2) * FRAME_BITS * wave.T)
    for c in range(start, end):
        sm.step(c)
    # Reconstruct what a converter sees: sample the output pin at each BCLK rising edge.
    # Every 'out' counts as a potential transition (conservative).
    ev = sm.out_events
    launches = [c + 1 for c, _ in ev]                  # pad output one cycle after 'out'
    min_setup = min_hold = 1e9
    samples = []
    j = 0
    pin = 0
    n_bits = int((end - wave.phase0) / wave.T) - 1
    for n in range(n_bits):
        tr = wave.rise_time(n)
        while j < len(ev) and launches[j] <= tr:
            pin = ev[j][1]
            j += 1
        if 0 < j < len(ev):                            # only edges with a launch on both sides
            min_setup = min(min_setup, tr - launches[j - 1])
            min_hold = min(min_hold, launches[j] - tr)
        samples.append(pin)
    # Find frames: FS sampled high at rising edge n -> slot 0 MSB at n+1.
    decoded = []
    for n in range(n_bits - FRAME_BITS - 1):
        if wave.fs(wave.rise_time(n)) and not wave.fs(wave.rise_time(n - 1)):
            bits = samples[n + 1:n + 1 + FRAME_BITS]
            if len(bits) == FRAME_BITS:
                fr = [0] * CH
                for t, pat in enumerate(bits):
                    for l in range(LANES):
                        fr[l * 2 + t // 32] |= ((pat >> l) & 1) << (31 - t % 32)
                decoded.append(fr)
    nonzero = [f for f in decoded if any(f)]
    check(len(nonzero) >= len(frames) - 1, f"tx {fs_mode}: only {len(nonzero)} frames decoded")
    check(nonzero == frames[:len(nonzero)], f"tx {fs_mode}: decoded data differs")
    setup_ns = min_setup / SYS_HZ * 1e9
    hold_ns = min_hold / SYS_HZ * 1e9
    check(setup_ns >= 100.0, f"tx {fs_mode}: set-up time only {setup_ns:.1f} ns before BCLK rise")
    check(hold_ns >= 100.0, f"tx {fs_mode}: hold time only {hold_ns:.1f} ns after BCLK rise")
    return setup_ns, hold_ns


def main():
    random.seed(1234)
    dump_exe = os.path.join(HERE, "pio_dump")
    dump = json.loads(subprocess.run([dump_exe], capture_output=True, text=True, check=True).stdout)
    assert dump["lanes"] == LANES
    for mode in ("lrck",):
        margins = [test_rx(dump, mode) for _ in range(5)]
        test_rx(dump, mode, glitch=True)
        th = [test_tx(dump, mode) for _ in range(5)]
        print(f"I2S 64fs, 8 lines: rx exact x5 (min sample margin {min(margins):.1f} ns), "
              f"rx recovers after lost BCK edge, tx exact x5 "
              f"(min set-up {min(t[0] for t in th):.1f} ns, hold {min(t[1] for t in th):.1f} ns)")
    print("\nALL PIO SIMULATION TESTS PASSED" if not failures else f"\n{failures} FAILURE(S)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
