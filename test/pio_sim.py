#!/usr/bin/env python3
"""Cycle-level simulation of the audio clock generator and the 8-line I2S PIO programs.

Runs the instruction words the firmware actually builds (via ./pio_dump):
  * the clock generator (PIO2: SCKI and BCK/LRCK machines started together) is
    run for several frames and its pin waveforms checked: SCKI 256 fs with
    12/13-cycle periods, exactly 4 SCKI per BCK, BCK 50 cycles, LRCK changing
    with BCK falling, 64 BCK per frame
  * the receive/transmit programs then run against that generated BCK/LRCK
    (RP2350 at 153.6 MHz, BCK 3.072 MHz = 64 fs = exactly 50 cycles per bit)
  * 2-cycle GPIO input synchroniser
  * 8 data lines in parallel, I2S framing (LRCK changes one BCK before the MSB;
    the firmware inverts LRCK so the programs see it high during the left slot)
  * start at a random point mid-frame, and a mid-stream glitch (lost BCK edge)

Checks: RX captures every sample of every line exactly, frame-aligned (decoded
with an independent bit-level reference of the raw word layout); TX produces
streams a converter (sampling on BCK rising edges) decodes exactly, with
adequate set-up and hold around each rising edge.

Also the digital input receiver (biphase mark, one bit per unit interval), with
the per-rate settings read from i2s.c: every rate at +-1000 ppm with random
edge jitter and pulse-width distortion, started at a random point; and the
settings the input manager hunts with decoding their neighbours (44.1 -> 48,
88.2 -> 96 kHz).
"""
import bisect
import json
import os
import random
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SYS_HZ = 153.6e6
BCLK_HZ = 3.072e6
SLOTS, BITS = 2, 32
RX_LANES, TX_LANES = 4, 1          # four ADC data lines in, one DAC data line out
RX_CH, TX_CH = SLOTS * RX_LANES, SLOTS * TX_LANES
FRAME_BITS = SLOTS * BITS
RX_WORDS = FRAME_BITS * RX_LANES // 32
TX_WORDS = FRAME_BITS * TX_LANES // 32
SYNC_CYCLES = 2

failures = 0


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("  FAIL:", msg)


class Waveform:
    """4-line I2S source. Bit n occupies [n*T, (n+1)*T); BCK falls at n*T
    (data and LRCK change there) and rises at n*T + T/2 (converters sample there).
    frames[f][lane*2 + slot] is a 32-bit sample."""

    def __init__(self, frames, fs_mode, glitch_at_bit=None, phase0=None):
        self.T = SYS_HZ / BCLK_HZ                     # in sys cycles
        self.frames = frames
        self.bits = []                                # per bit-time: 4-bit line pattern
        for fr in frames:
            for slot in range(SLOTS):
                for b in range(BITS - 1, -1, -1):
                    self.bits.append(sum(((fr[l * 2 + slot] >> b) & 1) << l for l in range(len(fr) // 2)))
        self.fs_mode = fs_mode
        self.glitch = glitch_at_bit
        self.phase0 = random.uniform(0, self.T) if phase0 is None else phase0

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
            assert src == 0 and n == RX_LANES
            self.isr = ((self.isr << n) | self.gpio(-1, cycle)) & 0xFFFFFFFF
            self.in_sample_times.append(cycle - SYNC_CYCLES)
            self.isr_n += n
            if self.isr_n == 32:
                self.rx_fifo.append(self.isr)
                self.isr, self.isr_n = 0, 0
            self.pc = nxt
        elif op == 3:                                 # OUT dest, n
            dst, n = (w >> 5) & 7, w & 0x1F
            assert n == TX_LANES and dst == 0
            if self.osr_n == 32:
                self.osr = self.tx_words.pop(0) if self.tx_words else 0
                self.osr_n = 0
            bit = (self.osr >> (32 - n)) & ((1 << n) - 1)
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


# ---------------------------------------------------------------------------
# Clock generator
# ---------------------------------------------------------------------------
class ClockSM:
    """Executes set / jmp / nop (mov y,y) with optional side-set and delay."""

    def __init__(self, prog, sideset_bits, pins):
        self.prog, self.ss, self.pins = prog, sideset_bits, pins   # pins: dict name -> value
        self.pc, self.x, self.delay = 0, 0, 0

    def step(self):
        if self.delay:
            self.delay -= 1
            return
        w = self.prog[self.pc]
        op = w >> 13
        dl_bits = 5 - self.ss
        self.delay = (w >> 8) & ((1 << dl_bits) - 1)
        if self.ss:
            side = (w >> (13 - self.ss)) & ((1 << self.ss) - 1)
            self.pins["bck"], self.pins["lrck"] = side & 1, (side >> 1) & 1
        nxt = (self.pc + 1) % len(self.prog)
        if op == 0:                                   # JMP
            cond, addr = (w >> 5) & 7, w & 0x1F
            if cond == 0:
                take = True
            elif cond == 2:
                take = self.x != 0
                self.x = (self.x - 1) & 0xFFFFFFFF
            else:
                raise ValueError(f"jmp cond {cond}")
            self.pc = addr if take else nxt
        elif op == 7:                                 # SET
            dst, val = (w >> 5) & 7, w & 0x1F
            if dst == 0:
                self.pins["scki"] = val & 1
            elif dst == 1:
                self.x = val
            else:
                raise ValueError(f"set dest {dst}")
            self.pc = nxt
        elif op == 5:                                 # MOV (nop = mov y, y)
            self.pc = nxt
        else:
            raise ValueError(f"opcode {op}")


def edges(sig, rising=True):
    return [i for i in range(1, len(sig)) if sig[i] != sig[i - 1] and sig[i] == (1 if rising else 0)]


def test_clock(dump):
    """Returns the cycle of the first LRCK falling edge (start of a left channel)."""
    pins = {"scki": 0, "bck": 0, "lrck": 0}
    a = ClockSM(dump["scki"], 0, pins)
    b = ClockSM(dump["bck"], 2, pins)
    n = 5 * FRAME_BITS * 50
    scki, bck, lrck = [], [], []
    for _ in range(n):                                # both machines enabled in the same cycle
        a.step()
        b.step()
        scki.append(pins["scki"]); bck.append(pins["bck"]); lrck.append(pins["lrck"])
    check(dump["rate"] == 48000 and dump["sys_hz"] == 153600000, "clock: expected 48 kHz from 153.6 MHz")
    ns = 1e9 / SYS_HZ
    # SCKI: 12/13-cycle periods, 6/7-cycle half periods (>= 8 ns, duty 40-60 %).
    sr, sf = edges(scki), edges(scki, False)
    periods = [sr[i + 1] - sr[i] for i in range(len(sr) - 1)]
    check(set(periods) == {12, 13}, f"clock: SCKI periods {sorted(set(periods))}")
    check(all(periods[i] != periods[i + 1] for i in range(len(periods) - 1)), "clock: SCKI periods do not alternate")
    avg = (sr[-1] - sr[0]) / (len(sr) - 1)
    check(abs(SYS_HZ / avg - 256 * 48000) < 1e-6, f"clock: SCKI {SYS_HZ / avg / 1e6:.6f} MHz, want 12.288")
    highs = [min(f for f in sf if f > r) - r for r in sr[:-1]]
    duty = [h / p for h, p in zip(highs, periods)]
    check(min(highs) * ns >= 8 and min(p - h for h, p in zip(highs, periods)) * ns >= 8, "clock: SCKI pulse < 8 ns")
    check(0.4 <= min(duty) and max(duty) <= 0.6, f"clock: SCKI duty {min(duty):.2f}-{max(duty):.2f}")
    # BCK: exactly 50 cycles, 25 high; exactly 4 SCKI rising edges per BCK, same phase every bit.
    br, bf = edges(bck), edges(bck, False)
    check({br[i + 1] - br[i] for i in range(len(br) - 1)} == {50}, "clock: BCK period not 50 cycles")
    check({min(f for f in bf if f > r) - r for r in br[:-1]} == {25}, "clock: BCK duty not 50 %")
    per_bck = {sum(1 for s in sr if br[i] <= s < br[i + 1]) for i in range(len(br) - 1)}
    phase = {min(s for s in sr if s >= r) - r for r in br[:-1]}
    check(per_bck == {4}, f"clock: SCKI edges per BCK {per_bck}")
    check(len(phase) == 1, f"clock: SCKI/BCK phase varies {phase}")
    # LRCK: changes only together with a BCK falling edge, every 32 bits.
    lc = [i for i in range(1, n) if lrck[i] != lrck[i - 1]]
    check(all(c in bf for c in lc), "clock: LRCK changes away from a BCK falling edge")
    check({lc[i + 1] - lc[i] for i in range(len(lc) - 1)} == {32 * 50}, "clock: LRCK half-frame not 32 bits")
    lf = [c for c in lc if lrck[c] == 0]
    print(f"clock generator: SCKI 12.288 MHz (12/13-cycle periods, pulses >= {min(highs) * ns:.0f} ns, "
          f"duty {min(duty) * 100:.0f}-{max(duty) * 100:.0f} %), 4 SCKI per BCK at a fixed phase, "
          f"BCK 3.072 MHz 50 %, LRCK 48 kHz on BCK falling edges")
    return lf[0], bck, lrck


def rand_frames(n, ch):
    return [[random.getrandbits(24) << 8 for _ in range(ch)] for _ in range(n)]


def ref_pack_tx(fr):
    """Transmit words for one frame: left sample, then right (one line, MSB first)."""
    return [fr[0], fr[1]]


def ref_unpack_rx(raw):
    """Samples from the receive words, from the documented layout (independent of
    the C code): 8 bit-times per word, one per nibble, first in the top nibble."""
    fr = [0] * RX_CH
    for t in range(FRAME_BITS):
        slot, bit = t // 32, 31 - t % 32
        nib = (raw[t // 8] >> (28 - 4 * (t % 8))) & 0xF
        for l in range(RX_LANES):
            fr[l * 2 + slot] |= ((nib >> l) & 1) << bit
    return fr


def run(sm, frames):
    cycles = int(len(frames) * FRAME_BITS * sm.wave.T) + 100
    for c in range(cycles):
        sm.step(c)


def test_rx(dump, fs_mode, phase0, glitch=False):
    frames = rand_frames(12, RX_CH)
    glitch_bit = 5 * FRAME_BITS + 77 if glitch else None
    wave = Waveform(frames, fs_mode, glitch_bit, phase0)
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
    got_frames = [ref_unpack_rx(got[i:i + RX_WORDS]) for i in range(0, len(got) - RX_WORDS + 1, RX_WORDS)]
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


def test_tx(dump, fs_mode, phase0):
    frames = rand_frames(10, TX_CH)
    wave = Waveform([[0] * RX_CH for _ in range(len(frames) + 2)], fs_mode, None, phase0)
    words = [w for fr in frames for w in ref_pack_tx(fr)]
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
                fr = [0] * TX_CH
                for t, pat in enumerate(bits):
                    for l in range(TX_LANES):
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



# ---------------------------------------------------------------------------
# Digital input receiver (biphase mark)
# ---------------------------------------------------------------------------
SP_WRAP_BOTTOM, SP_WRAP_TOP = 11, 0          # i2s.c: sm_config_set_wrap(off, off + 11)


def sp_settings():
    """Per-rate (P, clock divider) from i2s.c, so the simulation runs what the firmware sets."""
    src = open(os.path.join(HERE, "..", "src", "i2s.c")).read()
    hz = [int(v) for v in re.search(r"sp_rate_hz\[SP_RATES\] = \{([^}]*)\}", src).group(1).split(",")]
    p = [int(v) for v in re.search(r"sp_p\[SP_RATES\] = \{([^}]*)\}", src).group(1).split(",")]
    d = [int(v) for v in re.search(r"sp_div256\[SP_RATES\] = \{([^}]*)\}", src).group(1).split(",")]
    return {f: (pp, dd / 256.0) for f, pp, dd in zip(hz, p, d)}


def sp_subframe(pre, data28, last):
    pat = {"B": "11101000", "M": "11100010", "W": "11100100"}[pre]
    ui = [int(c) ^ last for c in pat]             # the preamble starts with a transition
    lvl = ui[-1]
    for b in data28:
        lvl ^= 1
        ui.append(lvl)
        if b:
            lvl ^= 1
        ui.append(lvl)
    return ui


def sp_stream(nframes):
    ui, last = [], 0
    for f in range(nframes):
        for ch in range(2):
            pre = "W" if ch else ("B" if f % 192 == 0 else "M")
            a = random.getrandbits(24)
            d = [(a >> i) & 1 for i in range(24)] + [0, 0, random.getrandbits(1)]
            d.append(sum(d) & 1)
            s = sp_subframe(pre, d, last)
            last = s[-1]
            ui += s
    return ui


def sp_run(prog, ui, fs, p, div, jitter, pwd, start):
    """Bits the receiver pushes for the line levels ui[] at rate fs. Each edge
    moves by up to +-jitter UI; rising edges arrive pwd UI late."""
    T = 1.0 / (128 * fs)
    n = len(ui)
    tb = [0.0]
    for i in range(1, n + 1):
        e = (i + random.uniform(-jitter, jitter)) * T
        if i < n and ui[i] == 1:
            e += pwd * T
        tb.append(e)

    def level(t):
        i = bisect.bisect_right(tb, t) - 1
        return ui[min(max(i, 0), n - 1)]

    pc, y, x, osr, bits, delay = 0, 0, p - 1, p, [], 0
    c, total = start, int(n * T * SYS_HZ / div)
    while c < total:
        vis = level((int(c * div) - SYNC_CYCLES) / SYS_HZ)
        if delay:
            delay -= 1
            c += 1
            continue
        w = prog[pc]
        op, d = w >> 13, (w >> 8) & 31
        nxt = SP_WRAP_TOP if pc == SP_WRAP_BOTTOM else (pc + 1) % len(prog)
        if op == 0:                                   # JMP
            cond, addr = (w >> 5) & 7, w & 31
            if cond == 0:
                take = True
            elif cond == 4:                           # y--
                take = y != 0
                y = (y - 1) & 0xFFFFFFFF
            elif cond == 6:                           # pin
                take = vis == 1
            else:
                raise ValueError(f"jmp cond {cond}")
            pc = addr if take else nxt
        elif op == 2:                                 # IN osr / null, 1
            src = (w >> 5) & 7
            assert src in (7, 3) and (w & 31) == 1, w
            bits.append(osr & 1 if src == 7 else 0)
            pc = nxt
        elif op == 5:                                 # MOV y, osr / x
            assert (w >> 5) & 7 == 2, w
            y = osr if (w & 7) == 7 else x
            pc = nxt
        else:
            raise ValueError(f"opcode {op}")
        delay = d
        c += 1
    return bits


def sp_ok(ui, bits):
    """The pushed bits are ui[] exactly, from some point on (after settling)."""
    probe = bits[100:400]
    for off in range(0, 700):
        if ui[off:off + len(probe)] == probe:
            o = off - 100
            return all(bits[i] == ui[o + i] for i in range(100, len(bits)) if 0 <= o + i < len(ui))
    return False


def test_spdif(dump):
    prog = dump["spdif"]
    st = sp_settings()
    ui = sp_stream(24)
    worst = []
    for fs, (p, div) in sorted(st.items()):
        fast = fs > 48000
        jit, pwd = (0.06, 0.1) if fast else (0.15, 0.3)
        for ppm in (-1000, 1000):
            # Random edge jitter, then pulse-width distortion either way (each alone:
            # together their worst cases add).
            for j, w in ((jit, 0.0), (0.0, pwd), (0.0, -pwd)):
                bits = sp_run(prog, ui, fs * (1 + ppm * 1e-6), p, div, j, w, random.randint(0, 500))
                check(sp_ok(ui, bits), f"spdif rx {fs} Hz {ppm:+d} ppm, jitter {j} UI, width {w:+} UI")
        worst.append(f"{fs // 1000 if fs % 1000 == 0 else fs / 1000} kHz +-{jit}/{pwd}")
    for set_fs, sig_fs in ((44100, 48000), (88200, 96000)):
        p, div = st[set_fs]
        bits = sp_run(prog, ui, sig_fs, p, div, 0.05, 0.0, random.randint(0, 500))
        check(sp_ok(ui, bits), f"spdif rx: the {set_fs} Hz setting does not decode {sig_fs} Hz")
    print("S/PDIF receiver: exact at every rate, +-1000 ppm, with jitter / width distortion (UI): " + ", ".join(worst) +
          "; 44.1 setting decodes 48 kHz, 88.2 decodes 96 kHz")


def main():
    random.seed(1234)
    dump_exe = os.path.join(HERE, "pio_dump")
    dump = json.loads(subprocess.run([dump_exe], capture_output=True, text=True, check=True).stdout)
    assert dump["rx_lanes"] == RX_LANES and dump["tx_lanes"] == TX_LANES
    lrck_fall, bck, lrck = test_clock(dump)
    # The model waveform with the generator's timing: LRCK falls one bit before
    # the left MSB (bit 63 of the previous frame), BCK falls at the start of each bit.
    # (Only its position within a frame matters.)
    phase0 = (lrck_fall - (FRAME_BITS - 1) * 50) % (FRAME_BITS * 50)
    ref = Waveform([[0] * RX_CH], "lrck", None, phase0)
    span = range(lrck_fall, len(bck))
    check(all(ref.bclk(t) == bck[t] for t in span), "clock: generated BCK differs from the model")
    check(all(1 - ref.fs(t) == lrck[t] for t in span), "clock: generated LRCK differs from the model")
    for mode in ("lrck",):
        margins = [test_rx(dump, mode, phase0) for _ in range(5)]
        test_rx(dump, mode, phase0, glitch=True)
        th = [test_tx(dump, mode, phase0) for _ in range(5)]
        print(f"I2S 64fs, 4 lines in / 1 out: rx exact x5 (min sample margin {min(margins):.1f} ns), "
              f"rx recovers after lost BCK edge, tx exact x5 "
              f"(min set-up {min(t[0] for t in th):.1f} ns, hold {min(t[1] for t in th):.1f} ns)")
    test_spdif(dump)
    print("\nALL PIO SIMULATION TESTS PASSED" if not failures else f"\n{failures} FAILURE(S)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
