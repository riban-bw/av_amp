#!/usr/bin/env python3
"""Generate the Pico Mixer hardware document (wiring diagrams + BOM).

Writes docs/hardware/index.html (self-contained page with inline SVG) and
docs/hardware/bom.csv from the data in this file, so drawings, pinout tables
and the BOM never disagree.  Run:  python3 tools/make_hardware_doc.py
"""
import csv
import html
import io
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "docs", "hardware")

# ---------------------------------------------------------------------------
# Data
# ---------------------------------------------------------------------------
# 74LVC245A channel -> (A input pin, B output pin), DIR (pin 1) high = A to B
BUF_PINS = [(2, 18), (3, 17), (4, 16), (5, 15), (6, 14), (7, 13), (8, 12), (9, 11)]

ADC_DATA = [  # pin, module pin, main-board connection
    (1, "3.3V", "3V3_A"),
    (2, "GND", "GND"),
    (3, "SCK", "SCKI from U2 Bn through RN1/RN2 (47 Ω)"),
    (4, "LRC", "ADC 1: LRCK out → U5 A1.  ADC 2–8: LRCK from U5 through RN7"),
    (5, "OUT", "Pico GP(3+n): ADC 1 → GP4 … ADC 8 → GP11"),
    (6, "BCK", "ADC 1: BCK out → U3 A1.  ADC 2–8: BCK from U3 through RN3/RN4"),
]
ADC_CFG = [
    (1, "PMT (FMT)", "GND: I²S format"),
    (2, "MD1", "ADC 1: JP2 centre (fit 2–3 = GND).  ADC 2–8: GND"),
    (3, "MD0", "ADC 1: JP1 centre (fit 1–2 = 3V3_A).  ADC 2–8: GND"),
    (4, "GND", "GND"),
    (5, "3.3V", "3V3_A"),
    (6, "5V", "+5V (analogue supply)"),
]
DAC_DATA = [
    (1, "SCK", "GND: no system clock, PLL runs from BCK"),
    (2, "BCK", "BCK from U4 Bn through RN5/RN6"),
    (3, "DIN", "Pico GP(11+n) through RN11/RN12: DAC 1 ← GP12 … DAC 8 ← GP19"),
    (4, "LCK", "LRCK from U6 Bn through RN9/RN10"),
    (5, "GND", "GND"),
    (6, "VIN", "+5V"),
]
DAC_CFG = [
    (1, "A3V3", "not connected (module's own regulator output)"),
    (2, "AGND", "GND"),
    (3, "FMT", "GND: I²S format"),
    (4, "XSMT", "XSMT net: Pico GP21, R1 10 kΩ to GND (low = soft mute)"),
    (5, "DEMP", "GND: de-emphasis off"),
    (6, "FLT", "GND: normal-latency filter"),
]
AUDIO = [
    (1, "L", "tip of the left RCA socket (white)"),
    (2, "G", "sleeve of both RCA sockets"),
    (3, "R", "tip of the right RCA socket (red)"),
]
MISC = [  # connector, pin, signal, connection
    ("J33 power in", 1, "+24V", "DC jack centre pin (screw terminal, 18 AWG)"),
    ("J33 power in", 2, "GND", "DC jack sleeve"),
    ("J38 amp power", 1, "+24V", "amplifier A2 power terminal +"),
    ("J38 amp power", 2, "GND", "amplifier A2 power terminal −"),
    ("J39 amp output", 1, "L+", "A2 left +  → K1 pole 1 → J40.1"),
    ("J39 amp output", 2, "L−", "A2 left −  → J40.2 (never to GND)"),
    ("J39 amp output", 3, "R+", "A2 right + → K1 pole 2 → J40.3"),
    ("J39 amp output", 4, "R−", "A2 right − → J40.4 (never to GND)"),
    ("J40 speakers", 1, "L+", "left speaker binding post, red"),
    ("J40 speakers", 2, "L−", "left speaker binding post, black"),
    ("J40 speakers", 3, "R+", "right speaker binding post, red"),
    ("J40 speakers", 4, "R−", "right speaker binding post, black"),
    ("J34 IR", 1, "OUT", "Pico GP20 (TSOP38238 pin 1)"),
    ("J34 IR", 2, "GND", "TSOP38238 pin 2"),
    ("J34 IR", 3, "VS", "3V3_IR: Pico 3V3 through R2 100 Ω, C12 4.7 µF to GND"),
    ("JP1 / JP2", 1, "3V3_A", "high"),
    ("JP1 / JP2", 2, "MD0 / MD1", "to J9 pin 3 / pin 2 (ADC 1 only)"),
    ("JP1 / JP2", 3, "GND", "low"),
]

PANEL = [  # J37 pin, module pin, main-board connection
    (1, "GND", "GND"),
    (2, "VCC", "3V3_A (display logic and backlight)"),
    (3, "SCL", "Pico GP26 (SPI1 SCK) through R9 33 Ω"),
    (4, "SDA", "Pico GP27 (SPI1 TX) through R10 33 Ω"),
    (5, "RES", "R3 10 kΩ to 3V3_A, C13 1 µF to GND (power-on reset)"),
    (6, "DC", "Pico GP22"),
    (7, "CS", "GND (always selected)"),
    (8, "BLK", "Q1 collector: PNP high-side switch from 3V3_A, PWM from Pico GP21 via R11 1 kΩ; R13 1 kΩ to GND"),
    (9, "A", "Pico GP0, R4 10 kΩ to 3V3_A, C14 10 nF to GND"),
    (10, "B", "Pico GP1, R5 10 kΩ to 3V3_A, C15 10 nF to GND"),
    (11, "PUSH", "Encoder push (select): R6 10 kΩ to the KEYS node (Pico GP28)"),
    (12, "KO", "Back key: R7 33 kΩ to the KEYS node (Pico GP28)"),
]

BOM = [  # group, ref, qty, description, example part, notes
    ("Modules", "A1", 1, "Raspberry Pi Pico 2 W, or Pico 2 without wireless", "Raspberry Pi Pico 2 W / Pico 2", "Plugs into two 1×20 sockets on the main board. A plain Pico 2 needs the pico2 firmware build and has no WiFi, Bluetooth or web page"),
    ("Modules", "M1–M8", 8, "PCM1808 stereo ADC module", "PCM1808 breakout (6-pin data, 6-pin config, 3-pin audio)", "M1 is the clock master"),
    ("Modules", "M9–M16", 8, "PCM5102A stereo DAC module", "PCM5102A breakout (6-pin data, 6-pin config, 3-pin audio)", "Clear any solder bridge that fixes FMT, XSMT, DEMP or FLT"),
    ("Modules", "A2", 1, "TPA3118 stereo class-D amplifier board, 2 × 30 W, 12–24 V", "TPA3118D2 2 × 30 W board", "Fed from the Out 1/2 sockets, in parallel with the line output. Set its gain to 20 dB if it has a gain jumper"),
    ("Modules", "PS2", 1, "Buck converter module, adjustable, 3 A", "LM2596 adjustable module", "24 V → 5.15 V for the mixer; set the voltage before connecting"),
    ("Modules", "M17", 1, "2.4 in 320 × 240 TFT (ST7789, SPI) with EC11 rotary encoder and key", "2.4 in TFT + EC11 combination module, 12-pin 0.1 in header", "Front panel: GND, VCC, SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, KO"),
    ("Main board: ICs", "U1", 1, "3.3 V LDO regulator, 800 mA, TO-220", "ST LD1117V33", "3V3_A for converters, buffers, oscillator"),
    ("Main board: ICs", "U2–U6", 5, "Octal bus transceiver, 74LVC245A, DIP-20", "TI SN74LVC245AN", "Clock distribution; DIR (pin 1) to 3V3_A, OE (pin 19) to GND"),
    ("Main board: ICs", "X1", 1, "24.576 MHz oscillator, 3.3 V HCMOS output, DIP-8 or DIP-14 can", "any 3.3 V HCMOS 24.576 MHz oscillator", "512 fs for every PCM1808 SCKI"),
    ("Main board: ICs", "D1", 1, "Schottky diode, 1 A", "1N5819", "+5V → Pico VSYS, so USB and the supply can both be connected"),
    ("Main board: ICs", "D2", 1, "Small-signal diode", "1N4148", "Discharges C17 at power-off so the DACs mute before the supply falls"),
    ("Main board: ICs", "Q1", 1, "PNP transistor, 200 mA, TO-92", "2N3906", "Backlight switch, PWM from GP21"),
    ("Main board: ICs", "F1", 1, "Fuse 5 A slow-blow, 5 × 20 mm, with PCB fuse clips or a panel holder", "", "In the +24V input"),
    ("Main board: ICs", "F2", 1, "Resettable fuse (PPTC), 1.0–1.1 A hold, radial", "Bourns MF-R110 or RXEF100 (1.0 A hold, 2.0 A trip)", "+5V rail after PS2. Order by hold current: check the RXEF marking reads 100, not 050 or 200"),
    ("Main board: ICs", "U7", 1, "Dual comparator, LM393, DIP-8", "TI LM393P", "Speaker relay timer and supply monitor"),
    ("Main board: ICs", "Q2", 1, "NPN transistor, 500 mA, TO-92", "BC337", "Relay driver"),
    ("Main board: ICs", "D3", 1, "Zener diode 5.1 V, 500 mW", "BZX79-C5V1", "U7 reference"),
    ("Main board: ICs", "D4", 1, "Small-signal diode", "1N4148", "Relay coil flyback"),
    ("Main board: ICs", "K1", 1, "Relay DPDT, 24 V coil, contacts ≥ 5 A", "Omron G2RL-2 DC24", "Speaker outputs; closes about 1 s after power-up"),
    ("Main board: passives", "RN1–RN10", 10, "Resistor network, 4 × 47 Ω isolated, SIP-8", "Bourns 4308R-102-470", "Series termination on every buffered clock output"),
    ("Main board: passives", "RN11, RN12", 2, "Resistor network, 4 × 33 Ω isolated, SIP-8", "Bourns 4308R-102-330", "Series termination on the Pico's DAC data outputs"),
    ("Main board: passives", "R1", 1, "Resistor 100 kΩ, 1/4 W", "", "XSMT power-on delay with C17 (DACs un-mute about 120 ms after power-up)"),
    ("Main board: passives", "R2", 1, "Resistor 100 Ω, 1/4 W", "", "IR receiver supply filter"),
    ("Main board: passives", "R3–R6, R8, R12", 6, "Resistor 10 kΩ, 1/4 W", "", "Display reset, encoder pull-ups, PUSH ladder leg, KEYS pull-up, Q1 base-emitter"),
    ("Main board: passives", "R14", 1, "Resistor 100 kΩ, 1/4 W", "", "Supply monitor divider"),
    ("Main board: passives", "R15", 1, "Resistor 33 kΩ, 1/4 W", "", "Supply monitor divider"),
    ("Main board: passives", "R16, R18", 2, "Resistor 1 MΩ, 1/4 W", "", "Supply monitor hysteresis; relay delay"),
    ("Main board: passives", "R17, R20", 2, "Resistor 10 kΩ, 1/4 W", "", "Zener feed; comparator output pull-up"),
    ("Main board: passives", "R19", 1, "Resistor 330 kΩ, 1/4 W", "", "Relay delay"),
    ("Main board: passives", "R21", 1, "Resistor 22 kΩ, 1/4 W", "", "Q2 base"),
    ("Main board: passives", "R11, R13", 2, "Resistor 1 kΩ, 1/4 W", "", "Q1 base; BLK pull-down (overrides any pull-up on the module)"),
    ("Main board: passives", "R7", 1, "Resistor 33 kΩ, 1/4 W", "", "KO ladder leg"),
    ("Main board: passives", "R9, R10", 2, "Resistor 33 Ω, 1/4 W", "", "Series termination on display SCK and data"),
    ("Main board: passives", "C1", 1, "Capacitor 470 µF 10 V, electrolytic", "", "+5V bulk"),
    ("Main board: passives", "C2, C3", 2, "Capacitor 10 µF 16 V, electrolytic", "", "U1 input and output (LD1117 needs ≥ 10 µF on the output)"),
    ("Main board: passives", "C4", 1, "Capacitor 47 µF 10 V, electrolytic", "", "3V3_A bulk near the buffers"),
    ("Main board: passives", "C5–C11", 7, "Capacitor 100 nF, ceramic", "", "One per U2–U6, X1, U1 output"),
    ("Main board: passives", "C12", 1, "Capacitor 4.7 µF, ceramic or electrolytic", "", "IR receiver supply filter"),
    ("Main board: passives", "C13", 1, "Capacitor 1 µF, ceramic", "", "Display power-on reset"),
    ("Main board: passives", "C14, C15", 2, "Capacitor 10 nF, ceramic", "", "Encoder A and B debounce"),
    ("Main board: passives", "C16", 1, "Capacitor 100 nF, ceramic", "", "KEYS node filter"),
    ("Main board: passives", "C17", 1, "Capacitor 1 µF, ceramic", "", "XSMT power-on delay"),
    ("Main board: passives", "C18, C20", 2, "Capacitor 100 nF, ceramic", "", "Supply monitor filter; U7 decoupling"),
    ("Main board: passives", "C19", 1, "Capacitor 2.2 µF, ceramic or film", "", "Relay delay (about 1 s)"),
    ("Main board: passives", "C21", 1, "Capacitor 470 µF 35 V, electrolytic", "", "+24V bulk"),
    ("Main board: passives", "L1", 1, "Inductor 22 µH, 2 A, radial", "", "Filters PS2's switching ripple off the +5V rail"),
    ("Main board: connectors", "J1–J32", 32, "JST XH 6-pin header, vertical", "JST B6B-XH-A", "J1–J8 ADC data, J9–J16 ADC config, J17–J24 DAC data, J25–J32 DAC config"),
    ("Main board: connectors", "J33, J38", 2, "Screw terminal 2-way, 5.08 mm, 10 A", "", "24 V in; amplifier power"),
    ("Main board: connectors", "J39, J40", 2, "Screw terminal 4-way, 5.08 mm, 10 A", "", "Amplifier outputs in; speakers out"),
    ("Main board: connectors", "J34", 1, "JST XH 3-pin header, vertical", "JST B3B-XH-A", "IR receiver"),
    ("Main board: connectors", "J37", 1, "JST XH 12-pin header, vertical", "JST B12B-XH-A", "Front-panel display and encoder"),
    ("Main board: connectors", "JP1, JP2", 2, "Pin header 1×3, 0.1 in", "", "ADC 1 MD0 and MD1 select"),
    ("Main board: connectors", "", 2, "Jumper shunt, 0.1 in", "", "For JP1 and JP2"),
    ("Main board: connectors", "", 2, "Female header 1×20, 0.1 in", "", "Pico socket"),
    ("Main board: connectors", "", 5, "IC socket DIP-20", "", "For U2–U6"),
    ("Main board: connectors", "", 1, "Prototype board, plated through, 160 × 100 mm or larger", "", "Or a custom PCB"),
    ("On the modules", "P1, P2", 32, "JST XH 6-pin header, vertical", "JST B6B-XH-A", "Two per module, soldered into the 6-pin header holes, pin 1 at the first-listed pin"),
    ("On the modules", "P4", 1, "JST XH 12-pin header, vertical", "JST B12B-XH-A", "On M17 in place of its pin header; if the pins are already fitted, use a 12-way Dupont lead for W51 instead"),
    ("On the modules", "P3", 16, "JST XH 3-pin header, vertical", "JST B3B-XH-A", "One per module, audio header"),
    ("Cables and panel", "W1–W32", 32, "JST XH 6-way cable, housings both ends, same side (pin 1 to pin 1), 20 cm", "", "Data and config cables"),
    ("Cables and panel", "W33–W48", 16, "JST XH 3-way lead, one housing, 20 cm", "", "Audio: wired to RCA sockets"),
    ("Cables and panel", "W49", 1, "JST XH 3-way lead, one housing, 20 cm", "", "Wired to the IR receiver"),
    ("Cables and panel", "W50", 1, "2-core lead, 18 AWG (0.75 mm²)", "", "DC jack to J33"),
    ("Cables and panel", "W52", 1, "2-core lead, 18 AWG", "", "J38 to the amplifier's power terminals"),
    ("Cables and panel", "W53", 1, "4-core lead, 18 AWG", "", "Amplifier speaker terminals to J39"),
    ("Cables and panel", "W54", 1, "Audio lead, 3-core screened or twisted, to the amplifier's input connector", "", "Soldered to the Out 1/2 RCA sockets' tags (L tip, R tip, sleeve) and run to A2's input"),
    ("Cables and panel", "", 4, "Speaker binding post (2 red, 2 black)", "", "Wired from J40 with 18 AWG"),
    ("Cables and panel", "W51", 1, "JST XH 12-way cable, housings both ends, same side, 20 cm", "", "Main board J37 to the front-panel module"),
    ("Cables and panel", "", 16, "RCA panel socket, insulated from the panel, white", "", "Left channel: 8 inputs, 8 outputs"),
    ("Cables and panel", "", 16, "RCA panel socket, insulated from the panel, red", "", "Right channel: 8 inputs, 8 outputs"),
    ("Cables and panel", "J36", 1, "DC power jack, panel, 5.5 × 2.5 mm, rated 5 A", "", ""),
    ("Cables and panel", "IR1", 1, "IR receiver, 38 kHz", "Vishay TSOP38238", "Front panel"),
    ("Power", "PS1", 1, "Power supply 24 V 4 A (96 W) or more, 5.5 × 2.5 mm plug, centre positive", "", "Mixer ≈ 0.2 A; amplifier up to ≈ 2.9 A"),
]

POWER = [  # load, rail, current mA (estimate)
    ("Pico 2 W with WiFi and BLE", "+5V", 200),
    ("8 × PCM5102A modules (VIN)", "+5V", 200),
    ("8 × PCM1808 analogue supply", "+5V", 80),
    ("8 × PCM1808 digital supply", "3V3_A", 50),
    ("X1 and U2–U6", "3V3_A", 25),
    ("Front-panel display, backlight on", "3V3_A", 70),
]
AMP_MA = 2850      # 2 × 30 W sine into 8 Ω, ≈ 88 % efficient, at 24 V
RELAY_MA = 25      # K1 coil, U7, references
BUCK_EFF = 0.85


def supply_ma():
    five = sum(m for _, _, m in POWER)
    mixer24 = int(round(five * 5.15 / 24 / BUCK_EFF / 5.0) * 5)
    return five, mixer24, mixer24 + AMP_MA + RELAY_MA


# ---------------------------------------------------------------------------
# SVG helpers
# ---------------------------------------------------------------------------
def e(s):
    return html.escape(str(s), quote=True)


class Svg:
    def __init__(self, w, h, label, minw=None):
        self.w, self.h, self.label, self.minw = w, h, label, minw
        self.p = []

    def add(self, s):
        self.p.append(s)

    def line(self, x1, y1, x2, y2, c="w"):
        self.add(f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" class="{c}"/>')

    def poly(self, pts, c="w"):
        self.add('<polyline points="' + " ".join(f"{x},{y}" for x, y in pts) + f'" class="{c}"/>')

    def text(self, x, y, s, a="start", c=""):
        cls = f' class="{c}"' if c else ""
        self.add(f'<text x="{x}" y="{y}" text-anchor="{a}"{cls}>{e(s)}</text>')

    def rect(self, x, y, w, h, c="box", rx=0):
        self.add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" class="{c}"/>')

    def circle(self, x, y, r, c="box"):
        self.add(f'<circle cx="{x}" cy="{y}" r="{r}" class="{c}"/>')

    def dot(self, x, y, c="dot"):
        self.add(f'<circle cx="{x}" cy="{y}" r="3" class="{c}"/>')

    def res_h(self, x, y, c="w", ln=34):
        """Horizontal resistor from x to x+ln."""
        self.line(x, y, x + 8, y, c)
        self.rect(x + 8, y - 4, ln - 16, 8, "comp")
        self.line(x + ln - 8, y, x + ln, y, c)

    def res_v(self, x, y, c="w", ln=34):
        """Vertical resistor from y to y+ln."""
        self.line(x, y, x, y + 8, c)
        self.rect(x - 4, y + 8, 8, ln - 16, "comp")
        self.line(x, y + ln - 8, x, y + ln, c)

    def cap_v(self, x, y, c="w", ln=30, label=None, polar=False):
        """Vertical capacitor from y to y+ln, then ground."""
        m = y + ln / 2
        self.line(x, y, x, m - 3, c)
        self.line(x - 9, m - 3, x + 9, m - 3, "comp-l")
        self.line(x - 9, m + 3, x + 9, m + 3, "comp-l")
        if polar:
            self.text(x - 12, m - 6, "+", "end", "sm")
        self.line(x, m + 3, x, y + ln, "w")
        self.gnd(x, y + ln)
        if label:
            self.text(x + 13, m + 4, label, "start", "sm")

    def gnd(self, x, y):
        self.line(x - 8, y, x + 8, y, "comp-l")
        self.line(x - 5, y + 4, x + 5, y + 4, "comp-l")
        self.line(x - 2, y + 8, x + 2, y + 8, "comp-l")

    def buf(self, x, y):
        self.add(f'<polygon points="{x},{y-7} {x},{y+7} {x+22},{y}" class="comp"/>')

    def flag_in(self, x, y, c="w"):
        """Small arrow showing a signal arriving from off the drawing."""
        self.add(f'<polygon points="{x-8},{y-4} {x-8},{y+4} {x},{y}" class="arrow {c}"/>')

    def svg(self):
        style = f' style="min-width:{self.minw}px"' if self.minw else ""
        return (f'<svg viewBox="0 0 {self.w} {self.h}" role="img" aria-label="{e(self.label)}"{style}>'
                + "".join(self.p) + "</svg>")


# ---------------------------------------------------------------------------
# Figure 1: system wiring overview
# ---------------------------------------------------------------------------
def fig_overview():
    s = Svg(1240, 812, "Eight PCM1808 modules on the left and eight PCM5102A modules on the right each "
            "connect to the main board with a data cable and a config cable; audio leads go to RCA sockets. "
            "ADC 1 supplies the clocks.", 1000)
    rows = [110 + i * 82 for i in range(8)]
    s.text(80, 44, "RCA inputs", "middle", "hd")
    s.text(240, 44, "PCM1808 ADC modules", "middle", "hd")
    s.text(484, 44, "Main board", "start", "hd")
    s.text(1000, 44, "PCM5102A DAC modules", "middle", "hd")
    s.text(1162, 44, "RCA outputs", "middle", "hd")
    # main board
    s.rect(470, 60, 300, 676, "board", 6)
    # USB
    s.line(650, 100, 650, 20, "w")
    s.text(658, 30, "USB to computer: audio + console", "start", "sm")
    for i, y in enumerate(rows):
        n = i + 1
        # --- ADC side ---
        master = n == 1
        s.rect(150, y - 28, 180, 56, "mod-m" if master else "mod", 4)
        s.text(162, y - 6, f"ADC {n}  ·  M{n}", "start", "b")
        s.text(162, y + 13, "PCM1808 · clock master" if master else "PCM1808 · slave", "start",
               "sm clkt" if master else "sm")
        s.rect(146, y - 5, 8, 10, "port")
        s.rect(326, y - 17, 8, 10, "port")
        s.rect(326, y + 7, 8, 10, "port")
        # RCA in
        s.line(146, y, 112, y)
        s.dot(112, y)
        s.poly([(112, y), (112, y - 14), (90, y - 14)])
        s.poly([(112, y), (112, y + 14), (90, y + 14)])
        s.circle(78, y - 14, 11, "rcaL")
        s.circle(78, y + 14, 11, "rcaR")
        s.circle(78, y - 14, 3, "dot")
        s.circle(78, y + 14, 3, "dot")
        s.text(60, y - 10, "L", "end", "sm")
        s.text(60, y + 18, "R", "end", "sm")
        # cables to board
        s.line(334, y - 12, 470, y - 12, "clk" if master else "w")
        s.line(334, y + 12, 470, y + 12, "w dash")
        if master:
            s.text(402, y - 18, "BCK, LRCK out →", "middle", "sm clkt")
        if n == 2:
            s.text(402, y - 18, "data", "middle", "sm")
            s.text(402, y + 26, "config + 5 V", "middle", "sm")
        s.rect(470, y - 18, 14, 12, "conn")
        s.rect(470, y + 6, 14, 12, "conn")
        s.text(490, y - 8, f"J{n}", "start", "sm")
        s.text(490, y + 16, f"J{8 + n}", "start", "sm")
        # --- DAC side ---
        s.rect(910, y - 28, 180, 56, "mod", 4)
        s.text(922, y - 6, f"DAC {n}  ·  M{8 + n}", "start", "b")
        s.text(922, y + 13, "PCM5102A", "start", "sm")
        s.rect(906, y - 17, 8, 10, "port")
        s.rect(906, y + 7, 8, 10, "port")
        s.rect(1086, y - 5, 8, 10, "port")
        s.line(770, y - 12, 906, y - 12, "clk")
        s.line(770, y + 12, 906, y + 12, "w dash")
        if n == 1:
            s.text(838, y - 18, "BCK, LRCK, DIN →", "middle", "sm clkt")
            s.text(838, y + 26, "XSMT, straps", "middle", "sm")
        s.rect(756, y - 18, 14, 12, "conn")
        s.rect(756, y + 6, 14, 12, "conn")
        s.text(750, y - 8, f"J{16 + n}", "end", "sm")
        s.text(750, y + 16, f"J{24 + n}", "end", "sm")
        if n == 1:   # Out 1/2 sockets also feed the amplifier
            s.text(1180, y - 34, "+ A2 amp → speakers", "middle", "sm b pwrt")
        # RCA out
        s.line(1094, y, 1128, y)
        s.dot(1128, y)
        s.poly([(1128, y), (1128, y - 14), (1150, y - 14)])
        s.poly([(1128, y), (1128, y + 14), (1150, y + 14)])
        s.circle(1162, y - 14, 11, "rcaL")
        s.circle(1162, y + 14, 11, "rcaR")
        s.circle(1162, y - 14, 3, "dot")
        s.circle(1162, y + 14, 3, "dot")
        s.text(1182, y - 10, "L", "start", "sm")
        s.text(1182, y + 18, "R", "start", "sm")
    # blocks on the board
    s.rect(560, 96, 160, 146, "blk", 4)
    s.text(640, 122, "A1  Pico 2 W", "middle", "b")
    s.text(640, 146, "GP2, GP3 ← BCK, LRCK", "middle", "sm")
    s.text(640, 166, "GP4–GP11 ← ADC OUT", "middle", "sm")
    s.text(640, 186, "GP12–GP19 → DAC DIN", "middle", "sm")
    s.text(640, 206, "GP20 IR receiver", "middle", "sm")
    s.text(640, 226, "GP0,1,21,22,26–28 panel", "middle", "sm")
    s.rect(560, 262, 160, 150, "blk-c", 4)
    s.text(640, 288, "Clock distribution", "middle", "b clkt")
    s.text(640, 312, "X1 24.576 MHz → U2", "middle", "sm")
    s.text(640, 332, "→ SCKI, ADC 1–8", "middle", "sm")
    s.text(640, 356, "J1 BCK → U3, U4", "middle", "sm")
    s.text(640, 376, "J1 LRCK → U5, U6", "middle", "sm")
    s.text(640, 396, "→ ADC 2–8, DAC 1–8", "middle", "sm")
    s.rect(560, 448, 160, 110, "blk-p", 4)
    s.text(640, 474, "Power", "middle", "b pwrt")
    s.text(640, 498, "24 V → F1 → PS2 buck", "middle", "sm")
    s.text(640, 518, "→ +5V; U1 → 3V3_A", "middle", "sm")
    s.text(640, 538, "U7, K1: speaker relay", "middle", "sm")
    # bottom connectors
    for x, ref, what in ((520, "J33", "24 V in"), (570, "J34", "IR"), (620, "J37", "panel"),
                         (670, "J38", "amp"), (720, "J39/40", "speakers")):
        s.rect(x - 9, 722, 18, 14, "conn")
        s.line(x, 736, x, 758, "pwr" if ref in ("J33", "J38") else "w")
        s.text(x, 776, ref, "middle", "sm b")
        s.text(x, 794, what, "middle", "sm")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 2: clock distribution
# ---------------------------------------------------------------------------
def buffer_column(s, c, title, rows, ic_breaks, ic_names, src=None, loop=None, tap=None, y0=118, rp=20):
    """Draw one column of 74LVC245A channels.

    rows: list of (ic_channel_index 0-7, output label or None)
    src:  ('osc', None) or ('flag', label) for row 0
    loop: net name if row 0's output is fed back as the bus for the other rows
    tap:  label for an extra load on the bus (Pico input)
    """
    x_bus, x_in, tri = c + 16, c + 40, c + 178
    ys = []
    gap = 0
    for i in range(len(rows)):
        if i in ic_breaks and i:
            gap += 18
        ys.append(y0 + i * rp + gap)
    s.text(c, 46, title, "start", "hd clkt")
    # IC outlines
    starts = list(ic_breaks) + [len(rows)]
    for k in range(len(ic_breaks)):
        a, b = starts[k], starts[k + 1] - 1
        s.rect(tri - 14, ys[a] - 13, 52, ys[b] - ys[a] + 26, "ic", 3)
        s.text(tri + 12, ys[a] - 18, ic_names[k], "middle", "sm b")
    for i, (ch, label) in enumerate(rows):
        y = ys[i]
        pin_in, pin_out = BUF_PINS[ch]
        s.buf(tri, y)
        s.text(tri - 17, y - 4, str(pin_in), "end", "pin")
        s.text(tri + 41, y - 4, str(pin_out), "start", "pin")
        s.line(tri + 22, y, tri + 48, y, "clk")
        s.res_h(tri + 48, y, "clk")
        if label:
            s.line(tri + 82, y, tri + 92, y, "clk")
            s.text(tri + 96, y + 4, label, "start", "sm")
    top_bus = ys[0]
    if src and src[0] == "osc":
        s.rect(c - 4, 62, 112, 30, "comp", 3)
        s.text(c + 52, 81, "X1  24.576 MHz", "middle", "sm b")
        s.line(x_bus, 92, x_bus, ys[-1], "clk")
        first = 0
    else:
        # row 0: from the master ADC, fed into channel 1; its output becomes the bus
        s.line(x_in, ys[0], tri, ys[0], "clk")
        s.flag_in(x_in + 8, ys[0], "clk")
        s.text(x_in + 12, ys[0] - 6, src[1], "start", "sm")
        out = tri + 82
        s.poly([(out, ys[0]), (out + 10, ys[0]), (out + 10, ys[0] - 32), (x_bus, ys[0] - 32), (x_bus, ys[-1] + 30)], "clk")
        s.text(out - 10, ys[0] - 38, loop, "end", "sm b clkt")
        first = 1
    for i in range(first, len(rows)):
        y = ys[i]
        s.line(x_bus, y, tri, y, "clk")
        if not (src[0] == "osc" and i == len(rows) - 1):
            s.dot(x_bus, y, "dotc")
    if tap:
        yt = ys[-1] + 30
        s.line(x_bus, yt, x_in + 4, yt, "clk")
        s.text(x_in + 10, yt + 4, tap, "start", "sm")
    return ys


def fig_clocks():
    s = Svg(1240, 500, "Clock distribution: X1 feeds U2 which drives SCKI of all eight ADCs. "
            "BCK and LRCK from ADC 1 each enter one buffer channel whose output feeds the remaining "
            "channels and the Pico; every other output drives one converter through 47 ohms.", 1000)
    # SCKI
    rows = [(k, f"J{k + 1}.3 · ADC {k + 1} SCK") for k in range(8)]
    buffer_column(s, 30, "SCKI · 24.576 MHz", rows, [0], ["U2"], src=("osc", None))
    # buffer power detail under the SCKI column
    x, y = 90, 340
    s.text(30, 318, "U2–U6, each", "start", "sm b")
    s.rect(x, y, 110, 90, "ic", 3)
    s.text(x + 55, y + 50, "74LVC245A", "middle", "sm")
    s.line(x + 30, y, x + 30, y - 14, "pwr")
    s.text(x + 30, y - 18, "3V3_A", "middle", "sm pwrt")
    s.text(x + 34, y + 14, "20", "start", "pin")
    s.line(x + 30, y + 90, x + 30, y + 104)
    s.gnd(x + 30, y + 104)
    s.text(x + 34, y + 84, "10", "start", "pin")
    # DIR (pin 1) high: A -> B. OE (pin 19) low: enabled.
    s.poly([(x, y + 30), (x - 24, y + 30), (x - 24, y - 8), (x + 30, y - 8)], "pwr")
    s.dot(x - 24, y - 8, "dotp")
    s.line(x, y + 60, x - 12, y + 60)
    s.line(x - 12, y + 60, x - 12, y + 104)
    s.gnd(x - 12, y + 104)
    s.text(x + 4, y + 34, "1 DIR", "start", "pin")
    s.text(x + 4, y + 64, "19 OE", "start", "pin")
    s.text(x - 30, y + 34, "high", "end", "pin")
    s.text(x - 18, y + 82, "low", "end", "pin")
    s.line(x + 30, y - 8, x + 150, y - 8, "pwr")
    s.dot(x + 30, y - 8, "dotp")
    s.cap_v(x + 150, y - 8, "pwr", 40, "100 nF")
    # BCK
    rows = [(0, None)] + [(k, f"J{k + 1}.6 · ADC {k + 1}") for k in range(1, 8)] + \
           [(k, f"J{17 + k}.2 · DAC {k + 1}") for k in range(8)]
    buffer_column(s, 430, "BCK · 3.072 MHz", rows, [0, 8], ["U3", "U4"],
                  src=("flag", "J1.6 ← ADC 1"), loop="BCK_INT", tap="→ Pico GP2 (pin 4)")
    # LRCK
    rows = [(0, None)] + [(k, f"J{k + 1}.4 · ADC {k + 1}") for k in range(1, 8)] + \
           [(k, f"J{17 + k}.4 · DAC {k + 1}") for k in range(8)]
    buffer_column(s, 830, "LRCK · 48 kHz", rows, [0, 8], ["U5", "U6"],
                  src=("flag", "J1.4 ← ADC 1"), loop="LRCK_INT", tap="→ Pico GP3 (pin 5)")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 3: Pico connections
# ---------------------------------------------------------------------------
PICO_LEFT = [  # pin, name, (kind, label)
    (1, "GP0", ("w", "J37.9 · encoder A")),
    (2, "GP1", ("w", "J37.10 · encoder B")),
    (3, "GND", ("g", None)),
    (4, "GP2", ("clk", "BCK_INT")),
    (5, "GP3", ("clk", "LRCK_INT")),
    (6, "GP4", ("w", "J1.5 · ADC 1 OUT")),
    (7, "GP5", ("w", "J2.5 · ADC 2 OUT")),
    (8, "GND", ("g", None)),
    (9, "GP6", ("w", "J3.5 · ADC 3 OUT")),
    (10, "GP7", ("w", "J4.5 · ADC 4 OUT")),
    (11, "GP8", ("w", "J5.5 · ADC 5 OUT")),
    (12, "GP9", ("w", "J6.5 · ADC 6 OUT")),
    (13, "GND", ("g", None)),
    (14, "GP10", ("w", "J7.5 · ADC 7 OUT")),
    (15, "GP11", ("w", "J8.5 · ADC 8 OUT")),
    (16, "GP12", ("r", "J17.3 · DAC 1 DIN")),
    (17, "GP13", ("r", "J18.3 · DAC 2 DIN")),
    (18, "GND", ("g", None)),
    (19, "GP14", ("r", "J19.3 · DAC 3 DIN")),
    (20, "GP15", ("r", "J20.3 · DAC 4 DIN")),
]
PICO_RIGHT = [
    (40, "VBUS", ("nc", None)),
    (39, "VSYS", ("vsys", None)),
    (38, "GND", ("g", None)),
    (37, "3V3_EN", ("nc", None)),
    (36, "3V3", ("ir3v3", None)),
    (35, "ADC_VREF", ("nc", None)),
    (34, "GP28", ("lbl", "KEYS · ADC2 · PUSH/KO ladder (sheet 5)")),
    (33, "GND", ("g", None)),
    (32, "GP27", ("lbl", "R10 → J37.4 · display SDA (SPI1 TX)")),
    (31, "GP26", ("lbl", "R9 → J37.3 · display SCL (SPI1 SCK)")),
    (30, "RUN", ("nc", None)),
    (29, "GP22", ("lbl", "J37.6 · display DC")),
    (28, "GND", ("g", None)),
    (27, "GP21", ("lbl", "R11 → Q1 · backlight PWM (sheet 5)")),
    (26, "GP20", ("ir", None)),
    (25, "GP19", ("r", "J24.3 · DAC 8 DIN")),
    (24, "GP18", ("r", "J23.3 · DAC 7 DIN")),
    (23, "GND", ("g", None)),
    (22, "GP17", ("r", "J22.3 · DAC 6 DIN")),
    (21, "GP16", ("r", "J21.3 · DAC 5 DIN")),
]


def fig_pico():
    s = Svg(1240, 690, "Pico 2 W pin connections: ADC data on GP4 to GP11, DAC data on GP12 to GP19 through "
            "33 ohm resistors, clocks on GP2 and GP3, IR on GP20, front panel on GP0, GP1, GP21, GP22 and "
            "GP26 to GP28, supply into VSYS. DAC soft mute XSMT comes from an RC delay with a discharge diode.", 1000)
    x0, x1, py, pp = 520, 700, 92, 22
    s.rect(x0, 70, x1 - x0, 20 * pp + 16, "blk", 6)
    s.rect(590, 58, 40, 16, "comp", 2)
    s.text(610, 52, "USB", "middle", "sm")
    s.text(610, 300, "A1", "middle", "b")
    s.text(610, 320, "Pico 2 W", "middle", "b")
    s.text(610, 340, "top view", "middle", "sm")
    for i, (pin, name, (kind, label)) in enumerate(PICO_LEFT):
        y = py + i * pp
        s.line(x0 - 20, y, x0, y, "clk" if kind == "clk" else "w")
        s.text(x0 + 6, y + 4, str(pin), "start", "pin")
        s.text(x0 + 26, y + 4, name, "start", "sm")
        if kind == "g":
            s.text(x0 - 26, y + 4, "GND", "end", "sm")
        elif kind == "r":
            s.res_h(x0 - 54, y)
            s.line(x0 - 64, y, x0 - 54, y)
            s.text(x0 - 70, y + 4, label, "end", "sm")
        else:
            s.line(x0 - 40, y, x0 - 20, y, "clk" if kind == "clk" else "w")
            s.text(x0 - 46, y + 4, label, "end", "sm b clkt" if kind == "clk" else "sm")
    s.text(x0 - 37, py + 19 * pp + 22, "RN11", "middle", "pin")
    for i, (pin, name, (kind, label)) in enumerate(PICO_RIGHT):
        y = py + i * pp
        s.line(x1, y, x1 + 20, y, "pwr" if kind in ("vsys", "ir3v3") else "w")
        s.text(x1 - 6, y + 4, str(pin), "end", "pin")
        s.text(x1 - 26, y + 4, name, "end", "sm")
        if kind == "g":
            s.text(x1 + 26, y + 4, "GND", "start", "sm")
        elif kind == "nc":
            s.text(x1 + 26, y + 4, "nc", "start", "sm dim")
        elif kind == "txt":
            s.text(x1 + 26, y + 4, label, "start", "sm dim")
        elif kind == "lbl":
            s.line(x1 + 20, y, x1 + 40, y)
            s.text(x1 + 46, y + 4, label, "start", "sm")
        elif kind == "r":
            s.res_h(x1 + 20, y)
            s.line(x1 + 54, y, x1 + 64, y)
            s.text(x1 + 70, y + 4, label, "start", "sm")
        elif kind == "vsys":
            s.line(x1 + 20, y, x1 + 100, y, "pwr")
            # D1: anode at +5V (right), cathode toward VSYS (left)
            s.add(f'<polygon points="{x1+128},{y-8} {x1+128},{y+8} {x1+108},{y}" class="comp"/>')
            s.line(x1 + 106, y - 8, x1 + 106, y + 8, "comp-l")
            s.line(x1 + 100, y, x1 + 108, y, "pwr")
            s.line(x1 + 128, y, x1 + 160, y, "pwr")
            s.text(x1 + 118, y - 14, "D1 1N5819", "middle", "pin")
            s.text(x1 + 166, y + 4, "+5V", "start", "sm b pwrt")
        elif kind == "ir3v3":
            s.line(x1 + 20, y, x1 + 64, y, "pwr")
            s.res_h(x1 + 64, y, "pwr")
            s.text(x1 + 81, y - 10, "R2 100 Ω", "middle", "pin")
            s.line(x1 + 98, y, x1 + 190, y, "pwr")
            s.dot(x1 + 140, y, "dotp")
            s.cap_v(x1 + 140, y, "pwr", 34, "C12 4.7 µF")
            s.text(x1 + 196, y + 4, "3V3_IR", "start", "sm b pwrt")
        elif kind == "xsmt":
            s.line(x1 + 20, y, x1 + 240, y)
            s.dot(x1 + 190, y)
            s.res_v(x1 + 190, y - 40, "w", 40)
            s.text(x1 + 190, y - 46, "GND", "middle", "sm")
            s.text(x1 + 198, y - 18, "R1 10 kΩ", "start", "pin")
            s.text(x1 + 246, y + 4, "XSMT → J25.4 … J32.4 (all DACs)", "start", "sm b")
        elif kind == "ir":
            jx, jy = x1 + 300, y + 72
            s.poly([(x1 + 20, y), (x1 + 260, y), (x1 + 260, jy), (jx, jy)])
            s.rect(jx, jy - 12, 40, 70, "conn")
            for k, (lbl, net) in enumerate((("1 OUT", None), ("2 GND", "GND"), ("3 VS", "3V3_IR"))):
                yy = jy + k * 22
                s.text(jx + 46, yy + 4, lbl, "start", "sm")
                if net:
                    s.line(jx - 30, yy, jx, yy, "pwr" if net == "3V3_IR" else "w")
                    s.text(jx - 36, yy + 4, net, "end", "sm pwrt" if net == "3V3_IR" else "sm")
            s.text(jx + 20, jy - 20, "J34 → TSOP38238", "middle", "sm b")
    s.text(x1 + 37, py + 19 * pp + 22, "RN12", "middle", "pin")
    # XSMT: hardware power-on delay, not a GPIO
    y = 640
    s.text(60, y - 64, "DAC soft mute (no Pico pin): XSMT rises about 120 ms after power-up and falls with the supply",
           "start", "sm b")
    s.text(300, y + 4, "3V3_A", "end", "sm b pwrt")
    s.line(306, y, 340, y, "pwr")
    s.dot(340, y, "dotp")
    s.res_h(340, y, "w", 50)
    s.text(365, y + 22, "R1 100 kΩ", "middle", "pin")
    s.line(390, y, 640, y)
    s.dot(440, y)
    s.cap_v(440, y, "w", 30, "C17 1 µF")
    s.dot(520, y)
    # D2: anode at XSMT, cathode to 3V3_A (discharges C17 when the rail falls)
    s.poly([(520, y), (520, y - 22), (470, y - 22)])
    s.add(f'<polygon points="470,{y-30} 470,{y-14} 450,{y-22}" class="comp"/>')
    s.line(448, y - 30, 448, y - 14, "comp-l")
    s.poly([(448, y - 22), (340, y - 22), (340, y)], "pwr")
    s.text(460, y - 34, "D2 1N4148", "middle", "pin")
    s.text(646, y + 4, "XSMT → J25.4 … J32.4 (all DACs)", "start", "sm b")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 5: front panel
# ---------------------------------------------------------------------------
def fig_panel():
    s = Svg(1240, 660, "Front panel: J37 connects the ST7789 display and EC11 encoder module. SCK and data from "
            "GP26 and GP27 through 33 ohm resistors, DC from GP22, CS to ground, backlight and VCC to 3V3_A, reset "
            "from an RC, backlight through PNP Q1 from GP21, encoder A and B to GP0 and GP1 with pull-ups, PUSH and KO through 10k and 33k to GP28.", 1000)
    y0, pitch, jx = 70, 48, 900
    ys = [y0 + i * pitch for i in range(12)]
    s.rect(jx, y0 - 20, 44, 11 * pitch + 40, "conn")
    s.text(jx + 22, y0 - 30, "J37", "middle", "sm b")
    s.text(60, y0 - 30, "Pico 2 W", "start", "sm b")
    for i, y in enumerate(ys):
        mod = PANEL[i][1]
        s.text(jx + 22, y + 4, str(i + 1), "middle", "pin")
        s.text(jx + 56, y + 4, mod, "start", "sm b")
    s.text(jx + 130, y0 - 30, "→ W51 → module M17", "start", "sm")
    notes = {0: "", 1: "logic + backlight", 2: "", 3: "", 4: "active low", 5: "low = command",
             6: "chip select held low", 7: "backlight, 25 kHz PWM", 8: "", 9: "", 10: "encoder push: select",
             11: "key: back"}
    for i, y in enumerate(ys):
        if notes[i]:
            s.text(jx + 130, y + 4, notes[i], "start", "sm dim")

    def pico(y, txt):
        s.text(60, y + 4, txt, "start", "sm")

    def pullup(x, y, ref):
        s.dot(x, y)
        s.res_v(x, y - 30, "w", 30)
        s.line(x - 10, y - 30, x + 10, y - 30, "pwr")
        s.text(x + 14, y - 30, "3V3_A", "start", "sm pwrt")
        s.text(x - 8, y - 12, ref, "end", "pin")

    # 1 GND, 7 CS
    for i in (0, 6):
        s.line(800, ys[i], jx, ys[i])
        s.line(800, ys[i], 800, ys[i] + 10)
        s.gnd(800, ys[i] + 10)
    # 2 VCC
    s.line(760, ys[1], jx, ys[1], "pwr")
    s.text(754, ys[1] + 4, "3V3_A", "end", "sm b pwrt")
    # 8 BLK: PNP high-side switch Q1
    y = ys[7]
    pico(y, "GP21 · pin 27 · PWM")
    s.line(250, y, 440, y)
    s.res_h(440, y, "w", 40)
    s.text(460, y - 10, "R11 1 kΩ", "middle", "pin")
    s.line(480, y, 688, y)
    s.dot(640, y)
    s.res_v(640, y - 30, "w", 30)
    s.text(632, y - 10, "R12 10 kΩ", "end", "pin")
    s.circle(700, y, 17, "comp")
    s.line(688, y - 9, 688, y + 9, "comp-l")
    s.line(688, y - 4, 712, y - 16, "comp-l")
    s.line(688, y + 4, 712, y + 16, "comp-l")
    s.add(f'<polygon points="694,{y-5} 701,{y-12} 703,{y-6}" class="arrow"/>')
    s.poly([(712, y - 16), (712, y - 30)], "pwr")
    s.line(640, y - 30, 712, y - 30, "pwr")
    s.text(676, y - 36, "3V3_A", "middle", "sm b pwrt")
    s.text(700, y + 34, "Q1 2N3906", "middle", "pin")
    s.poly([(712, y + 16), (712, y + 22), (740, y + 22), (740, y), (jx, y)])
    s.dot(820, y)
    s.res_v(820, y, "w", 26)
    s.gnd(820, y + 26)
    s.text(828, y + 18, "R13 1 kΩ", "start", "pin")
    # 3 SCL, 4 SDA
    for i, (gp, ref) in ((2, ("GP26 · pin 31 · SPI1 SCK", "R9 33 Ω")), (3, ("GP27 · pin 32 · SPI1 TX", "R10 33 Ω"))):
        y = ys[i]
        pico(y, gp)
        s.line(250, y, 700, y, "clk")
        s.res_h(700, y, "clk", 40)
        s.line(740, y, jx, y, "clk")
        s.text(720, y - 10, ref, "middle", "pin")
    # 5 RES
    y = ys[4]
    s.line(640, y, jx, y)
    pullup(640, y, "R3 10 kΩ")
    s.cap_v(760, y, "w", 28, "C13 1 µF")
    s.dot(760, y)
    # 6 DC
    pico(ys[5], "GP22 · pin 29")
    s.line(250, ys[5], jx, ys[5])
    # 9 A, 10 B
    for i, gp, rr, cc in ((8, "GP0 · pin 1", "R4 10 kΩ", "C14 10 nF"), (9, "GP1 · pin 2", "R5 10 kΩ", "C15 10 nF")):
        y = ys[i]
        pico(y, gp)
        s.line(250, y, jx, y)
        pullup(560 if i == 8 else 600, y, rr)
        s.dot(760 if i == 8 else 800, y)
        s.cap_v(760 if i == 8 else 800, y, "w", 28, cc)
    # 11 PUSH, 12 KO -> KEYS node on GP28
    y11, y12 = ys[10], ys[11]
    pico(y11, "GP28 · pin 34 · ADC2")
    s.line(250, y11, 700, y11)
    s.text(470, y11 - 8, "KEYS", "middle", "sm b")
    pullup(560, y11, "R8 10 kΩ")
    s.dot(380, y11)
    s.cap_v(380, y11, "w", 28, "C16 100 nF")
    s.dot(700, y11)
    s.res_h(740, y11, "w", 40)
    s.line(700, y11, 740, y11)
    s.line(780, y11, jx, y11)
    s.text(760, y11 - 10, "R6 10 kΩ", "middle", "pin")
    s.poly([(700, y11), (700, y12), (740, y12)])
    s.res_h(740, y12, "w", 40)
    s.line(780, y12, jx, y12)
    s.text(760, y12 + 20, "R7 33 kΩ", "middle", "pin")
    s.text(60, y12 + 44, "KEYS reads 3.30 V idle, 2.53 V KO, 1.65 V PUSH, 1.43 V both (switches close to the module's GND).",
           "start", "sm dim")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 4: power
# ---------------------------------------------------------------------------
def fig_power():
    s = Svg(1240, 420, "Power: 24 V from J33 through fuse F1 to the +24V rail, which feeds the amplifier through J38 and "
            "buck converter PS2. PS2 makes 5.15 V, filtered by L1 and fused by F2, for the +5V rail; U1 makes 3V3_A; "
            "D1 feeds the Pico VSYS.", 1000)
    yt, ym, yl, yv = 70, 170, 270, 360
    # J33
    s.rect(30, 52, 34, 64, "conn")
    s.text(47, 40, "J33", "middle", "sm b")
    s.text(26, yt + 4, "1", "end", "pin")
    s.text(26, 104, "2", "end", "pin")
    s.text(47, 136, "24 V in", "middle", "sm")
    s.line(64, yt, 90, yt, "pwr")
    s.line(64, 100, 80, 100)
    s.line(80, 100, 80, 112)
    s.gnd(80, 112)
    # F1
    s.line(90, yt, 98, yt, "pwr")
    s.rect(98, yt - 6, 34, 12, "comp")
    s.line(104, yt, 126, yt, "comp-l")
    s.line(132, yt, 180, yt, "pwr")
    s.text(115, yt - 14, "F1 5 A T", "middle", "pin")
    # +24V rail
    s.line(180, yt, 790, yt, "pwr")
    s.dot(210, yt, "dotp")
    s.cap_v(210, yt, "pwr", 40, "C21 470 µF 35 V", polar=True)
    s.text(796, yt - 6, "+24V → J38 amplifier power (A2)", "start", "sm b pwrt")
    s.text(796, yt + 12, "      → U7, K1 speaker relay (sheet 6)", "start", "sm pwrt")
    # PS2 buck
    s.dot(330, yt, "dotp")
    s.line(330, yt, 330, ym, "pwr")
    s.rect(300, ym - 22, 100, 48, "ic", 3)
    s.text(350, ym - 30, "PS2 buck (LM2596)", "middle", "sm b")
    s.text(306, ym + 4, "IN", "start", "pin")
    s.text(394, ym + 4, "OUT", "end", "pin")
    s.text(350, ym + 20, "GND", "middle", "pin")
    s.line(350, ym + 26, 350, ym + 38)
    s.gnd(350, ym + 38)
    s.text(350, ym + 58, "set to 5.15 V", "middle", "sm dim")
    # L1
    s.line(400, ym, 430, ym, "pwr")
    s.add(f'<path d="M430,{ym} a6,6 0 0 1 12,0 a6,6 0 0 1 12,0 a6,6 0 0 1 12,0 a6,6 0 0 1 12,0" class="comp-l" fill="none"/>')
    s.text(454, ym - 14, "L1 22 µH", "middle", "pin")
    s.line(478, ym, 500, ym, "pwr")
    # F2
    s.rect(500, ym - 6, 34, 12, "comp")
    s.line(506, ym + 6, 528, ym - 6, "comp-l")
    s.text(517, ym - 14, "F2 1 A PPTC", "middle", "pin")
    s.line(534, ym, 790, ym, "pwr")
    s.dot(580, ym, "dotp")
    s.dot(640, ym, "dotp")
    s.cap_v(640, ym, "pwr", 40, "C1 470 µF", polar=True)
    s.text(796, ym + 4, "+5V → J9–J16 pin 6 (ADC 5V), J17–J24 pin 6 (DAC VIN)", "start", "sm b pwrt")
    # 3V3_A
    s.line(580, ym, 580, yv, "pwr")
    s.dot(580, yl, "dotp")
    s.line(580, yl, 700, yl, "pwr")
    s.dot(620, yl, "dotp")
    s.cap_v(620, yl, "pwr", 36, "C2 10 µF", polar=True)
    s.rect(700, yl - 22, 84, 48, "ic", 3)
    s.text(742, yl - 30, "U1 LD1117V33", "middle", "sm b")
    s.text(706, yl + 4, "IN", "start", "pin")
    s.text(778, yl + 4, "OUT", "end", "pin")
    s.text(742, yl + 20, "GND", "middle", "pin")
    s.line(742, yl + 26, 742, yl + 38)
    s.gnd(742, yl + 38)
    s.line(784, yl, 1030, yl, "pwr")
    for x, lbl, pol in ((805, "C3 10 µF", True), (885, "C11 100 nF", False), (965, "C4 47 µF", True)):
        s.dot(x, yl, "dotp")
        s.cap_v(x, yl, "pwr", 36, lbl, polar=pol)
    s.text(1036, yl + 4, "3V3_A → J1–J8 pin 1,", "start", "sm b pwrt")
    s.text(1036, yl + 22, "J9–J16 pin 5, U2–U6,", "start", "sm b pwrt")
    s.text(1036, yl + 40, "X1, J37, Q1, JP1/JP2", "start", "sm b pwrt")
    # VSYS
    s.line(580, yv, 640, yv, "pwr")
    s.add(f'<polygon points="640,{yv-8} 640,{yv+8} 660,{yv}" class="comp"/>')
    s.line(662, yv - 8, 662, yv + 8, "comp-l")
    s.line(662, yv, 720, yv, "pwr")
    s.text(650, yv - 14, "D1 1N5819", "middle", "pin")
    s.text(726, yv + 4, "Pico VSYS (pin 39)", "start", "sm b pwrt")
    s.text(40, yv + 40, "Ground: all returns meet at J33 pin 2. The amplifier's ground reaches the board only through J38 and the DAC 1 audio lead.",
           "start", "sm dim")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 6: speaker amplifier and relay
# ---------------------------------------------------------------------------
def fig_amp():
    s = Svg(1240, 470, "Speaker outputs: amplifier A2 is fed from DAC 1 and powered from J38. Its outputs reach the "
            "speakers through relay K1, which closes about one second after the 24 V supply is good and opens as soon "
            "as it falls below about 19 V. U7, an LM393, compares a delayed and an undelayed divider of the 24 V rail "
            "with a 5.1 V zener reference; its open-collector outputs drive Q2 and the relay coil.", 1000)
    rail = 60
    s.line(40, rail, 700, rail, "pwr")
    s.text(34, rail + 4, "+24V", "end", "sm b pwrt")
    # B divider (delay): R18 1M / R19 330k, C19
    xb, yb = 70, 320
    s.dot(xb, rail, "dotp")
    s.res_v(xb, rail, "w", yb - rail - 40)
    s.line(xb, yb - 40, xb, yb)
    s.text(xb + 8, 200, "R18 1 MΩ", "start", "pin")
    s.dot(xb, yb)
    s.res_v(xb, yb, "w", 40)
    s.gnd(xb, yb + 40)
    s.text(xb - 8, yb + 26, "R19 330 kΩ", "end", "pin")
    s.dot(150, yb)
    s.cap_v(150, yb, "w", 34, "C19 2.2 µF")
    s.line(xb, yb, 440, yb)
    s.text(250, yb - 8, "rises past 5.1 V after ≈ 1 s", "middle", "sm dim")
    # A divider (supply monitor): R14 100k / R15 33k, C18
    xa, ya = 260, 150
    s.dot(xa, rail, "dotp")
    s.res_v(xa, rail, "w", ya - rail)
    s.text(xa + 8, 106, "R14 100 kΩ", "start", "pin")
    s.dot(xa, ya)
    s.res_v(xa, ya, "w", 40)
    s.gnd(xa, ya + 40)
    s.text(xa - 8, ya + 26, "R15 33 kΩ", "end", "pin")
    s.dot(320, ya)
    s.cap_v(320, ya, "w", 34, "C18 100 nF")
    s.line(xa, ya, 440, ya)
    # comparators
    for (yy, name) in ((ya, "U7A"), (yb, "U7B")):
        s.add(f'<polygon points="440,{yy-20} 440,{yy+40} 500,{yy+10}" class="comp"/>')
        s.text(446, yy + 4, "+", "start", "sm b")
        s.text(446, yy + 24, "−", "start", "sm b")
        s.text(470, yy - 26, name + " LM393", "middle", "pin")
        s.line(420, yy + 20, 440, yy + 20)
        s.text(416, yy + 24, "VREF", "end", "sm b")
    # hysteresis R16 from output node to A+
    s.dot(400, ya)
    s.poly([(400, ya), (400, ya - 44), (410, ya - 44)])
    s.res_h(410, ya - 44, "w", 40)
    s.poly([(450, ya - 44), (540, ya - 44), (540, ya + 10)])
    s.text(430, ya - 54, "R16 1 MΩ", "middle", "pin")
    # wired-AND outputs
    s.line(500, ya + 10, 580, ya + 10)
    s.dot(540, ya + 10)
    s.line(500, yb + 10, 580, yb + 10)
    s.line(580, ya + 10, 580, yb + 10)
    s.dot(580, ya + 10)
    # R20 pull-up
    s.dot(580, rail, "dotp")
    s.res_v(580, rail, "w", ya + 10 - rail)
    s.text(588, 110, "R20 10 kΩ", "start", "pin")
    # R21 to Q2 base
    yq = 240
    s.dot(580, yq)
    s.line(580, yq, 600, yq)
    s.res_h(600, yq, "w", 40)
    s.text(620, yq - 10, "R21 22 kΩ", "middle", "pin")
    s.line(640, yq, 668, yq)
    s.circle(680, yq, 17, "comp")
    s.line(668, yq - 9, 668, yq + 9, "comp-l")
    s.line(668, yq - 4, 692, yq - 16, "comp-l")
    s.line(668, yq + 4, 692, yq + 16, "comp-l")
    s.add(f'<polygon points="692,{yq+16} 684,{yq+15} 689,{yq+9}" class="arrow"/>')
    s.text(706, yq + 36, "Q2 BC337", "start", "pin")
    s.line(692, yq + 16, 692, yq + 40)
    s.gnd(692, yq + 40)
    # relay coil + D4
    s.dot(692, rail, "dotp")
    s.line(692, rail, 692, 110)
    s.rect(680, 110, 24, 60, "comp")
    s.line(680, 110, 704, 170, "comp-l")
    s.text(712, 126, "K1 coil", "start", "sm b")
    s.line(692, 170, 692, yq - 16)
    s.dot(692, 190)
    s.poly([(692, 190), (644, 190), (644, 152)])
    s.add('<polygon points="636,152 652,152 644,132" class="comp"/>')
    s.line(636, 130, 652, 130, "comp-l")
    s.poly([(644, 130), (644, 90), (692, 90)])
    s.dot(692, 90)
    s.text(636, 176, "D4 1N4148", "end", "pin")
    # VREF: R17 from +24V, D3 to GND (drawn with a net label to avoid crossings)
    xz, yz = 370, 240
    s.text(xz, yz - 46, "+24V", "middle", "sm b pwrt")
    s.line(xz - 10, yz - 40, xz + 10, yz - 40, "pwr")
    s.res_v(xz, yz - 40, "w", 40)
    s.text(xz - 8, yz - 16, "R17 10 kΩ", "end", "pin")
    s.dot(xz, yz)
    s.add(f'<polygon points="{xz-8},{yz+20} {xz+8},{yz+20} {xz},{yz}" class="comp"/>')
    s.line(xz - 8, yz, xz + 8, yz, "comp-l")
    s.line(xz, yz + 20, xz, yz + 36)
    s.gnd(xz, yz + 36)
    s.text(xz - 12, yz + 16, "D3 5.1 V", "end", "pin")
    s.line(xz, yz, xz + 24, yz)
    s.text(xz + 28, yz + 4, "VREF", "start", "sm b")
    s.text(470, 410, "U7: pin 8 to +24V, pin 4 to GND, C20 100 nF across them.", "middle", "sm dim")
    s.text(470, 430, "Relay closes ≈ 1 s after power-up; opens below ≈ 19.4 V (re-arms above ≈ 21 V).", "middle", "sm dim")

    # amplifier and speaker switching
    ax, ay = 880, 230
    s.rect(ax, ay, 130, 150, "blk-p", 4)
    s.text(ax + 65, ay + 22, "A2 TPA3118", "middle", "sm b")
    s.text(ax + 65, ay + 40, "2 × 30 W, gain 20 dB", "middle", "sm")
    s.text(ax + 6, ay + 76, "IN L G R", "start", "pin")
    s.line(ax - 30, ay + 72, ax, ay + 72)
    s.text(ax - 34, ay + 66, "W54 ← Out 1/2 sockets", "end", "sm")
    s.text(ax - 34, ay + 84, "(in parallel, DAC 1)", "end", "sm dim")
    s.text(ax + 6, ay + 132, "PVCC", "start", "pin")
    s.line(ax + 40, ay + 150, ax + 40, ay + 176, "pwr")
    s.text(ax + 40, ay + 192, "W52 ← J38 +24V, GND", "middle", "sm pwrt")
    outs = [("L+", ay + 30, True), ("L−", ay + 58, False), ("R+", ay + 98, True), ("R−", ay + 126, False)]
    jx, kx, sx = 1030, 1080, 1190
    s.rect(jx, ay + 16, 14, 124, "conn")
    s.text(jx + 7, ay + 6, "J39", "middle", "sm b")
    s.rect(sx, ay + 16, 14, 124, "conn")
    s.text(sx + 7, ay + 6, "J40", "middle", "sm b")
    for lbl, y, switched in outs:
        s.line(ax + 130, y, jx, y)
        s.text(ax + 124, y + 4, lbl, "end", "pin")
        if switched:
            s.line(jx + 14, y, kx, y)
            s.dot(kx, y)
            s.line(kx, y, kx + 44, y - 14, "comp-l")
            s.dot(kx + 50, y)
            s.line(kx + 50, y, sx, y)
        else:
            s.line(jx + 14, y, sx, y)
        s.text(sx + 20, y + 4, lbl, "start", "sm")
    s.text(kx + 25, ay - 2, "K1", "middle", "sm b")
    s.add(f'<line x1="{kx+22}" y1="{ay+10}" x2="{kx+22}" y2="{ay+100}" class="w dash"/>')
    s.add(f'<polyline points="704,150 860,150 860,200 {kx+22},200 {kx+22},{ay+10}" class="w dash" fill="none"/>')
    s.text(sx + 7, ay + 160, "speakers", "middle", "sm")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 5: audio lead
# ---------------------------------------------------------------------------
def fig_audio():
    s = Svg(560, 190, "Audio lead: XH-3 pin 1 L to the tip of the white socket, pin 3 R to the tip of the red "
            "socket, pin 2 G to both sleeves.")
    s.rect(30, 40, 46, 110, "box", 3)
    s.text(53, 30, "XH-3 housing", "middle", "sm b")
    ys = (66, 96, 126)
    for y, lbl in zip(ys, ("1 L", "2 G", "3 R")):
        s.text(38, y + 4, lbl, "start", "sm")
    # sockets
    s.circle(420, 62, 26, "rcaL")
    s.circle(420, 62, 6, "dot")
    s.circle(420, 136, 26, "rcaR")
    s.circle(420, 136, 6, "dot")
    s.text(462, 58, "left, white", "start", "sm")
    s.text(462, 74, "tip = L", "start", "sm dim")
    s.text(462, 132, "right, red", "start", "sm")
    s.text(462, 148, "tip = R", "start", "sm dim")
    s.poly([(76, 66), (300, 66), (300, 62), (414, 62)])
    s.poly([(76, 126), (300, 126), (300, 136), (414, 136)])
    s.poly([(76, 96), (250, 96)])
    s.dot(250, 96)
    s.poly([(250, 96), (250, 84), (360, 84), (400, 78)])
    s.poly([(250, 96), (250, 112), (360, 112), (400, 118)])
    s.text(330, 106, "G to both sleeves", "middle", "sm")
    return s.svg()


# ---------------------------------------------------------------------------
# Page
# ---------------------------------------------------------------------------
def pin_table(title, sub, rows):
    body = "".join(f"<tr><td class=n>{p}</td><td>{e(m)}</td><td>{e(c)}</td></tr>" for p, m, c in rows)
    return (f'<div class="pt"><h3>{e(title)}</h3><p class="sub">{e(sub)}</p>'
            f'<table class="stack"><thead><tr><th>Pin</th><th>Module</th><th>Main board</th></tr></thead>'
            f"<tbody>{body}</tbody></table></div>")


def misc_table():
    body = "".join(f"<tr><td>{e(c)}</td><td class=n>{p}</td><td>{e(sg)}</td><td>{e(cn)}</td></tr>"
                   for c, p, sg, cn in MISC)
    return ('<table class="stack"><thead><tr><th>Connector</th><th>Pin</th><th>Signal</th><th>Connection</th>'
            f"</tr></thead><tbody>{body}</tbody></table>")


def bom_csv():
    buf = io.StringIO()
    w = csv.writer(buf, lineterminator="\n")
    w.writerow(["Group", "Reference", "Qty", "Description", "Example part", "Notes"])
    for row in BOM:
        w.writerow(row)
    return buf.getvalue()


def bom_table():
    out, group = [], None
    for g, ref, q, d, ex, notes in BOM:
        if g != group:
            out.append(f'<tr class="grp"><th colspan="5">{e(g)}</th></tr>')
            group = g
        out.append(f"<tr><td>{e(ref)}</td><td class=n>{q}</td><td>{e(d)}</td><td>{e(ex)}</td><td>{e(notes)}</td></tr>")
    return ('<table class="bom stack"><thead><tr><th>Ref</th><th>Qty</th><th>Description</th><th>Example part</th>'
            f'<th>Notes</th></tr></thead><tbody>{"".join(out)}</tbody></table>')


def power_table():
    five, mixer24, total = supply_ma()
    rows = "".join(f"<tr><td>{e(l)}</td><td>{e(r)}</td><td class=n>≈ {mA}</td></tr>" for l, r, mA in POWER)
    return ('<table><thead><tr><th>Load</th><th>Rail</th><th class=n>mA</th></tr></thead>'
            f'<tbody>{rows}<tr class="tot"><td>Mixer total on +5V</td><td>+5V</td><td class=n>≈ {five}</td></tr>'
            f'<tr><td>Mixer through PS2 (85 % efficient)</td><td>+24V</td><td class=n>≈ {mixer24}</td></tr>'
            f'<tr><td>Amplifier A2, both channels at full power (sine, 8 Ω)</td><td>+24V</td><td class=n>≈ {AMP_MA}</td></tr>'
            f'<tr><td>K1 relay coil and its timer</td><td>+24V</td><td class=n>≈ {RELAY_MA}</td></tr>'
            f'<tr class="tot"><td>Total from the 24 V supply</td><td>+24V</td><td class=n>≈ {total}</td></tr>'
            "</tbody></table>")


CSS = """
/* VOICE  work: a build document for one person at a bench
   IDEA   an engineering drawing set: numbered sheets, nets in ink, clocks in red, power in blue
   PICTURE the wiring overview first, then the clock tree that the whole design hangs on
   COLOUR white sheet, black ink, signal red for clock nets, blue for power; same at night on graphite
   TYPE   IBM Plex Sans for text, IBM Plex Sans Condensed on the drawings
   LAYOUT title and key figures across the top, full-width sheets below, tables in a two-column grid */
:root{color-scheme:light dark;--bg:light-dark(#ffffff,#121417);--ink:light-dark(#16181b,#e9e9e6);--dim:light-dark(#5d636b,#9aa1a9);--rule:light-dark(#dcdcd8,#2d3137);--panel:light-dark(#f4f3f0,#1b1e23);--clk:light-dark(#cf3a10,#ff7d54);--pwr:light-dark(#1554c0,#7eaaff);--clkbg:light-dark(#fdeee8,#2a1a14);--pwrbg:light-dark(#eaf0fc,#151e2e)}
:root[data-theme=light]{color-scheme:light}
:root[data-theme=dark]{color-scheme:dark}
*{box-sizing:border-box;min-width:0}
html{scroll-padding-top:64px}
body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.55 "IBM Plex Sans",system-ui,sans-serif;overflow-x:clip}
.band{padding:clamp(24px,3.5vw,52px) max(4vw,16px)}
.wrap{max-width:1240px;margin:0 auto}
h1{font-size:clamp(32px,4.4vw,48px);line-height:1.05;letter-spacing:-.02em;margin:0 0 12px;text-wrap:balance}
h2{font-size:26px;line-height:1.15;letter-spacing:-.01em;margin:0 0 8px;text-wrap:balance}
h3{font-size:17px;margin:0 0 2px}
p{margin:0 0 12px;max-width:72ch}
.lead{font-size:18px;max-width:64ch}
.figs{display:grid;grid-template-columns:repeat(auto-fit,minmax(10em,1fr));gap:0;border-top:2px solid var(--ink);margin-top:22px}
.figs div{padding:12px 16px 4px 0;border-right:1px solid var(--rule)}
.figs div:last-child{border-right:0}
.figs b{display:block;font-size:clamp(24px,3vw,32px);line-height:1.1;white-space:nowrap}
.figs span{color:var(--dim);font-size:14px}
nav.scroll{display:flex;gap:4px;overflow-x:auto;padding:10px max(4vw,16px);border-block:1px solid var(--rule);background:var(--bg)}
nav a{flex:none;color:var(--ink);text-decoration:none;padding:10px 12px;border-radius:6px;font-size:15px}
nav a:hover,nav a:focus-visible{background:var(--panel);outline:none}
@media(min-width:900px){nav.scroll{position:sticky;top:0;z-index:2}}
section{border-bottom:1px solid var(--rule)}
.sheet{display:flex;justify-content:space-between;align-items:baseline;gap:16px;flex-wrap:wrap;margin-bottom:6px}
.sheet small{color:var(--dim);font-size:14px;white-space:nowrap}
figure{margin:18px 0 0}
figcaption{color:var(--dim);font-size:14px;margin-top:10px;max-width:90ch}
.scroll{overflow-x:auto}
.draw{border:1px solid var(--rule);border-radius:8px;padding:8px;background:var(--bg)}
.draw svg{display:block;width:100%;height:auto}
svg text{font-family:"IBM Plex Sans Condensed","Arial Narrow",sans-serif;font-size:13px;fill:var(--ink);paint-order:stroke;stroke:var(--bg);stroke-width:3px;stroke-linejoin:round}
svg text.sm{font-size:12.5px}
svg text.pin{font-size:11px;fill:var(--dim)}
svg text.b{font-weight:600}
svg text.hd{font-size:14px;font-weight:600}
svg text.dim{fill:var(--dim)}
svg text.clkt{fill:var(--clk)}
svg text.pwrt{fill:var(--pwr)}
svg .w{stroke:var(--ink);stroke-width:1.4;fill:none}
svg .clk{stroke:var(--clk);stroke-width:1.8;fill:none}
svg .pwr{stroke:var(--pwr);stroke-width:1.8;fill:none}
svg .dash{stroke-dasharray:6 4}
svg .comp{fill:var(--bg);stroke:var(--ink);stroke-width:1.4}
svg .comp-l{stroke:var(--ink);stroke-width:1.8}
svg .arrow{fill:var(--clk);stroke:none}
svg .dot{fill:var(--ink)}
svg .dotc{fill:var(--clk)}
svg .dotp{fill:var(--pwr)}
svg .box,svg .mod{fill:var(--panel);stroke:var(--ink);stroke-width:1.2}
svg .mod-m{fill:var(--clkbg);stroke:var(--clk);stroke-width:1.8}
svg .board{fill:none;stroke:var(--ink);stroke-width:2}
svg .blk{fill:var(--panel);stroke:var(--ink);stroke-width:1.2}
svg .blk-c{fill:var(--clkbg);stroke:var(--clk);stroke-width:1.2}
svg .blk-p{fill:var(--pwrbg);stroke:var(--pwr);stroke-width:1.2}
svg .ic{fill:none;stroke:var(--ink);stroke-width:1.2;stroke-dasharray:3 3}
svg .conn{fill:var(--ink);stroke:none}
svg .port{fill:var(--ink)}
svg .rcaL{fill:var(--bg);stroke:var(--ink);stroke-width:3}
svg .rcaR{fill:var(--bg);stroke:#d42a2a;stroke-width:3}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,520px),1fr));gap:28px 36px;margin-top:18px}
table{border-collapse:collapse;width:100%;font-size:15px}
th,td{text-align:left;padding:7px 10px 7px 0;border-bottom:1px solid var(--rule);vertical-align:top}
thead th{border-bottom:2px solid var(--ink);font-size:14px}
td.n,th.n{text-align:right;white-space:nowrap;font-variant-numeric:tabular-nums;padding-right:14px}
.pt .sub{color:var(--dim);font-size:14px;margin-bottom:6px}
.bom tr.grp th{padding-top:18px;font-size:15px;border-bottom:2px solid var(--ink)}
tr.tot td{font-weight:600;border-top:2px solid var(--ink)}
.notes{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,340px),1fr));gap:18px 36px;margin-top:14px;padding:0;list-style:none}
.notes li{border-top:2px solid var(--ink);padding-top:10px}
.notes b{display:block;margin-bottom:4px}
.tools{display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin:10px 0 4px}
button{font:inherit;font-size:15px;min-height:44px;padding:0 18px;border-radius:6px;border:1.5px solid var(--ink);background:var(--ink);color:var(--bg);cursor:pointer}
button:focus-visible{outline:3px solid var(--clk);outline-offset:2px}
#copied{color:var(--dim);font-size:14px}
code{font-size:14px;overflow-wrap:anywhere}
.hint{display:none;color:var(--dim);font-size:14px;margin:14px 0 0}
@media(max-width:700px){.hint{display:block}}
@media(max-width:600px){table{font-size:13px}th,td{padding:6px 4px}.stack thead{display:none}.stack tr{display:grid;padding-block:8px;border-bottom:1px solid var(--rule)}.stack td{display:flex;justify-content:space-between;gap:12px;border:0;padding:2px 0;text-align:right}.stack td::before{content:attr(data-l);color:var(--dim);text-align:left}.stack td.n{padding-right:0}.bom tr.grp{display:block}.figs div{border-right:0}}
"""


def page():
    n_cables = sum(q for g, ref, q, *_ in BOM if ref.startswith("W"))
    total_ma = supply_ma()[2]
    csv_text = bom_csv()
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Pico Mixer hardware</title>
<meta name="claude:search" content="Wiring diagrams and bill of materials for a 16-input, 16-output audio mixer built from a Raspberry Pi Pico 2 W, eight PCM1808 ADC modules, eight PCM5102A DAC modules and a front-panel ST7789 display with rotary encoder. Schematic-style sheets show the system wiring, clock distribution, Pico pin connections, power supply and front panel, followed by connector pinout tables and a grouped parts list. Also called a circuit diagram, schematic or BOM.">
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link href="https://fonts.googleapis.com/css2?family=IBM+Plex+Sans+Condensed:wght@400;600&family=IBM+Plex+Sans:wght@400;600&display=swap" rel="stylesheet">
<style>{CSS}</style>
<script>new MutationObserver(()=>{{for(const c of document.querySelectorAll('.stack td:not([data-l])')){{let i=0,p=c;while(p=p.previousElementSibling)i+=p.colSpan;const h=c.closest('table').tHead;c.dataset.l=h?.rows[0].cells[i]?.textContent||''}}}}).observe(document,{{childList:true,subtree:true}})</script>
</head>
<body>
<header class="band"><div class="wrap">
<h1>Pico Mixer hardware</h1>
<p class="lead">One main board carries the Pico 2 W, the clock buffers and the power supply. Eight PCM1808 and eight PCM5102A modules plug into it with JST XH cables, and each module's audio lead is wired straight to a pair of RCA sockets. ADC 1 generates the clocks for everything, a display with a rotary encoder on the front panel runs the menus, and a 2 × 30 W amplifier on DAC 1 drives a pair of speakers from the same 24 V supply.</p>
<div class="figs">
<div><b>16 in · 16 out</b><span>8 PCM1808, 8 PCM5102A</span></div>
<div><b>2 × 30 W</b><span>speakers, alongside Out 1/2</span></div>
<div><b>ADC 1</b><span>clock master, 24.576 MHz SCKI</span></div>
<div><b>{n_cables} cables</b><span>JST XH, straight through</span></div>
<div><b>≈ {total_ma / 1000:.1f} A</b><span>at full power, from a 24 V 4 A supply</span></div>
</div>
<p class="hint">The drawings are full-size sheets: scroll each one sideways.</p>
</div></header>
<nav class="scroll" aria-label="Sections">
<a href="#overview">Overview</a><a href="#clocks">Clocks</a><a href="#pico">Pico</a><a href="#power">Power</a><a href="#panel">Front panel</a><a href="#amp">Speakers</a><a href="#cables">Cables</a><a href="#build">Build notes</a><a href="#bom">BOM</a>
</nav>

<section id="overview" class="band"><div class="wrap">
<div class="sheet"><h2>Every module connects to the main board with two 6-way cables</h2><small>Sheet 1 of 6</small></div>
<p>The data cable carries clocks, audio data and the logic supply. The config cable sets the module's strap pins from the main board, and on the ADCs it also carries 5 V. Audio never passes through the main board.</p>
<figure><div class="scroll draw">{fig_overview()}</div>
<figcaption>Solid line: data cable (J1–J8, J17–J24). Dashed line: config cable (J9–J16, J25–J32). Red: the cable carries clocks. ADC 1's data cable carries BCK and LRCK <em>out</em> of the module; every other module receives them.</figcaption></figure>
</div></section>

<section id="clocks" class="band"><div class="wrap">
<div class="sheet"><h2>Each converter gets its own buffered copy of every clock</h2><small>Sheet 2 of 6</small></div>
<p>X1 drives all eight inputs of U2, giving one SCKI output per ADC. ADC 1 drives one buffer channel each for BCK and LRCK. That channel's output (BCK_INT, LRCK_INT) feeds the other buffer inputs and the Pico. Every other output drives one cable through 47 Ω, so no converter output ever drives more than one input.</p>
<figure><div class="scroll draw">{fig_clocks()}</div>
<figcaption>Small numbers are 74LVC245A pin numbers: inputs A1–A8 on pins 2–9, outputs B1–B8 on pins 18–11. Series resistors are 47 Ω: RN1–RN2 on U2, RN3–RN4 on U3, RN5–RN6 on U4, RN7–RN8 on U5, RN9–RN10 on U6 (4 resistors per network, in channel order). Every buffer has <b>pin 1 (DIR) tied to 3V3_A</b>, pin 19 (OE) and pin 10 to GND, pin 20 to 3V3_A, and 100 nF from pin 20 to pin 10.</figcaption></figure>
</div></section>

<section id="pico" class="band"><div class="wrap">
<div class="sheet"><h2>The Pico reads 8 ADC lines and drives 8 DAC lines</h2><small>Sheet 3 of 6</small></div>
<p>Pin numbers are the Pico's physical pins, top view with USB at the top. ADC data lines connect directly; the firmware enables the internal pull-ups and uses them to detect missing ADC boards. DAC data lines go through RN11 (GP12–GP15) and RN12 (GP16–GP19).</p>
<figure><div class="scroll draw">{fig_pico()}</div>
<figcaption>A plain Pico 2 (no WiFi or Bluetooth) has the same pinout and plugs into the same socket; build the firmware with <code>-DPICO_BOARD=pico2</code>. XSMT is shared by all eight DACs. R1 and C17 hold them muted for about 120 ms after power-up; by then the firmware is already fading the audio in from silence. D2 empties C17 as the supply falls, so the DACs mute before they lose power. GP21, which used to drive XSMT, now dims the display.</figcaption></figure>
</div></section>

<section id="power" class="band"><div class="wrap">
<div class="sheet"><h2>One 24 V supply feeds the amplifier and, through a buck converter, the mixer</h2><small>Sheet 4 of 6</small></div>
<figure><div class="scroll draw">{fig_power()}</div>
<figcaption>PS2 is a ready-made buck module; L1 and C1 filter its 150 kHz ripple off the +5V rail. D1 lets the Pico take power from USB or the +5V rail, whichever is higher. With only USB connected, the Pico runs but the converters are unpowered; the firmware then reports clock=MISSING.</figcaption></figure>
<div class="grid"><div><h3>Power budget</h3><p class="sub" style="color:var(--dim);font-size:14px">Estimates from typical datasheet figures; measure on first power-up.</p>{power_table()}
</div>
<div><h3>Supply, fuses and regulators</h3><p>The amplifier's figure is continuous full power on both channels; music averages far less, so a 24 V 4 A supply has ample margin. F1 protects the 24 V wiring; F2 protects the mixer's +5V wiring if a cable is plugged in shorted.</p><p>Set PS2 to 5.15 V with nothing connected to its output. That covers F2's drop (up to about 0.2 V; F2 can be an MF-R110 or an RXEF100) and keeps the PCM1808 analogue supply above its 4.5 V minimum. Check +5V at the furthest ADC config connector with everything running.</p><p>U1 dissipates about (5.15 − 3.3) V × 145 mA ≈ 0.27 W, about a 15 °C rise in free air, so it needs no heatsink.</p></div>
</div>
</div></section>

<section id="panel" class="band"><div class="wrap">
<div class="sheet"><h2>The display and encoder need seven Pico pins</h2><small>Sheet 5 of 6</small></div>
<p>The front panel is a 2.4-inch ST7789 TFT (320 × 240) and EC11 encoder module on one 12-way cable. Its chip select is tied low and its reset comes from an RC on the main board, so the display uses SPI clock, SPI data, DC and a PWM pin that dims the backlight through Q1. The encoder's push (select) and the KO key (back) share one ADC pin on a resistor ladder. The encoder takes over GP0 and GP1, so the firmware's console moves from the debug UART to USB.</p>
<figure><div class="scroll draw">{fig_panel()}</div>
<figcaption>Red: SPI at 37.5 MHz, kept under 30 cm. The firmware drives the display in SPI mode 3, which an ST7789 needs when CS is held low. A <a href="https://claude.ai/artifact/9xQqh2L7WyJFeVWLXmJyVz">browser emulator</a> of the menu runs the firmware's own UI code.</figcaption></figure>
<div style="margin-top:22px">{pin_table("Front panel · J37 ↔ module P4", "Module header: GND, VCC, SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, KO", PANEL)}</div>
</div></section>

<section id="amp" class="band"><div class="wrap">
<div class="sheet"><h2>The speakers connect a second after the power is good</h2><small>Sheet 6 of 6</small></div>
<p>DAC 1 (Out 1/2, named Amp L and Amp R in the mixer) feeds both its RCA line outputs and, in parallel, a TPA3118 stereo amplifier board: W54 runs from the back of the Out 1/2 sockets to the amplifier's input. The PCM5102A drives both easily. The board's mute pins aren't accessible, so relay K1 disconnects the speakers instead. U7 closes it about a second after the 24 V supply comes up, when the DACs and the amplifier have settled, and opens it as soon as the supply starts to fall, before the amplifier loses power. It needs no Pico pin. A ready-made speaker-protection board wouldn't work here: the amplifier's bridged outputs sit at 12 V, which such boards read as a DC fault.</p>
<figure><div class="scroll draw">{fig_amp()}</div>
<figcaption>K1 breaks the + side of each speaker; that is enough, since each speaker is driven only between its own + and − terminals. The firmware limits Out 1/2 to −3 dBFS by default (<code>out 1 limit</code>, the front panel's Limit row, or the web page), which keeps the amplifier just below clipping at 20 dB gain. The line output and the amplifier share that level and limit; for independent control, feed the amplifier from another DAC pair instead.</figcaption></figure>
</div></section>

<section id="cables" class="band"><div class="wrap">
<div class="sheet"><h2>Cables are straight through: pin 1 to pin 1</h2><small>Pinouts</small></div>
<p>Each JST XH header's pin 1 is the first pin in the module's own header order, so one straight cable fits every position. For module n, the data cable goes to Jn (ADC) or J(16+n) (DAC), and the config cable to J(8+n) or J(24+n).</p>
<div class="grid">
{pin_table("ADC data · J1–J8 ↔ module P1", "Module header: 3.3V, GND, SCK, LRC, OUT, BCK", ADC_DATA)}
{pin_table("ADC config · J9–J16 ↔ module P2", "Module header: PMT, MD1, MD0, GND, 3.3V, 5V", ADC_CFG)}
{pin_table("DAC data · J17–J24 ↔ module P1", "Module header: SCK, BCK, DIN, LCK, GND, VIN", DAC_DATA)}
{pin_table("DAC config · J25–J32 ↔ module P2", "Module header: A3V3, AGND, FMT, XSMT, DEMP, FLT", DAC_CFG)}
<div class="pt"><h3>Audio lead · module P3 → RCA sockets</h3><p class="sub">Module header: L, G, R. Same lead for inputs and outputs.</p>
<div class="scroll draw" style="max-width:560px">{fig_audio()}</div>
<table class="stack" style="margin-top:10px"><thead><tr><th>Pin</th><th>Module</th><th>RCA</th></tr></thead><tbody>
{"".join(f"<tr><td class=n>{p}</td><td>{e(m)}</td><td>{e(c)}</td></tr>" for p, m, c in AUDIO)}</tbody></table></div>
<div class="pt"><h3>Other main-board connectors</h3><p class="sub">Power, IR, amplifier, speakers and ADC 1 mode jumpers. The front-panel connector J37 is on sheet 5.</p>{misc_table()}</div>
</div>
</div></section>

<section id="build" class="band"><div class="wrap">
<div class="sheet"><h2>Check these before power-up</h2><small>Build notes</small></div>
<ul class="notes">
<li><b>DIR to 3V3_A on every buffer</b>U2–U6 are 74LVC245A bus transceivers. Pin 1 (DIR) must be high so data flows from the A pins (2–9) to the B pins (18–11). If DIR is low, the cable side drives back into the oscillator and ADC 1, and outputs fight. Check it with a meter before fitting the chips.</li>
<li><b>Check ADC 1's mode pins</b>JP1 and JP2 set ADC 1's MD0 and MD1. The fitted default (MD1 = 0, MD0 = 1) assumes that is "master, 512 fs". Confirm this in the PCM1808 datasheet's mode table and move the jumpers if it differs. ADC 2–8 must be slaves (MD1 = MD0 = 0).</li>
<li><b>Clear the DAC solder bridges</b>Many PCM5102A boards have solder-bridge pads on the back that tie FMT, XSMT, DEMP or FLT high or low. Leave them open: the config cable sets those pins, and a bridged XSMT would defeat the mute. Leave A3V3 unconnected.</li>
<li><b>XH on 0.1 inch holes</b>JST XH has a 2.50 mm pitch and the module headers 2.54 mm. Across six pins that is 0.2 mm, which fits the module holes. Solder each XH header with pin 1 at the first-listed pin.</li>
<li><b>Buy same-side cables</b>Pre-made XH cables come as same-side (pin 1 to pin 1) or reversed. These must all be same-side. Crimping your own needs 64 XHP-6, 17 XHP-3 and 2 XHP-12 housings and about 470 SXH-001T-P0.6 contacts.</li>
<li><b>Input level</b>The PCM1808 reaches full scale at about 1 V rms (0.6 × VCC peak to peak). Consumer line level (0.3 V rms) has plenty of headroom, but a 2 V rms CD player or DAC will clip: turn it down or fit an attenuator. The PCM5102A outputs up to 2.1 V rms.</li>
<li><b>Amplifier gain and level</b>Set the TPA3118 board to its lowest gain, 20 dB, if it has a jumper or gain resistors. At 20 dB the amplifier reaches full power just below the DAC's full scale, and the default −3 dBFS limit on Out 1/2 keeps it out of clipping. If the board is fixed at 26 dB, set <code>out 1 limit -9</code> and <code>out 2 limit -9</code>. The limit also applies to the Out 1/2 line sockets, which then peak about 3 dB (or 9 dB) below the other outputs.</li>
<li><b>Speaker wiring</b>The amplifier's outputs are bridged: both terminals of each channel carry signal. Never connect a speaker − to GND, to the case or to the other channel's −. Use binding posts insulated from a metal panel. 4 Ω or 8 Ω speakers both work; at 4 Ω the board may reach its thermal limit on long, loud passages.</li>
<li><b>Before connecting speakers</b>Power up with a meter across J40.1–J40.2 set to continuity: it should open, then close about a second later. Unplug the supply: it should open at once. Set PS2 to 5.15 V before connecting it to the board.</li>
<li><b>Keep the amplifier away from the inputs</b>Mount A2 at the opposite end from the PCM1808 modules and the Pico's antenna, run W53 and the speaker wires straight out, and keep them away from the audio leads.</li>
<li><b>Front-panel keys and backlight</b>PUSH is the encoder's push switch (select) and KO the separate key (back); both close to the module's GND. Q1 drives BLK from 3V3_A, and R13 holds BLK low when Q1 is off, so dimming works whether the module's BLK pin feeds a transistor with its own pull-up or the LEDs directly.</li>
<li><b>XSMT no longer needs a Pico pin</b>R1, C17 and D2 un-mute the DACs about 120 ms after power-up and mute them as the supply falls. Leave any XSMT pull-up on the DAC modules open, as before.</li>
<li><b>Display orientation</b>If the picture is mirrored, upside down or in inverted colours, change <code>LCD_MADCTL</code> or <code>LCD_INVERT</code> in <code>src/board_config.h</code>. If turning the knob clockwise moves backwards, set <code>ENC_REVERSE</code>.</li>
<li><b>Grounding and layout</b>Use insulated RCA sockets so that audio grounds return only through the modules, and join the chassis to GND at the DC jack only. Keep data and config cables under about 30 cm and run them away from the audio leads.</li>
</ul>
</div></section>

<section id="bom" class="band"><div class="wrap">
<div class="sheet"><h2>Bill of materials</h2><small>{len(BOM)} lines · enclosure and fixings not included</small></div>
<div class="tools"><button id="copy" type="button">Copy BOM as CSV</button><span id="copied" aria-live="polite"></span></div>
<div class="scroll">{bom_table()}</div>
<p style="margin-top:12px;color:var(--dim);font-size:14px">"Example part" names a known part that fits; any equivalent will do. The same list is in <code>docs/hardware/bom.csv</code>.</p>
</div></section>
<textarea id="csv" hidden>{e(csv_text)}</textarea>
<script>{{
const btn=document.getElementById('copy'),msg=document.getElementById('copied'),src=document.getElementById('csv');
btn.addEventListener('click',async()=>{{try{{await navigator.clipboard.writeText(src.value);msg.textContent='Copied';}}catch(err){{msg.textContent='Copy was blocked by the browser';}}}});
}}</script>
</body>
</html>
"""


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    with open(os.path.join(OUT_DIR, "index.html"), "w", encoding="utf-8") as f:
        f.write(page())
    with open(os.path.join(OUT_DIR, "bom.csv"), "w", encoding="utf-8", newline="") as f:
        f.write(bom_csv())
    print("wrote", os.path.relpath(OUT_DIR, ROOT) + "/index.html and bom.csv")


if __name__ == "__main__":
    main()
