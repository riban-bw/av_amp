#!/usr/bin/env python3
"""Generate the riban AV Amp hardware document (wiring diagrams + BOM).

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
    (3, "SCK", "SCKI from U2 B1–B4 through RN1 (47 Ω)"),
    (4, "LRC", "LRCK from U3 B1–B4 through RN3 (47 Ω)"),
    (5, "OUT", "Pico GP(3+n): ADC 1 → GP4 … ADC 4 → GP7"),
    (6, "BCK", "BCK from U2 B5–B8 through RN2 (47 Ω)"),
]
ADC_CFG = [
    (1, "PMT (FMT)", "GND: I²S format"),
    (2, "MD1", "GND (every ADC is a slave)"),
    (3, "MD0", "GND"),
    (4, "GND", "GND"),
    (5, "3.3V", "3V3_A"),
    (6, "5V", "+5V (analogue supply)"),
]
DAC_DATA = [
    (1, "SCK", "GND: no system clock, PLL runs from BCK"),
    (2, "BCK", "BCK from U3 B5 through RN4 (47 Ω)"),
    (3, "DIN", "Pico GP8 through R22 (33 Ω)"),
    (4, "LCK", "LRCK from U3 B6 through RN4 (47 Ω)"),
    (5, "GND", "GND"),
    (6, "VIN", "+5V"),
]
# DACs 2 and 3 share one buffered BCK and one LRCK (U3 B7, B8; RN4's other two
# resistors), split at the resistor to J21 and J23.
DAC23_DATA = [
    (1, "SCK", "GND"),
    (2, "BCK", "BCK from U3 B7 through RN4 (47 Ω), shared by J21 and J23"),
    (3, "DIN", "DAC 2 (J21): Pico GP17 through R40 (33 Ω) · DAC 3 (J23): Pico GP12 through R41 (33 Ω)"),
    (4, "LCK", "LRCK from U3 B8 through RN4 (47 Ω), shared by J21 and J23"),
    (5, "GND", "GND"),
    (6, "VIN", "+5V"),
]
DAC_CFG = [
    (1, "A3V3", "not connected (module's own regulator output)"),
    (2, "AGND", "GND"),
    (3, "FMT", "GND: I²S format"),
    (4, "XSMT", "XSMT net, shared by all three DACs: R1 100 kΩ / C17 1 µF power-on delay, D2 discharge (low = soft mute)"),
    (5, "DEMP", "GND: de-emphasis off"),
    (6, "FLT", "GND: normal-latency filter"),
]
AUDIO = [
    (1, "L", "tip of the left RCA socket (white). DACs: front L, centre, surround L"),
    (2, "G", "sleeve of both RCA sockets"),
    (3, "R", "tip of the right RCA socket (red). DACs: front R, LFE, surround R"),
]
MISC = [  # connector, pin, signal, connection
    ("J11 power in", 1, "+24V", "DC jack centre pin (screw terminal, 18 AWG)"),
    ("J11 power in", 2, "GND", "DC jack sleeve"),
    ("J15 amp power", 1, "+24V", "A2 (front) VCC"),
    ("J15 amp power", 2, "GND", "A2 GND (the one beside VCC)"),
    ("J25 amp power", 1, "+24V", "A3 (centre, LFE) VCC"),
    ("J25 amp power", 2, "GND", "A3 GND"),
    ("J26 amp power", 1, "+24V", "A4 (surround) VCC"),
    ("J26 amp power", 2, "GND", "A4 GND"),
    ("J16 amp mute", 1, "AMP_MUTE", "A2 CS (the TPA3116D2's MUTE: high = outputs off, low = play)"),
    ("J16 amp mute", 2, "AMP_MUTE", "A3 CS"),
    ("J16 amp mute", 3, "AMP_MUTE", "A4 CS"),
    ("J16 amp mute", 4, "GND", "spare; the amplifiers share GND through their power leads"),
    ("J12 IR", 1, "OUT", "Pico GP20 (TSOP38238 pin 1)"),
    ("J12 IR", 2, "GND", "TSOP38238 pin 2"),
    ("J12 IR", 3, "VS", "3V3_IR: Pico 3V3 through R2 100 Ω, C12 4.7 µF to GND"),
    ("J18 S/PDIF receiver", 1, "+5V", "M7 power (W14). For a module without its own regulator use 3V3_A instead"),
    ("J18 S/PDIF receiver", 2, "GND", "M7 GND"),
    ("J18 S/PDIF receiver", 3, "SCKO", "M7 SCKO (256 fs) → R35 33 Ω → U5 1B (pin 3)"),
    ("J18 S/PDIF receiver", 4, "BCKO", "M7 BCKO (64 fs) → R36 33 Ω → U5 2B (pin 6)"),
    ("J18 S/PDIF receiver", 5, "LRCKO", "M7 LRCKO (fs) → R37 33 Ω → U5 3B (pin 10)"),
    ("J18 S/PDIF receiver", 6, "DATA", "M7 DOUT (24-bit I²S) → R38 33 Ω → Pico GP10"),
    ("J18 S/PDIF receiver", 7, "ERROR", "M7 ERROR (high = not locked) → Pico GP13"),
    ("J18 S/PDIF receiver", 8, "GND", "GND (the lead's second ground, beside the clocks)"),
    ("J20 ARC out", 1, "SIG", "HDMI pin 14 (J19.2) through C23 100 nF → W24 → ARC OUT RCA socket tip"),
    ("J20 ARC out", 2, "GND", "ARC OUT socket sleeve, lead screen"),
]

HDMI = [  # J19 pin, HDMI socket pin (on M9), main-board connection
    (1, "13 CEC", "R27 100 Ω → Pico GP11; R26 27 kΩ to 3V3_A through D5"),
    (2, "14 Utility (ARC)", "C23 100 nF → J20.1 → ARC OUT socket (patch it to M7's coax input)"),
    (3, "15 SCL", "M8 HV1; R28 2.2 kΩ to +5V_HDMI. M8 LV1 → Pico GP19 (I2C1 SCL)"),
    (4, "16 SDA", "M8 HV2; R29 2.2 kΩ to +5V_HDMI. M8 LV2 → Pico GP18 (I2C1 SDA)"),
    (5, "17 DDC/CEC GND", "GND"),
    (6, "18 +5V", "+5V_HDMI: +5V through F3 (0.1 A) and D6"),
    (7, "19 Hot plug", "not connected (the firmware finds the TV over DDC)"),
    (8, "shell, 2, 5, 8, 11", "GND (TMDS shields; TMDS pairs unused)"),
]

PANEL = [  # J14 pin, module pin, main-board connection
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
    (12, "BACK", "Back key: R7 33 kΩ to the KEYS node (Pico GP28)"),
]

BOM = [  # group, ref, qty, description, example part, notes
    ("Modules", "A1", 1, "Raspberry Pi Pico 2 W, or Pico 2 without wireless", "Raspberry Pi Pico 2 W / Pico 2", "Plugs into two 1×20 sockets on the main board. A plain Pico 2 needs the pico2 firmware build and has no WiFi, Bluetooth or web page"),
    ("Modules", "M1–M4", 4, "PCM1808 stereo ADC module", "PCM1808 breakout (6-pin data, 6-pin config, 3-pin audio)", "All slaves (MD1 = MD0 = GND): SCKI, BCK and LRCK come through U5 from the Pico or M7"),
    ("Modules", "M5, M10, M11", 3, "PCM5102A stereo DAC module", "PCM5102A breakout (6-pin data, 6-pin config, 3-pin audio)", "M5 front L/R, M10 centre/LFE, M11 surround L/R; each also feeds an amplifier. Clear any solder bridge that fixes FMT, XSMT, DEMP or FLT"),
    ("Modules", "A2, A3, A4", 3, "TPA3116D2 stereo class-D amplifier module, 2 × 50 W, 12–24 V, with a CS (shutdown) pin", "TPA3116D2 board, pins In-L, GND, In-R, SPL−, SPL+, SPR−, SPR+, VCC, GND, CS", "A2 front, A3 centre (left) and LFE (right), A4 surround. Each fed from its DAC's output sockets, in parallel with the line output. Set the gain to 20 dB if there is a jumper"),
    ("Modules", "PS2", 1, "Buck converter module, adjustable, 3 A", "LM2596 adjustable module", "24 V → 5.15 V for the main board and modules; set the voltage before connecting"),
    ("Modules", "M6", 1, "2.4 in 320 × 240 TFT (ST7789, SPI) with EC11 rotary encoder and key", "2.4 in TFT + EC11 combination module, 12-pin 0.1 in header", "Front panel: GND, VCC, SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, BACK"),
    ("Modules", "M7", 1, "S/PDIF receiver module, DIR9001, optical and coax inputs, I²S output with SCKO, BCKO, LRCKO, DATA and ERROR", "DIR9001 'SPDIF to I2S' receiver board (TOSLINK + RCA)", "Input 6 and, while locked, the clock master. Set SCKO to 256 fs and the format to 24-bit I²S (PSCK and FMT straps). 3.3 V logic. Its sockets face the rear panel"),
    ("Modules", "M8", 1, "I²C level shifter, 2 channels or more, BSS138", "4-channel BSS138 bidirectional level-shifter module", "HDMI DDC: HV side to +5V_HDMI, LV side to 3V3_A"),
    ("Modules", "M9", 1, "HDMI type A socket breakout, pins to 0.1 in header or screw terminals", "HDMI female breakout board (19 pins)", "Rear panel. Only pins 2, 5, 8, 11, 13–19 and the shell are used"),
    ("Main board: ICs", "U1", 1, "3.3 V LDO regulator, 800 mA, TO-220", "ST LD1117V33", "3V3_A for converters, buffers, display"),
    ("Main board: ICs", "U2, U3", 2, "Octal bus transceiver, 74LVC245A, DIP-20", "TI SN74LVC245AN", "Clock distribution (all 16 channels); DIR (pin 1) to 3V3_A, OE (pin 19) to GND"),
    ("Main board: ICs", "U5", 1, "Quad 2:1 multiplexer, 74AC157 or 74LVC157A, DIP-16", "TI CD74AC157E (DIP) or SN74LVC157A on a SOIC adapter", "Clock master select: A = Pico, B = M7, S from GP16. Must pass 24.576 MHz (96 kHz sources): not 74HC"),
    ("Main board: ICs", "Q1", 1, "PNP transistor, 200 mA, TO-92", "2N3906", "Backlight switch, PWM from GP21"),
    ("Main board: ICs", "D1", 1, "Schottky diode, 1 A", "1N5819", "+5V → Pico VSYS, so USB and the supply can both be connected"),
    ("Main board: ICs", "D2", 1, "Small-signal diode", "1N4148", "Discharges C17 at power-off so the DACs mute before the supply falls"),
    ("Main board: ICs", "F1", 1, "Fuse 10 A slow-blow, 5 × 20 mm, with PCB fuse clips or a panel holder rated 10 A", "", "In the +24V input"),
    ("Main board: ICs", "F2", 1, "Resettable fuse (PPTC), 1.0–1.1 A hold, radial", "Bourns MF-R110 or RXEF100 (1.0 A hold, 2.0 A trip)", "+5V rail after PS2. Order by hold current: check the RXEF marking reads 100, not 050 or 200"),
    ("Main board: ICs", "U4", 1, "Dual comparator, LM393, DIP-8", "TI LM393P", "Amplifier mute: power-up delay and supply monitor"),
    ("Main board: ICs", "D3", 1, "Zener diode 5.1 V, 500 mW", "BZX79-C5V1", "U4 reference"),
    ("Main board: ICs", "Q2", 1, "NPN transistor, TO-92", "BC547", "Inverts READY into AMP_MUTE"),
    ("Main board: ICs", "D5, D6", 2, "Schottky diode, small signal", "BAT85", "D5: CEC pull-up (no load on the bus when off). D6: +5V to HDMI pin 18"),
    ("Main board: ICs", "F3", 1, "Resettable fuse (PPTC), 0.1 A hold, radial", "Bourns MF-R010", "HDMI +5V (the spec allows up to 0.5 A)"),
    ("Main board: passives", "RN1–RN4", 4, "Resistor network, 4 × 47 Ω isolated, SIP-8", "Bourns 4308R-102-470", "Series termination on every buffered clock output"),
    ("Main board: passives", "R1", 1, "Resistor 100 kΩ, 1/4 W", "", "XSMT power-on delay with C17 (all three DACs un-mute about 120 ms after power-up)"),
    ("Main board: passives", "R2", 1, "Resistor 100 Ω, 1/4 W", "", "IR receiver supply filter"),
    ("Main board: passives", "R3–R6, R8, R12", 6, "Resistor 10 kΩ, 1/4 W", "", "Display reset, encoder pull-ups, PUSH ladder leg, KEYS pull-up, Q1 base-emitter"),
    ("Main board: passives", "R14", 1, "Resistor 100 kΩ, 1/4 W", "", "Supply monitor divider"),
    ("Main board: passives", "R15", 1, "Resistor 36 kΩ, 1/4 W", "", "Supply monitor divider"),
    ("Main board: passives", "R16", 1, "Resistor 240 kΩ, 1/4 W", "", "Supply monitor hysteresis (≈ 2 V)"),
    ("Main board: passives", "R18", 1, "Resistor 1 MΩ, 1/4 W", "", "Amplifier enable delay"),
    ("Main board: passives", "R17, R20", 2, "Resistor 10 kΩ, 1/4 W", "", "Zener feed; READY pull-up to +5V"),
    ("Main board: passives", "R21", 1, "Resistor 22 kΩ, 1/4 W", "", "Q2 base"),
    ("Main board: passives", "R42", 1, "Resistor 2.2 kΩ, 1/4 W", "", "AMP_MUTE pull-up to +5V (strong enough to beat a pull-down on the modules)"),
    ("Main board: passives", "R19", 1, "Resistor 330 kΩ, 1/4 W", "", "Amplifier enable delay"),
    ("Main board: passives", "R11, R13", 2, "Resistor 1 kΩ, 1/4 W", "", "Q1 base; BLK pull-down (overrides any pull-up on the module)"),
    ("Main board: passives", "R22–R25", 4, "Resistor 33 Ω, 1/4 W", "", "Series termination on the Pico's outputs: DAC 1 data (GP8), SCKI (GP9), BCK (GP14), LRCK (GP15)"),
    ("Main board: passives", "R40, R41", 2, "Resistor 33 Ω, 1/4 W", "", "Series termination on DAC 2 data (GP17) and DAC 3 data (GP12)"),
    ("Main board: passives", "R7", 1, "Resistor 33 kΩ, 1/4 W", "", "BACK ladder leg"),
    ("Main board: passives", "R9, R10", 2, "Resistor 33 Ω, 1/4 W", "", "Series termination on display SCK and data"),
    ("Main board: passives", "C1", 1, "Capacitor 470 µF 10 V, electrolytic", "", "+5V bulk"),
    ("Main board: passives", "C2, C3", 2, "Capacitor 10 µF 16 V, electrolytic", "", "U1 input and output (LD1117 needs ≥ 10 µF on the output)"),
    ("Main board: passives", "C4", 1, "Capacitor 47 µF 10 V, electrolytic", "", "3V3_A bulk near the buffers"),
    ("Main board: passives", "C5, C6, C11", 3, "Capacitor 100 nF, ceramic", "", "U2, U3, U1 output"),
    ("Main board: passives", "C12", 1, "Capacitor 4.7 µF, ceramic or electrolytic", "", "IR receiver supply filter"),
    ("Main board: passives", "C13", 1, "Capacitor 1 µF, ceramic", "", "Display power-on reset"),
    ("Main board: passives", "C14, C15", 2, "Capacitor 10 nF, ceramic", "", "Encoder A and B debounce"),
    ("Main board: passives", "C16", 1, "Capacitor 100 nF, ceramic", "", "KEYS node filter"),
    ("Main board: passives", "C17", 1, "Capacitor 1 µF, ceramic", "", "XSMT power-on delay"),
    ("Main board: passives", "C18, C20", 2, "Capacitor 100 nF, ceramic", "", "Supply monitor filter; U4 decoupling"),
    ("Main board: passives", "C19", 1, "Capacitor 2.2 µF, ceramic or film", "", "Amplifier enable delay (about 1 s)"),
    ("Main board: passives", "C21", 1, "Capacitor 470 µF 35 V, electrolytic", "", "+24V bulk"),
    ("Main board: passives", "L1", 1, "Inductor 22 µH, 2 A, radial", "", "Filters PS2's switching ripple off the +5V rail"),
    ("Main board: passives", "R26", 1, "Resistor 27 kΩ, 1/4 W", "", "CEC pull-up (the CEC specification value)"),
    ("Main board: passives", "R27", 1, "Resistor 100 Ω, 1/4 W", "", "CEC series"),
    ("Main board: passives", "R28, R29", 2, "Resistor 2.2 kΩ, 1/4 W", "", "DDC pull-ups to +5V_HDMI"),
    ("Main board: passives", "R35–R38", 4, "Resistor 33 Ω, 1/4 W", "", "Series termination on M7's SCKO, BCKO, LRCKO and DATA"),
    ("Main board: passives", "R39", 1, "Resistor 100 kΩ, 1/4 W", "", "GP16 pull-down: U5 passes the Pico's clocks until the firmware runs"),
    ("Main board: passives", "C22", 1, "Capacitor 100 nF, ceramic", "", "U5 decoupling"),
    ("Main board: passives", "C23", 1, "Capacitor 100 nF, ceramic (C0G or X7R)", "", "ARC coupling to the ARC OUT socket"),
    ("Main board: connectors", "J1–J10, J21–J24", 14, "JST XH 6-pin header, vertical", "JST B6B-XH-A", "J1–J4 ADC data, J5–J8 ADC config, J9/J10 DAC 1 data/config, J21/J22 DAC 2, J23/J24 DAC 3"),
    ("Main board: connectors", "J11", 1, "Screw terminal 2-way, 5.08 mm, 15 A", "", "24 V in (up to ≈ 9 A)"),
    ("Main board: connectors", "J15, J25, J26", 3, "Screw terminal 2-way, 5.08 mm, 10 A", "", "Power to amplifiers A2, A3, A4"),
    ("Main board: connectors", "J16", 1, "JST XH 4-pin header, vertical", "JST B4B-XH-A", "Amplifier enable (CS) to A2–A4"),
    ("Main board: connectors", "J12", 1, "JST XH 3-pin header, vertical", "JST B3B-XH-A", "IR receiver"),
    ("Main board: connectors", "J14", 1, "JST XH 12-pin header, vertical", "JST B12B-XH-A", "Front-panel display and encoder"),
    ("Main board: connectors", "J18, J19", 2, "JST XH 8-pin header, vertical", "JST B8B-XH-A", "S/PDIF receiver M7; HDMI (to M9)"),
    ("Main board: connectors", "J20", 1, "JST XH 2-pin header, vertical", "JST B2B-XH-A", "ARC out"),
    ("Main board: connectors", "", 1, "IC socket DIP-16", "", "For U5"),
    ("Main board: connectors", "", 2, "Female header 1×20, 0.1 in", "", "Pico socket"),
    ("Main board: connectors", "", 2, "IC socket DIP-20", "", "For U2, U3"),
    ("Main board: connectors", "", 1, "Prototype board, plated through, 100 × 160 mm or larger", "", "Or a custom PCB"),
    ("On the modules", "P1, P2", 14, "JST XH 6-pin header, vertical", "JST B6B-XH-A", "Two per module, soldered into the 6-pin header holes, pin 1 at the first-listed pin"),
    ("On the modules", "P4", 1, "JST XH 12-pin header, vertical", "JST B12B-XH-A", "On M6 in place of its pin header; if the pins are already fitted, use a 12-way Dupont lead for W18 instead"),
    ("On the modules", "P3", 7, "JST XH 3-pin header, vertical", "JST B3B-XH-A", "One per module, audio header"),
    ("Cables and panel", "W1–W10, W25–W28", 14, "JST XH 6-way cable, housings both ends, same side (pin 1 to pin 1), 20 cm", "", "Data and config cables (W25–W28: DACs 2 and 3)"),
    ("Cables and panel", "W11–W13, W15, W22, W29, W30", 7, "JST XH 3-way lead, one housing, 20 cm", "", "Audio: wired to RCA sockets (In 1–4, front, centre/LFE, surround)"),
    ("Cables and panel", "W14", 1, "JST XH 8-way lead, housing one end, 15 cm or less", "", "J18 to M7's header (pin names on sheet 7). Keep it short: it carries the clocks when M7 is master"),
    ("Cables and panel", "W23", 1, "JST XH 8-way lead, housing one end, 20 cm", "", "J19 to the HDMI breakout M9. Twist pin 2 (ARC) with pin 5 (GND)"),
    ("Cables and panel", "W24", 1, "Screened lead, JST XH 2-way housing, 20 cm", "", "J20 to the ARC OUT RCA socket: core to the tip, screen to the sleeve"),
    ("Cables and panel", "", 1, "RCA to RCA coax lead (75 Ω digital), 20–30 cm", "", "Patch: ARC OUT to M7's coax input, to play the TV's sound"),
    ("Cables and panel", "W16", 1, "JST XH 3-way lead, one housing, 20 cm", "", "Wired to the IR receiver"),
    ("Cables and panel", "W17", 1, "2-core lead, 14 AWG (2.5 mm²)", "", "Power socket J13 to J11; carries up to ≈ 9 A"),
    ("Cables and panel", "W19", 3, "2-core lead, 18 AWG", "", "J15, J25, J26 to the VCC and GND pins of A2, A3, A4"),
    ("Cables and panel", "W20", 1, "JST XH 4-way housing with three single leads, 26 AWG", "", "J16 to the CS pins of A2, A3, A4 (Dupont housings at the module ends)"),
    ("Cables and panel", "W21, W31, W32", 3, "Audio lead, 3-core screened or twisted", "", "From the back of each DAC's RCA output sockets (L tip, R tip, sleeve) to In-L, In-R, GND of its amplifier: front → A2, centre/LFE → A3, surround → A4"),
    ("Cables and panel", "", 12, "Speaker binding post (6 red, 6 black)", "", "Wired straight from each amplifier's SPL+/SPL−/SPR+/SPR− terminals with 18 AWG"),
    ("Cables and panel", "W18", 1, "JST XH 12-way cable, housings both ends, same side, 20 cm", "", "Main board J14 to the front-panel module"),
    ("Cables and panel", "", 7, "RCA panel socket, insulated from the panel, white", "", "In 1–4 left; outputs front L, centre, surround L"),
    ("Cables and panel", "", 7, "RCA panel socket, insulated from the panel, red", "", "In 1–4 right; outputs front R, LFE, surround R"),
    ("Cables and panel", "", 1, "RCA panel socket, insulated from the panel, black", "", "ARC OUT"),
    ("Cables and panel", "", 1, "HDMI cable", "", "To the TV's HDMI input marked ARC (or eARC)"),
    ("Cables and panel", "J13", 1, "Power socket, panel, 4-pin KPPX (power DIN), rated ≥ 10 A", "", "Matches PS1's plug: pins 1, 2 GND; 3, 4 +24V (check the supply's label)"),
    ("Cables and panel", "IR1", 1, "IR receiver, 38 kHz", "Vishay TSOP38238", "Front panel"),
    ("Power", "PS1", 1, "Power supply 24 V 9.2 A (220 W), 4-pin KPPX plug", "Mean Well GST220A24-R7B", "Main board ≈ 0.2 A; three amplifier modules up to ≈ 8.6 A at full continuous power"),
]

POWER = [  # load, rail, current mA (estimate)
    ("Pico 2 W with WiFi and BLE", "+5V", 200),
    ("3 × PCM5102A module (VIN)", "+5V", 75),
    ("4 × PCM1808 analogue supply", "+5V", 40),
    ("4 × PCM1808 digital supply", "3V3_A", 25),
    ("U2, U3", "3V3_A", 10),
    ("Front-panel display, backlight on", "3V3_A", 70),
    ("M7 DIR9001 receiver", "+5V", 40),
    ("HDMI +5V to the TV, U5, M8", "+5V", 15),
]
AMP_MA = 2850      # per amplifier: 2 × 30 W sine into 8 Ω (≈ the 24 V clipping point), ≈ 88 % efficient
N_AMPS = 3
AMP_CTL_MA = 5     # U4, references, READY and AMP_MUTE pull-ups
BUCK_EFF = 0.85


def supply_ma():
    five = sum(m for _, _, m in POWER)
    mixer24 = int(round(five * 5.15 / 24 / BUCK_EFF / 5.0) * 5)
    return five, mixer24, mixer24 + N_AMPS * AMP_MA + AMP_CTL_MA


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
    s = Svg(1240, 640, "Four PCM1808 modules on the left and three PCM5102A modules on the right (front, "
            "centre and LFE, surround) each connect to the main board with a data cable and a config cable; audio "
            "leads go to RCA sockets. The clocks come from the Pico, or from the DIR9001 S/PDIF receiver M7 while it "
            "has a signal. Each DAC also feeds a speaker amplifier. An HDMI socket and an ARC output socket "
            "connect to the main board.", 1000)
    rows = [110 + i * 90 for i in range(4)]
    s.text(80, 44, "RCA inputs", "middle", "hd")
    s.text(240, 44, "PCM1808 ADC modules", "middle", "hd")
    s.text(484, 44, "Main board", "start", "hd")
    s.text(1000, 44, "PCM5102A DAC modules", "middle", "hd")
    s.text(1162, 44, "RCA outputs", "middle", "hd")
    # main board
    s.rect(470, 60, 300, 506, "board", 6)
    # USB
    s.line(650, 100, 650, 20, "w")
    s.text(658, 30, "USB to computer: audio + console", "start", "sm")
    for i, y in enumerate(rows):
        n = i + 1
        # --- ADC side ---
        s.rect(150, y - 28, 180, 56, "mod", 4)
        s.text(162, y - 6, f"ADC {n}  ·  M{n}", "start", "b")
        s.text(162, y + 13, "PCM1808 · In " + str(n), "start", "sm")
        s.rect(146, y - 5, 8, 10, "port")
        s.rect(326, y - 17, 8, 10, "port")
        s.rect(326, y + 7, 8, 10, "port")
        s.rect(470, y - 18, 14, 12, "conn")
        s.rect(470, y + 6, 14, 12, "conn")
        # cables to board
        s.line(334, y - 12, 470, y - 12, "clk")
        s.line(334, y + 12, 470, y + 12, "w dash")
        if n == 1:
            s.text(402, y - 18, "← SCKI, BCK, LRCK", "middle", "sm clkt")
        if n == 2:
            s.text(402, y - 18, "data", "middle", "sm")
            s.text(402, y + 26, "config + 5 V", "middle", "sm")
        s.text(490, y - 8, f"J{n}", "start", "sm")
        s.text(490, y + 16, f"J{4 + n}", "start", "sm")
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
    # --- DAC side: three modules, front / centre + LFE / surround ---
    dacs = [(rows[0], "M5", "Front L/R", "J9", "J10", "L", "R", "BCK, LRCK, DIN →"),
            (rows[1], "M10", "Centre, LFE", "J21", "J22", "C", "LFE", "DIN GP17"),
            (rows[2], "M11", "Surround L/R", "J23", "J24", "SL", "SR", "DIN GP12")]
    for k, (y, ref, what, jd, jc, l, r, lbl) in enumerate(dacs):
        s.rect(910, y - 28, 180, 56, "mod", 4)
        s.text(922, y - 6, f"DAC {k + 1}  ·  {ref}", "start", "b")
        s.text(922, y + 13, "PCM5102A · " + what, "start", "sm")
        s.rect(906, y - 17, 8, 10, "port")
        s.rect(906, y + 7, 8, 10, "port")
        s.rect(1086, y - 5, 8, 10, "port")
        s.line(770, y - 12, 906, y - 12, "clk")
        s.line(770, y + 12, 906, y + 12, "w dash")
        s.text(838, y - 18, lbl, "middle", "sm clkt")
        if k == 0:
            s.text(838, y + 26, "XSMT, straps", "middle", "sm")
        s.rect(756, y - 18, 14, 12, "conn")
        s.rect(756, y + 6, 14, 12, "conn")
        s.text(750, y - 8, jd, "end", "sm")
        s.text(750, y + 16, jc, "end", "sm")
        # RCA out
        s.line(1094, y, 1128, y)
        s.dot(1128, y)
        s.poly([(1128, y), (1128, y - 14), (1150, y - 14)])
        s.poly([(1128, y), (1128, y + 14), (1150, y + 14)])
        s.circle(1162, y - 14, 11, "rcaL")
        s.circle(1162, y + 14, 11, "rcaR")
        s.circle(1162, y - 14, 3, "dot")
        s.circle(1162, y + 14, 3, "dot")
        s.text(1182, y - 10, l, "start", "sm")
        s.text(1182, y + 18, r, "start", "sm")
    # amplifiers, each fed from its DAC's output sockets in parallel
    ya = 380
    for k in range(3):
        y = rows[k]
        s.poly([(1128, y + 14), (1128, y + 34), (1230, y + 34)], "w")
        s.dot(1230, y + 34) if k else None
    s.line(1230, rows[0] + 34, 1230, ya - 44, "w")
    s.poly([(1230, ya - 44), (1140, ya - 44), (1140, ya - 28)], "w")
    s.text(1132, ya - 40, "W21, W31, W32", "end", "sm")
    s.rect(1060, ya - 28, 165, 56, "mod", 4)
    s.text(1070, ya - 6, "A2–A4  TPA3116D2", "start", "b")
    s.text(1070, ya + 13, "3 × 2 × 50 W · CS ← J16", "start", "sm")
    s.line(1140, ya + 28, 1140, ya + 62, "w")
    s.text(1140, ya + 80, "6 speakers (sheet 6)", "middle", "sm b pwrt")
    # blocks on the board
    s.rect(560, 96, 160, 160, "blk", 4)
    s.text(640, 122, "A1  Pico 2 W", "middle", "b")
    s.text(640, 146, "GP9, 14, 15 → own clocks", "middle", "sm")
    s.text(640, 166, "GP4–GP7 ← ADC OUT", "middle", "sm")
    s.text(640, 186, "GP8, 17, 12 → DAC DIN", "middle", "sm")
    s.text(640, 206, "GP20 IR receiver", "middle", "sm")
    s.text(640, 226, "GP0, 1, 21, 22, 26–28 panel", "middle", "sm")
    s.text(640, 246, "GP10–19 S/PDIF, HDMI", "middle", "sm")
    s.rect(560, 272, 160, 124, "blk-c", 4)
    s.text(640, 296, "Clock distribution", "middle", "b clkt")
    s.text(640, 318, "U5: Pico or M7 (GP16)", "middle", "sm")
    s.text(640, 338, "→ GP2 BCK, GP3 LRCK", "middle", "sm")
    s.text(640, 358, "→ U2, U3 → 47 Ω each", "middle", "sm")
    s.text(640, 378, "→ ADC 1–4, DAC 1–3", "middle", "sm")
    s.rect(560, 412, 160, 100, "blk-p", 4)
    s.text(640, 436, "Power", "middle", "b pwrt")
    s.text(640, 460, "24 V → F1 → PS2 buck", "middle", "sm")
    s.text(640, 480, "→ +5V; U1 → 3V3_A", "middle", "sm")
    s.text(640, 500, "U4: amplifier enable", "middle", "sm")
    # S/PDIF receiver, HDMI and ARC out, on the right-hand edge
    yy = 430
    s.rect(756, yy - 18, 14, 12, "conn")
    s.rect(756, yy + 6, 14, 12, "conn")
    s.text(750, yy - 8, "J18", "end", "sm")
    s.line(770, yy - 12, 860, yy - 12, "clk")
    s.line(770, yy + 12, 860, yy + 12, "w")
    s.text(815, yy - 18, "← clocks", "middle", "sm clkt")
    s.text(815, yy + 26, "← DATA, ERROR", "middle", "sm")
    s.rect(860, yy - 28, 190, 56, "mod", 4)
    s.text(872, yy - 6, "M7  DIR9001", "start", "b")
    s.text(872, yy + 13, "S/PDIF, input 1 · optical, coax", "start", "sm")
    for yy, ref, lbl in ((490, "J19", "M9 HDMI → TV: CEC, ARC, EDID"),
                         (524, "J20", "ARC OUT socket → patch to M7 coax")):
        s.rect(756, yy - 6, 14, 12, "conn")
        s.line(770, yy, 820, yy)
        s.text(750, yy + 4, ref, "end", "sm")
        s.text(826, yy + 4, lbl, "start", "sm")
    # bottom connectors
    for x, ref, what in ((520, "J11", "24 V in"), (570, "J12", "IR"), (620, "J14", "panel"),
                         (670, "J15/25/26", "amps"), (730, "J16", "amp CS")):
        s.rect(x - 9, 552, 18, 14, "conn")
        s.line(x, 566, x, 588, "pwr" if ref in ("J11", "J15/25/26") else "w")
        s.text(x, 606, ref, "middle", "sm b")
        s.text(x, 624, what, "middle", "sm")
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
            gap += 28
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
    if src and src[0] == "pico":
        s.rect(c - 4, 62, 170, 30, "comp", 3)
        s.text(c + 81, 81, src[1], "middle", "sm b")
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
        if not (src[0] == "pico" and i == len(rows) - 1):
            s.dot(x_bus, y, "dotc")
    if tap:
        yt = ys[-1] + 30
        s.line(x_bus, yt, x_in + 4, yt, "clk")
        s.text(x_in + 10, yt + 4, tap, "start", "sm")
    return ys


def fig_clocks():
    s = Svg(1240, 500, "Clock distribution: multiplexer U5 picks the Pico's clocks (GP9 SCKI, GP14 BCK, GP15 LRCK, "
            "each through 33 ohms) or the S/PDIF receiver's (SCKO, BCKO, LRCKO through 33 ohms), selected by GP16. "
            "Its SCKI output feeds U2 inputs A1 to A4, BCK U2 A5 to A8 and U3 A5 and A7, and LRCK U3 A1 to A4, A6 "
            "and A8; BCK and LRCK also go back to the Pico on GP2 and GP3. Every buffer output drives one cable "
            "through 47 ohms, except U3 B7 and B8, which each feed DACs 2 and 3.", 1000)
    # SCKI
    rows = [(k, f"J{k + 1}.3 · ADC {k + 1} SCK") for k in range(4)]
    buffer_column(s, 30, "SCKI · 12.288 MHz", rows, [0], ["U2"], src=("pico", "A1 ← U5 1Y · SCKI"))
    # buffer power detail under the SCKI column
    x, y = 90, 300
    s.text(30, 278, "U2, U3:", "start", "sm b")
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
    rows = [(4 + k, f"J{k + 1}.6 · ADC {k + 1}") for k in range(4)] + [(4, "J9.2 · DAC 1"), (6, "J21.2, J23.2 · DAC 2, 3")]
    buffer_column(s, 430, "BCK · 3.072 MHz", rows, [0, 4], ["U2", "U3"], src=("pico", "A1 ← U5 2Y · BCK → GP2"))
    # LRCK
    rows = [(k, f"J{k + 1}.4 · ADC {k + 1}") for k in range(4)] + [(5, "J9.4 · DAC 1"), (7, "J21.4, J23.4 · DAC 2, 3")]
    buffer_column(s, 830, "LRCK · 48 kHz", rows, [0], ["U3"], src=("pico", "A1 ← U5 3Y · LRCK → GP3"))
    # U5: clock master select
    ux, uy, uw, uh = 760, 318, 120, 150
    s.rect(ux, uy, uw, uh, "ic", 3)
    s.text(ux + uw / 2, uy + 70, "U5", "middle", "b")
    s.text(ux + uw / 2, uy + 88, "74AC157", "middle", "sm")
    ins = [(332, "1A (2)", "GP9 → R23 33 Ω · Pico SCKI", True),
           (352, "2A (5)", "GP14 → R24 33 Ω · Pico BCK", True),
           (372, "3A (11)", "GP15 → R25 33 Ω · Pico LRCK", True),
           (412, "1B (3)", "J18.3 SCKO → R35 33 Ω · M7", False),
           (432, "2B (6)", "J18.4 BCKO → R36 33 Ω · M7", False),
           (452, "3B (10)", "J18.5 LRCKO → R37 33 Ω · M7", False)]
    for y, pin, lbl, _ in ins:
        s.line(700, y, ux, y, "clk")
        s.text(ux + 4, y + 4, pin, "start", "pin")
        s.text(694, y + 4, lbl, "end", "sm")
    s.text(470, 314, "A: the Pico (no S/PDIF signal)", "start", "sm b clkt")
    s.text(470, 394, "B: M7 DIR9001 (locked)", "start", "sm b clkt")
    outs = [(345, "1Y (4)", "SCKI bus → U2 A1–A4"),
            (392, "2Y (7)", "BCK bus → U2 A5–A8, U3 A5, A7, Pico GP2"),
            (439, "3Y (9)", "LRCK bus → U3 A1–A4, A6, A8, Pico GP3")]
    for y, pin, lbl in outs:
        s.line(ux + uw, y, ux + uw + 40, y, "clk")
        s.text(ux + uw - 4, y + 4, pin, "end", "pin")
        s.text(ux + uw + 46, y + 4, lbl, "start", "sm")
    s.line(ux + uw / 2, uy - 14, ux + uw / 2, uy)
    s.text(ux + uw / 2 + 4, uy + 14, "S (1)", "middle", "pin")
    s.text(ux + uw / 2, uy - 18, "GP16, R39 100 kΩ to GND: low A, high B", "middle", "sm b")
    s.text(ux + uw + 46, 476, "/E (15), 4A, 4B to GND · pin 16 3V3_A, pin 8 GND, C22 100 nF", "start", "pin")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 3: Pico connections
# ---------------------------------------------------------------------------
PICO_LEFT = [  # pin, name, (kind, label)
    (1, "GP0", ("w", "J14.9 · encoder A")),
    (2, "GP1", ("w", "J14.10 · encoder B")),
    (3, "GND", ("g", None)),
    (4, "GP2", ("clk", "BCK in ← U5 2Y (sheet 2)")),
    (5, "GP3", ("clk", "LRCK in ← U5 3Y (PWM counts fs)")),
    (6, "GP4", ("w", "J1.5 · ADC 1 OUT")),
    (7, "GP5", ("w", "J2.5 · ADC 2 OUT")),
    (8, "GND", ("g", None)),
    (9, "GP6", ("w", "J3.5 · ADC 3 OUT")),
    (10, "GP7", ("w", "J4.5 · ADC 4 OUT")),
    (11, "GP8", ("r", "R22 → J9.3 · DAC 1 DIN (front)")),
    (12, "GP9", ("clk", "SCKI out → R23 → U5 1A")),
    (13, "GND", ("g", None)),
    (14, "GP10", ("r", "R38 ← J18.6 · S/PDIF DATA (sheet 7)")),
    (15, "GP11", ("r", "R27 → J19.1 · HDMI CEC")),
    (16, "GP12", ("r", "R41 → J23.3 · DAC 3 DIN (surround)")),
    (17, "GP13", ("w", "J18.7 · S/PDIF ERROR (high = no lock)")),
    (18, "GND", ("g", None)),
    (19, "GP14", ("clk", "BCK out → R24 → U5 2A")),
    (20, "GP15", ("clk", "LRCK out → R25 → U5 3A")),
]
PICO_RIGHT = [
    (40, "VBUS", ("nc", None)),
    (39, "VSYS", ("vsys", None)),
    (38, "GND", ("g", None)),
    (37, "3V3_EN", ("nc", None)),
    (36, "3V3", ("ir3v3", None)),
    (35, "ADC_VREF", ("nc", None)),
    (34, "GP28", ("lbl", "KEYS · ADC2 · PUSH/BACK ladder (sheet 5)")),
    (33, "GND", ("g", None)),
    (32, "GP27", ("lbl", "R10 → J14.4 · display SDA (SPI1 TX)")),
    (31, "GP26", ("lbl", "R9 → J14.3 · display SCL (SPI1 SCK)")),
    (30, "RUN", ("nc", None)),
    (29, "GP22", ("lbl", "J14.6 · display DC")),
    (28, "GND", ("g", None)),
    (27, "GP21", ("lbl", "R11 → Q1 · backlight PWM (sheet 5)")),
    (26, "GP20", ("ir", None)),
    (25, "GP19", ("lbl", "M8 → J19.3 · DDC SCL (I2C1)")),
    (24, "GP18", ("lbl", "M8 ↔ J19.4 · DDC SDA (I2C1)")),
    (23, "GND", ("g", None)),
    (22, "GP17", ("r", "R40 → J21.3 · DAC 2 DIN (C, LFE)")),
    (21, "GP16", ("lbl", "U5 S · clock master (R39 pull-down)")),
]


def fig_pico():
    s = Svg(1240, 690, "Pico 2 W pin connections: ADC data on GP4 to GP7, DAC data on GP8, GP17 and GP12 through 33 ohm resistors, "
            "its own clocks out on GP9 (SCKI), GP14 (BCK) and GP15 (LRCK), the selected clocks back in on GP2 and GP3, "
            "S/PDIF data and lock on GP10 and GP13, clock select on GP16, HDMI on GP11, GP18 and GP19, IR on "
            "GP20, front panel on GP0, GP1, GP21, GP22 and GP26 to GP28, supply into VSYS. No GPIO is free. DAC soft "
            "mute XSMT comes from an RC delay with a discharge diode.", 1000)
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
        elif kind == "nc":
            s.text(x0 - 26, y + 4, "free", "end", "sm dim")
        elif kind == "r":
            s.res_h(x0 - 54, y)
            s.line(x0 - 64, y, x0 - 54, y)
            s.text(x0 - 70, y + 4, label, "end", "sm")
        else:
            s.line(x0 - 40, y, x0 - 20, y, "clk" if kind == "clk" else "w")
            s.text(x0 - 46, y + 4, label, "end", "sm b clkt" if kind == "clk" else "sm")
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
            s.text(x1 + 246, y + 4, "XSMT → J10.4, J22.4, J24.4 (DACs)", "start", "sm b")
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
            s.text(jx + 20, jy - 20, "J12 → TSOP38238", "middle", "sm b")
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
    s.text(646, y + 4, "XSMT → J10.4, J22.4, J24.4 (DACs)", "start", "sm b")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 5: front panel
# ---------------------------------------------------------------------------
def fig_panel():
    s = Svg(1240, 660, "Front panel: J14 connects the ST7789 display and EC11 encoder module. SCK and data from "
            "GP26 and GP27 through 33 ohm resistors, DC from GP22, CS to ground, VCC to 3V3_A, reset "
            "from an RC, backlight through PNP Q1 from GP21, encoder A and B to GP0 and GP1 with pull-ups, PUSH and BACK through 10k and 33k to GP28.", 1000)
    y0, pitch, jx = 70, 48, 900
    ys = [y0 + i * pitch for i in range(12)]
    s.rect(jx, y0 - 20, 44, 11 * pitch + 40, "conn")
    s.text(jx + 22, y0 - 30, "J14", "middle", "sm b")
    s.text(60, y0 - 30, "Pico 2 W", "start", "sm b")
    for i, y in enumerate(ys):
        mod = PANEL[i][1]
        s.text(jx + 22, y + 4, str(i + 1), "middle", "pin")
        s.text(jx + 56, y + 4, mod, "start", "sm b")
    s.text(jx + 130, y0 - 30, "→ W18 → module M6", "start", "sm")
    notes = {0: "", 1: "logic", 2: "", 3: "", 4: "active low", 5: "low = command",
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
    # 11 PUSH, 12 BACK -> KEYS node on GP28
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
    s.text(60, y12 + 44, "KEYS reads 3.30 V idle, 2.53 V BACK, 1.65 V PUSH, 1.43 V both (switches close to the module's GND).",
           "start", "sm dim")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 4: power
# ---------------------------------------------------------------------------
def fig_power():
    s = Svg(1240, 420, "Power: 24 V from J11 through fuse F1 to the +24V rail, which feeds the amplifier modules through J15, J25 and J26 and "
            "buck converter PS2. PS2 makes 5.15 V, filtered by L1 and fused by F2, for the +5V rail; U1 makes 3V3_A; "
            "D1 feeds the Pico VSYS.", 1000)
    yt, ym, yl, yv = 70, 170, 270, 360
    # J11
    s.rect(30, 52, 34, 64, "conn")
    s.text(47, 40, "J11", "middle", "sm b")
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
    s.text(115, yt - 14, "F1 10 A T", "middle", "pin")
    # +24V rail
    s.line(180, yt, 790, yt, "pwr")
    s.dot(210, yt, "dotp")
    s.cap_v(210, yt, "pwr", 40, "C21 470 µF 35 V", polar=True)
    s.text(796, yt - 6, "+24V → J15, J25, J26 amplifier power (A2–A4)", "start", "sm b pwrt")
    s.text(796, yt + 12, "      → U4 amplifier enable (sheet 6)", "start", "sm pwrt")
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
    s.text(796, ym + 4, "+5V → J5–J8 pin 6 (ADC 5V), J9, J21, J23 pin 6 (DAC VIN)", "start", "sm b pwrt")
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
    s.text(1036, yl + 4, "3V3_A → J1–J4 pin 1,", "start", "sm b pwrt")
    s.text(1036, yl + 22, "J5–J8 pin 5, U2, U3,", "start", "sm b pwrt")
    s.text(1036, yl + 40, "J14 (display), Q1", "start", "sm b pwrt")
    # VSYS
    s.line(580, yv, 640, yv, "pwr")
    s.add(f'<polygon points="640,{yv-8} 640,{yv+8} 660,{yv}" class="comp"/>')
    s.line(662, yv - 8, 662, yv + 8, "comp-l")
    s.line(662, yv, 720, yv, "pwr")
    s.text(650, yv - 14, "D1 1N5819", "middle", "pin")
    s.text(726, yv + 4, "Pico VSYS (pin 39)", "start", "sm b pwrt")
    s.text(40, yv + 40, "Ground: all returns meet at J11 pin 2. Each amplifier's ground reaches the board only through its power terminal and its DAC's audio lead.",
           "start", "sm dim")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 6: speaker amplifiers and their enable
# ---------------------------------------------------------------------------
def fig_amp():
    s = Svg(1240, 500, "Speaker outputs: three TPA3116D2 amplifiers, A2 front, A3 centre and LFE, A4 surround, each fed "
            "from its DAC's output sockets and powered from its own terminal. Their CS pins (the chip's MUTE: high = "
            "outputs off) share AMP_MUTE. U4, an LM393, raises READY about one second after the 24 V supply is good and "
            "drops it as soon as the supply falls below about 19 V; Q2 inverts it, so AMP_MUTE is high (muted) unless "
            "READY is high, and also whenever U4 has no power. U4 compares a delayed and an undelayed divider of the "
            "24 V rail with a 5.1 V zener reference; its open-collector outputs are wired together.", 1000)
    rail = 60
    s.line(40, rail, 540, rail, "pwr")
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
    s.text(xa - 8, ya + 26, "R15 36 kΩ", "end", "pin")
    s.dot(320, ya)
    s.cap_v(320, ya, "w", 34, "C18 100 nF")
    s.line(xa, ya, 440, ya)
    # comparators
    for (yy, name) in ((ya, "U4A"), (yb, "U4B")):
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
    s.text(430, ya - 54, "R16 240 kΩ", "middle", "pin")
    # wired-AND outputs
    s.line(500, ya + 10, 580, ya + 10)
    s.dot(540, ya + 10)
    s.line(500, yb + 10, 580, yb + 10)
    s.line(580, ya + 10, 580, yb + 10)
    s.dot(580, ya + 10)
    # R20 pull-up to +5V (the CS inputs are logic pins)
    s.line(570, rail, 590, rail, "pwr")
    s.text(580, rail - 6, "+5V", "middle", "sm b pwrt")
    s.res_v(580, rail, "w", ya + 10 - rail)
    s.text(588, 110, "R20 10 kΩ", "start", "pin")
    # READY -> R21 -> Q2 (inverter) -> AMP_MUTE, pulled up by R42
    yq = 260
    s.dot(580, yq)
    s.line(580, yq, 600, yq)
    s.text(560, yq + 4, "READY", "end", "sm b")
    s.res_h(600, yq, "w", 40)
    s.text(620, yq - 10, "R21 22 kΩ", "middle", "pin")
    s.line(640, yq, 668, yq)
    s.circle(680, yq, 17, "comp")
    s.line(668, yq - 9, 668, yq + 9, "comp-l")
    s.line(668, yq - 4, 692, yq - 16, "comp-l")
    s.line(668, yq + 4, 692, yq + 16, "comp-l")
    s.add(f'<polygon points="692,{yq+16} 684,{yq+15} 689,{yq+9}" class="arrow"/>')
    s.text(700, yq + 36, "Q2 BC547", "start", "pin")
    s.line(692, yq + 16, 692, yq + 40)
    s.gnd(692, yq + 40)
    ym = 170
    s.line(682, rail, 702, rail, "pwr")
    s.text(692, rail - 6, "+5V", "middle", "sm b pwrt")
    s.res_v(692, rail, "w", ym - 20 - rail)
    s.line(692, ym - 20, 692, yq - 16)
    s.text(700, 104, "R42 2.2 kΩ", "start", "pin")
    s.dot(692, ym)
    s.line(692, ym, 740, ym)
    s.text(684, ym + 4, "AMP_MUTE", "end", "sm b")
    s.rect(740, ym - 36, 14, 84, "conn")
    s.text(747, ym - 44, "J16", "middle", "sm b")
    s.line(754, ym, 790, ym)
    s.dot(790, ym)
    s.text(772, ym + 16, "W20", "middle", "sm")
    s.line(790, 144, 790, 424)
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
    s.text(330, 440, "U4: pin 8 to +24V, pin 4 to GND, C20 100 nF across them.", "middle", "sm dim")
    s.text(330, 460, "Amplifiers play ≈ 1 s after power-up; muted below ≈ 19.3 V (play again above ≈ 21.4 V).", "middle", "sm dim")

    # three amplifiers, CS (MUTE) from the AMP_MUTE bus, speakers straight from their terminals
    amps = [("A2", "front", "W21 ← front sockets", "J15", ("FL", "FR")),
            ("A3", "centre, LFE", "W31 ← C/LFE sockets", "J25", ("C", "LFE")),
            ("A4", "surround", "W32 ← SL/SR sockets", "J26", ("SL", "SR"))]
    ax, aw, ah = 820, 250, 112
    for k, (ref, what, lead, pj, (l, r)) in enumerate(amps):
        ay = 56 + k * 140
        s.rect(ax, ay, aw, ah, "blk-p", 4)
        s.text(ax + 10, ay + 20, f"{ref}  TPA3116D2 · {what}", "start", "sm b")
        s.text(ax + 10, ay + 42, "In-L, In-R, GND " + lead, "start", "pin")
        s.text(ax + 10, ay + 62, f"VCC, GND ← {pj} +24V (W19)", "start", "pin pwrt")
        s.text(ax + 10, ay + 92, "CS (MUTE)", "start", "pin")
        s.dot(790, ay + 88)
        s.line(790, ay + 88, ax, ay + 88)
        outs = [(f"{l} +", "SPL+", True), (f"{l} −", "SPL−", False), (f"{r} +", "SPR+", True), (f"{r} −", "SPR−", False)]
        for j, (lbl, pin, plus) in enumerate(outs):
            y = ay + 18 + j * 24
            s.text(ax + aw - 6, y + 4, pin, "end", "pin")
            s.line(ax + aw, y, 1140, y)
            s.circle(1148, y, 7, "rcaL" if plus else "comp")
            s.text(1164, y + 4, lbl, "start", "sm")
    s.text(1170, 488, "binding posts", "middle", "sm dim")
    return s.svg()


# ---------------------------------------------------------------------------
# Figure 7: S/PDIF receiver, ARC output and HDMI
# ---------------------------------------------------------------------------
def cap_h(s, x, y, label):
    """Series capacitor from x to x+30."""
    s.line(x, y, x + 12, y)
    s.line(x + 12, y - 9, x + 12, y + 9, "comp-l")
    s.line(x + 18, y - 9, x + 18, y + 9, "comp-l")
    s.line(x + 18, y, x + 30, y)
    s.text(x + 15, y - 14, label, "middle", "pin")


def fig_hdmi():
    s = Svg(1240, 620, "S/PDIF and HDMI. The DIR9001 receiver module M7 has optical and coax inputs; its SCKO, BCKO "
            "and LRCKO go through 33 ohms to the clock multiplexer U5, its data through 33 ohms to GP10 and its "
            "ERROR output to GP13. The HDMI socket's CEC line goes to GP11 through 100 ohms, with a 27 kilohm "
            "pull-up to 3.3 V through a Schottky diode. Its DDC clock and data reach GP19 and GP18 through a level "
            "shifter, with 2.2 kilohm pull-ups to the HDMI 5 V. Pin 18 gets 5 V through a fuse and a diode. Hot "
            "plug (pin 19) is not connected. The ARC signal on pin 14 goes through 100 nF to an "
            "RCA socket, which a patch lead connects to the receiver's coax input when the TV's sound is wanted.", 1000)
    # M9: HDMI socket breakout, via J19 / W23
    pins = [(100, "13 CEC"), (190, "15 SCL"), (220, "16 SDA"), (300, "18 +5V"), (350, "19 HPD"),
            (430, "14 ARC"), (470, "17 GND")]
    s.rect(30, 66, 120, 430, "mod", 4)
    s.text(90, 54, "M9 HDMI socket", "middle", "b")
    s.text(90, 488, "via J19 + W23", "middle", "sm dim")
    for y, lbl in pins:
        s.rect(146, y - 5, 8, 10, "port")
        s.text(140, y + 4, lbl, "end", "sm")
    s.line(154, 470, 190, 470)
    s.gnd(190, 470)
    s.text(90, 512, "shell, 2, 5, 8, 11: GND", "middle", "sm dim")

    # CEC
    y = 100
    s.line(154, y, 330, y)
    s.dot(260, y)
    s.res_v(260, 54, "w", 46)
    s.text(268, 82, "R26 27 kΩ", "start", "pin")
    s.line(260, 54, 240, 54)
    s.add('<polygon points="216,46 216,62 236,54" class="comp"/>')
    s.line(238, 46, 238, 62, "comp-l")
    s.line(200, 54, 216, 54, "pwr")
    s.text(194, 58, "3V3_A", "end", "sm pwrt")
    s.text(226, 38, "D5 BAT85", "middle", "pin")
    s.res_h(330, y)
    s.text(347, y - 10, "R27 100 Ω", "middle", "pin")
    s.line(364, y, 560, y)
    s.text(566, y + 4, "GP11 · CEC (open drain)", "start", "sm b")

    # DDC through M8
    s.line(280, 150, 320, 150, "pwr")
    s.text(274, 154, "+5V_HDMI", "end", "sm pwrt")
    s.dot(300, 150, "dotp")
    s.res_v(300, 150, "w", 40)
    s.dot(300, 190)
    s.text(308, 168, "R28 2.2 kΩ", "start", "pin")
    s.dot(340, 220)
    s.res_v(340, 220, "w", 40)
    s.line(320, 260, 360, 260, "pwr")
    s.text(314, 264, "+5V_HDMI", "end", "sm pwrt")
    s.text(348, 246, "R29 2.2 kΩ", "start", "pin")
    s.line(154, 190, 400, 190)
    s.line(154, 220, 400, 220)
    s.rect(400, 168, 110, 70, "blk", 4)
    s.text(455, 196, "M8", "middle", "b")
    s.text(455, 214, "level shifter", "middle", "sm")
    s.text(455, 252, "HV: +5V_HDMI, LV: 3V3_A", "middle", "pin")
    s.line(510, 190, 560, 190)
    s.line(510, 220, 560, 220)
    s.text(566, 194, "GP19 · DDC SCL (I2C1)", "start", "sm b")
    s.text(566, 224, "GP18 · DDC SDA (I2C1)", "start", "sm b")

    # +5V to pin 18
    y = 300
    s.line(154, y, 232, y, "pwr")
    s.dot(200, y, "dotp")
    s.text(200, y - 12, "+5V_HDMI", "middle", "sm pwrt")
    s.add(f'<polygon points="254,{y-8} 254,{y+8} 234,{y}" class="comp"/>')
    s.line(232, y - 8, 232, y + 8, "comp-l")
    s.text(244, y + 22, "D6 BAT85", "middle", "pin")
    s.line(254, y, 300, y, "pwr")
    s.res_h(300, y, "pwr", 40)
    s.text(320, y - 10, "F3 0.1 A", "middle", "pin")
    s.line(340, y, 380, y, "pwr")
    s.text(386, y + 4, "+5V", "start", "sm b pwrt")

    # hot plug: not wired (its GPIO drives DAC 3); the TV is found by polling DDC
    y = 350
    s.line(154, y, 180, y)
    s.text(186, y + 4, "not connected: the firmware polls the EDID address on DDC every 2 s instead", "start", "sm dim")

    # ARC out: pin 14 -> C23 -> J20 -> W24 -> ARC OUT socket
    y = 430
    s.line(154, y, 200, y)
    cap_h(s, 200, y, "C23 100 nF")
    s.line(230, y, 280, y)
    s.rect(280, y - 7, 14, 14, "conn")
    s.text(287, y - 14, "J20", "middle", "sm b")
    s.line(294, y, 380, y, "w dash")
    s.text(337, y + 18, "W24", "middle", "pin")
    s.circle(400, y, 14, "comp")
    s.circle(400, y, 4, "dot")
    s.text(400, y + 34, "ARC OUT", "middle", "sm b")
    s.text(400, y + 50, "black RCA, rear panel", "middle", "pin")
    # patch lead to M7 coax in
    s.poly([(414, y), (620, y), (620, 470), (786, 470)], "w dash")
    s.text(432, y - 8, "patch lead (RCA–RCA) when the TV's sound is wanted", "start", "sm dim")

    # M7: DIR9001 receiver
    mx, my, mw, mh = 800, 380, 200, 180
    s.rect(mx, my, mw, mh, "mod", 4)
    s.text(mx + 100, my + 26, "M7 DIR9001", "middle", "b")
    s.text(mx + 100, my + 44, "S/PDIF receiver module", "middle", "sm")
    s.circle(mx - 2, 470, 11, "comp")
    s.circle(mx - 2, 470, 3, "dot")
    s.text(mx + 14, 474, "coax in", "start", "sm")
    s.rect(mx - 12, 510, 20, 20, "comp", 2)
    s.text(mx + 14, 524, "optical in", "start", "sm")
    s.text(mx - 30, 546, "any S/PDIF source", "end", "sm dim")
    hdr = [("+5V", "+5V", "pwr"), ("GND", "GND", "w"), ("SCKO", "R35 → U5 1B", "clk"),
           ("BCKO", "R36 → U5 2B", "clk"), ("LRCKO", "R37 → U5 3B", "clk"), ("DATA", "R38 → GP10", "w"),
           ("ERROR", "GP13", "w"), ("GND", "GND", "w")]
    jx = 1040
    s.rect(jx, my + 2, 14, 8 * 20 + 6, "conn")
    s.text(jx + 7, my - 6, "J18", "middle", "sm b")
    s.text(1020, my - 6, "W14", "middle", "pin")
    for k, (pin, to, c) in enumerate(hdr):
        yy = my + 14 + k * 20
        s.text(mx + mw - 8, yy + 4, pin, "end", "pin")
        s.line(mx + mw, yy, jx, yy, c)
        s.line(jx + 14, yy, jx + 34, yy, c)
        s.text(jx + 40, yy + 4, f"{k + 1}  {to}", "start", "sm" + (" clkt" if c == "clk" else ""))
    s.text(mx + 100, my + mh + 20, "Straps: FMT 24-bit I²S, PSCK SCKO = 256 fs", "middle", "pin")
    s.text(640, 604, "U5 and the clock buses are on sheet 2. R35–R38: 33 Ω at J18. ERROR high = no lock; "
           "GP13's pull-up reads 'no lock' with M7 unplugged.", "middle", "sm dim")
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
            f'<tbody>{rows}<tr class="tot"><td>Main board and modules total on +5V</td><td>+5V</td><td class=n>≈ {five}</td></tr>'
            f'<tr><td>The same through PS2 (85 % efficient)</td><td>+24V</td><td class=n>≈ {mixer24}</td></tr>'
            + "".join(f'<tr><td>Amplifier {a}, both channels at full power (sine, 8 Ω)</td><td>+24V</td><td class=n>≈ {AMP_MA}</td></tr>' for a in ("A2", "A3", "A4"))
            + f'<tr><td>U4 amplifier enable</td><td>+24V</td><td class=n>≈ {AMP_CTL_MA}</td></tr>'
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
<title>riban AV Amp hardware</title>
<meta name="claude:search" content="Wiring diagrams and bill of materials for an audio-video amplifier (riban AV Amp) with up to four stereo analogue inputs, a DIR9001 S/PDIF input with Dolby Digital decoding, a 5.1 output, HDMI CEC control and an ARC output built from a Raspberry Pi Pico 2 W, four PCM1808 ADC modules, three PCM5102A DAC modules, three 2 × 50 W TPA3116D2 speaker amplifiers and a front-panel ST7789 display with rotary encoder. Schematic-style sheets show the system wiring, clock distribution, Pico pin connections, power supply and front panel, followed by connector pinout tables and a grouped parts list. Also called a circuit diagram, schematic or BOM.">
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link href="https://fonts.googleapis.com/css2?family=IBM+Plex+Sans+Condensed:wght@400;600&family=IBM+Plex+Sans:wght@400;600&display=swap" rel="stylesheet">
<style>{CSS}</style>
<script>new MutationObserver(()=>{{for(const c of document.querySelectorAll('.stack td:not([data-l])')){{let i=0,p=c;while(p=p.previousElementSibling)i+=p.colSpan;const h=c.closest('table').tHead;c.dataset.l=h?.rows[0].cells[i]?.textContent||''}}}}).observe(document,{{childList:true,subtree:true}})</script>
</head>
<body>
<header class="band"><div class="wrap">
<h1>riban AV Amp hardware</h1>
<p class="lead">An audio-video amplifier with a 5.1 output: up to four stereo line inputs, USB playback and an S/PDIF input (optical or coax, through a DIR9001 receiver) mixed to the front pair, and Dolby Digital from S/PDIF decoded by the Pico to all six channels. One main board carries the Pico 2 W, a clock multiplexer, two clock buffers and the power supply. Four PCM1808 modules and three PCM5102A modules (front, centre and LFE, surround) plug into it with JST XH cables, and each module's audio lead is wired straight to a pair of RCA sockets. The Pico generates the clocks, except while the S/PDIF receiver has a signal: then the receiver's clocks run everything, so its audio needs no sample-rate conversion. A display with a rotary encoder, an IR remote and the TV's own remote (by HDMI CEC) run the amplifier, and three TPA3116D2 amplifiers, one per DAC, drive six speakers from the same 24 V supply.</p>
<div class="figs">
<div><b>6 in · 5.1 out</b><span>stereo in: 4 analogue, USB, S/PDIF · Dolby Digital</span></div>
<div><b>HDMI</b><span>CEC volume, ARC on a socket</span></div>
<div><b>6 × 30 W</b><span>speakers (3 × TPA3116D2), alongside the line outputs</span></div>
<div><b>Clock</b><span>the Pico at 48 kHz, or the S/PDIF source</span></div>
<div><b>{n_cables} cables</b><span>JST XH, straight through</span></div>
<div><b>≈ {total_ma / 1000:.1f} A</b><span>at full power, from a 24 V 9.2 A supply</span></div>
</div>
<p class="hint">The drawings are full-size sheets: scroll each one sideways.</p>
</div></header>
<nav class="scroll" aria-label="Sections">
<a href="#overview">Overview</a><a href="#clocks">Clocks</a><a href="#pico">Pico</a><a href="#power">Power</a><a href="#panel">Front panel</a><a href="#amp">Speakers</a><a href="#hdmi">S/PDIF &amp; HDMI</a><a href="#cables">Cables</a><a href="#build">Build notes</a><a href="#bom">BOM</a>
</nav>

<section id="overview" class="band"><div class="wrap">
<div class="sheet"><h2>Every module connects to the main board with two 6-way cables</h2><small>Sheet 1 of 7</small></div>
<p>The data cable carries clocks, audio data and the logic supply. The config cable sets the module's strap pins from the main board, and on the ADCs it also carries 5 V. Audio never passes through the main board.</p>
<figure><div class="scroll draw">{fig_overview()}</div>
<figcaption>Solid line: data cable (J1–J4, J9, J21, J23). Dashed line: config cable (J5–J8, J10, J22, J24). Red: the cable carries clocks. Every module receives its clocks from the main board; all ADCs are slaves. M7's S/PDIF audio reaches the Pico as I²S on J18 (sheet 7). S/PDIF is input 1, the line inputs follow and USB playback from a computer is the last. Stereo inputs play on the front pair; Dolby Digital plays on all six outputs.</figcaption></figure>
</div></section>

<section id="clocks" class="band"><div class="wrap">
<div class="sheet"><h2>One of two clock masters, then a buffered copy for each converter</h2><small>Sheet 2 of 7</small></div>
<p>Two devices can be the clock master. The Pico's system clock runs at 153.6 MHz, exactly 3200 × 48 kHz and derived from its own 12 MHz crystal, and PIO makes SCKI (256 fs, 12.288 MHz) on GP9, BCK (64 fs) on GP14 and LRCK on GP15, each through 33 Ω (R23–R25). The DIR9001 receiver M7, while it is locked to an S/PDIF signal, makes the same three clocks at the source's rate (32–96 kHz). U5, a 74AC157 multiplexer driven from GP16, passes one set on. The Pico reads the chosen BCK and LRCK back on GP2 and GP3, so its own I²S machines always follow the master in use, and it counts LRCK to measure the sample rate. The four ADCs need SCKI, BCK and LRCK and the three DACs BCK and LRCK: all 16 channels of two 74LVC245As. Every buffer output drives one cable through 47 Ω, except U3 B7 (BCK) and B8 (LRCK): each of those feeds DACs 2 and 3, split after its resistor.</p>
<figure><div class="scroll draw">{fig_clocks()}</div>
<figcaption>Small numbers are 74LVC245A pin numbers: inputs A1–A8 on pins 2–9, outputs B1–B8 on pins 18–11. Series resistors are 47 Ω: RN1 on U2 B1–B4, RN2 on U2 B5–B8, RN3 on U3 B1–B4, RN4 on U3 B5–B8. SCKI alternates 12- and 13-cycle periods of the 153.6 MHz clock; every four SCKI periods (one BCK, and one PCM1808 modulator clock) are exactly 50 cycles. Every buffer has <b>pin 1 (DIR) tied to 3V3_A</b>, pin 19 (OE) and pin 10 to GND, pin 20 to 3V3_A, and 100 nF from pin 20 to pin 10. The firmware switches U5 only with the output faded out, then restarts its I²S machines; the PCM1808s resynchronise by themselves.</figcaption></figure>
</div></section>

<section id="pico" class="band"><div class="wrap">
<div class="sheet"><h2>The Pico reads 4 ADC lines and drives 3 DAC lines</h2><small>Sheet 3 of 7</small></div>
<p>Pin numbers are the Pico's physical pins, top view with USB at the top. ADC data lines connect directly; the firmware enables the internal pull-ups, so an unused line reads a steady level. The number of ADC boards is set when the firmware is built (<code>-DAMP_ADCS=n</code>, default 4); fit them from ADC 1 upwards. The DAC data lines go through R22 (GP8, front), R40 (GP17, centre/LFE) and R41 (GP12, surround). GP2 and GP3 are inputs: they read back the clocks U5 passes on (sheet 2). GP10, GP13 and GP16 serve the S/PDIF receiver, and GP11, GP18 and GP19 the HDMI port (sheet 7). No GPIO is free.</p>
<figure><div class="scroll draw">{fig_pico()}</div>
<figcaption>A plain Pico 2 (no WiFi or Bluetooth) has the same pinout and plugs into the same socket; build the firmware with <code>-DPICO_BOARD=pico2</code>. R1 and C17 hold all three DACs muted for about 120 ms after power-up; by then the firmware is already fading the audio in from silence. D2 empties C17 as the supply falls, so the DACs mute before they lose power. GP21 drives the display backlight.</figcaption></figure>
</div></section>

<section id="power" class="band"><div class="wrap">
<div class="sheet"><h2>One 24 V supply feeds the amplifier modules and, through a buck converter, everything else</h2><small>Sheet 4 of 7</small></div>
<figure><div class="scroll draw">{fig_power()}</div>
<figcaption>PS2 is a ready-made buck module; L1 and C1 filter its 150 kHz ripple off the +5V rail. D1 lets the Pico take power from USB or the +5V rail, whichever is higher. With only USB connected, the Pico runs and makes the clocks, but the converters are unpowered, so the ADC scan finds no boards.</figcaption></figure>
<div class="grid"><div><h3>Power budget</h3><p class="sub" style="color:var(--dim);font-size:14px">Estimates from typical datasheet figures; measure on first power-up.</p>{power_table()}
</div>
<div><h3>Supply, fuses and regulators</h3><p>The amplifier figures are continuous full power on all six channels at once; music and film average far less, so a 24 V 9.2 A supply has ample margin. J13, W17, J11 and the +24V copper to J15, J25 and J26 carry up to about 9 A: use 14 AWG for W17 and wide traces (or bus wire) on the board. A 5.5 × 2.5 mm DC jack is rated only about 5 A, hence the 4-pin KPPX socket. F1 protects the 24 V wiring; F2 protects the +5V wiring if a cable is plugged in shorted.</p><p>Set PS2 to 5.15 V with nothing connected to its output. That covers F2's drop (up to about 0.2 V; F2 can be an MF-R110 or an RXEF100) and keeps the PCM1808 analogue supply above its 4.5 V minimum. Check +5V at the furthest ADC config connector with everything running.</p><p>U1 dissipates about (5.15 − 3.3) V × 105 mA ≈ 0.2 W, about a 10 °C rise in free air, so it needs no heatsink.</p></div>
</div>
</div></section>

<section id="panel" class="band"><div class="wrap">
<div class="sheet"><h2>The display and encoder need seven Pico pins</h2><small>Sheet 5 of 7</small></div>
<p>The front panel is a 2.4-inch ST7789 TFT (320 × 240) and EC11 encoder module on one 12-way cable. Its chip select is tied low and its reset comes from an RC on the main board, so the display uses only SPI clock, SPI data and DC. The backlight is switched by Q1 with 25 kHz PWM from GP21: brightness is a setting, and the firmware dims it when the panel is idle. The encoder's push (select) and the BACK key (back) share one ADC pin on a resistor ladder. The encoder takes over GP0 and GP1, so the firmware's console moves from the debug UART to USB.</p>
<figure><div class="scroll draw">{fig_panel()}</div>
<figcaption>Red: SPI at 38.4 MHz, kept under 30 cm. The firmware drives the display in SPI mode 3, which an ST7789 needs when CS is held low. A <a href="https://claude.ai/artifact/9xQqh2L7WyJFeVWLXmJyVz">browser emulator</a> of the menu runs the firmware's own UI code.</figcaption></figure>
<div style="margin-top:22px">{pin_table("Front panel · J14 ↔ module P4", "Module header: GND, VCC, SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, BACK", PANEL)}</div>
</div></section>

<section id="amp" class="band"><div class="wrap">
<div class="sheet"><h2>Three amplifiers wake a second after the power is good</h2><small>Sheet 6 of 7</small></div>
<p>Each DAC feeds its RCA line output and, in parallel, a TPA3116D2 stereo amplifier module: A2 front left and right, A3 centre (its left channel) and LFE (its right channel, for a passive subwoofer), A4 surround left and right. W21, W31 and W32 run from the back of each pair of output sockets to the module's In-L, GND and In-R pins. The PCM5102A drives a line input and an amplifier input together easily.</p><p>Each module's CS pin is the TPA3116D2's MUTE input: high puts the outputs in high impedance (silent), low lets the amplifier play, and it switches without a thump. All three CS pins share AMP_MUTE from J16. U4 holds READY low until about a second after the 24 V supply comes up, when the DACs (un-muted by XSMT after about 120 ms) and the amplifiers have settled, and pulls it low again as soon as the supply starts to fall, while the amplifiers still have power. Q2 inverts READY: AMP_MUTE is pulled high by R42 (amplifiers muted) unless READY turns Q2 on. So the amplifiers are also muted whenever U4 isn't running. No speaker relay is needed: the speakers connect straight to the modules' output terminals.</p>
<figure>{fig_amp()}
<figcaption>R20 and R42 pull up to +5V: MUTE is a TTL input (it tolerates up to AVCC, but 5 V is plenty). U4's outputs are open-collector, so READY is low while either comparator says so. R42 is 2.2 kΩ so that a pull-down fitted on a module (some tie MUTE low for always-on) still reads high. The firmware limits the output to −3 dBFS by default (<code>out limit</code>, the front panel's Output screen, or the web page), which keeps the amplifiers just below clipping at 20 dB gain. Line outputs and amplifiers share the master level, the trims, the delays and the limit. USB record gets the mix before the trims and the limit.</figcaption></figure>
</div></section>

<section id="hdmi" class="band"><div class="wrap">
<div class="sheet"><h2>An S/PDIF receiver joins the mix in step, and the TV's remote sets the level</h2><small>Sheet 7 of 7</small></div>
<p>Input 1 is S/PDIF, optical or coax, through a DIR9001 receiver module (M7). The DIR9001 recovers the source's clock and outputs 24-bit I²S with SCKO (256 fs), BCKO and LRCKO. While it reports lock (ERROR low on GP13), the firmware fades the output, switches U5 to M7's clocks, restarts its I²S machines and fades back in: every converter and the Pico then run at the source's rate, and the S/PDIF data on GP10 arrives in step with the ADCs, with no sample-rate conversion. When the signal goes, it switches back to its own 48 kHz clocks the same way. USB audio is fixed at 48 kHz, so it pauses while an S/PDIF source runs at any other rate; the analogue inputs work at any rate.</p>
<p>The HDMI port carries no video. CEC on GP11 makes the amplifier the TV's Audio System: the TV's remote sets the master level and mute, and the TV shows the level. The amplifier has no standby; it stays on whatever the TV does. It also starts ARC, so the TV sends its sound down pin 14. The TV only does that for a device that powers pin 18 and reads its EDID, so the board supplies +5V through F3 and D6 and reads the EDID through M8 on GP18 and GP19 to learn its HDMI physical address. Hot plug isn't wired (GP12 drives DAC 3): the firmware polls the EDID address every 2 s to see whether a TV is there. Pin 14 goes, AC-coupled, to the ARC OUT socket; to play the TV through the amplifier, patch ARC OUT into M7's coax input.</p>
<figure><div class="scroll draw">{fig_hdmi()}</div>
<figcaption>D5 keeps the 27 kΩ pull-up from loading the CEC bus while the amplifier is off (the RP2350's inputs are 3.3 V fail-safe when unpowered), as CEC requires. The firmware tells the TV it takes 2-channel PCM and Dolby Digital 5.1: the DIR9001 passes the Dolby Digital bitstream through untouched and the Pico decodes it. It refuses DTS and the other formats, so the TV converts those to one it can send. ARC is single-ended on pin 14, which all ARC TVs support; eARC TVs fall back to it. ARC OUT is an ordinary coax S/PDIF output, so it can also feed another receiver.</figcaption></figure>
<div style="margin-top:22px">{pin_table("HDMI · J19 ↔ M9", "J19 pin 1–8 in table order; the HDMI socket pin is shown under Module", HDMI)}</div>
</div></section>

<section id="cables" class="band"><div class="wrap">
<div class="sheet"><h2>Cables are straight through: pin 1 to pin 1</h2><small>Pinouts</small></div>
<p>Each JST XH header's pin 1 is the first pin in the module's own header order, so one straight cable fits every position. ADC n's data cable goes to Jn and its config cable to J(4+n); DAC 1's go to J9 and J10, DAC 2's to J21 and J22, DAC 3's to J23 and J24.</p>
<div class="grid">
{pin_table("ADC data · J1–J4 ↔ module P1", "Module header: 3.3V, GND, SCK, LRC, OUT, BCK", ADC_DATA)}
{pin_table("ADC config · J5–J8 ↔ module P2", "Module header: PMT, MD1, MD0, GND, 3.3V, 5V", ADC_CFG)}
{pin_table("DAC 1 data · J9 ↔ M5 P1", "Module header: SCK, BCK, DIN, LCK, GND, VIN", DAC_DATA)}
{pin_table("DAC 2, 3 data · J21, J23 ↔ M10, M11 P1", "Module header: SCK, BCK, DIN, LCK, GND, VIN", DAC23_DATA)}
{pin_table("DAC config · J10, J22, J24 ↔ module P2", "Module header: A3V3, AGND, FMT, XSMT, DEMP, FLT", DAC_CFG)}
<div class="pt"><h3>Audio lead · module P3 → RCA sockets</h3><p class="sub">Module header: L, G, R. Same lead for inputs and outputs.</p>
<div class="scroll draw" style="max-width:560px">{fig_audio()}</div>
<table class="stack" style="margin-top:10px"><thead><tr><th>Pin</th><th>Module</th><th>RCA</th></tr></thead><tbody>
{"".join(f"<tr><td class=n>{p}</td><td>{e(m)}</td><td>{e(c)}</td></tr>" for p, m, c in AUDIO)}</tbody></table></div>
<div class="pt"><h3>Other main-board connectors</h3><p class="sub">Power, IR, amplifier, speakers, the S/PDIF receiver and ARC out. J14 (front panel) is on sheet 5, J19 (HDMI) on sheet 7.</p>{misc_table()}</div>
</div>
</div></section>

<section id="build" class="band"><div class="wrap">
<div class="sheet"><h2>Check these before power-up</h2><small>Build notes</small></div>
<ul class="notes">
<li><b>DIR to 3V3_A on both buffers</b>U2 and U3 are 74LVC245A bus transceivers. Pin 1 (DIR) must be high so data flows from the A pins (2–9) to the B pins (18–11). If DIR is low, the cable side drives back into the Pico's clock pins, and outputs fight. Check it with a meter before fitting the chips. Tie U3's unused inputs A7 and A8 (pins 8, 9) to GND.</li>
<li><b>Every ADC is a slave</b>MD1 and MD0 are grounded on every ADC config connector (slave mode, SCKI ratio detected automatically). The PCM1808 reads them only at power-on. ADC data is valid about 190 ms after SCKI starts; the firmware waits 250 ms before scanning for ADC boards.</li>
<li><b>Clear the DAC solder bridges</b>On all three DAC modules: many PCM5102A boards have solder-bridge pads on the back that tie FMT, XSMT, DEMP or FLT high or low. Leave them open: the config cable sets those pins, and a bridged XSMT would defeat the mute. Leave A3V3 unconnected.</li>
<li><b>XH on 0.1 inch holes</b>JST XH has a 2.50 mm pitch and the module headers 2.54 mm. Across six pins that is 0.2 mm, which fits the module holes. Solder each XH header with pin 1 at the first-listed pin.</li>
<li><b>Buy same-side cables</b>Pre-made XH cables come as same-side (pin 1 to pin 1) or reversed. These must all be same-side. Crimping your own needs 20 XHP-6, 6 XHP-3, 2 XHP-12, 2 XHP-8, 1 XHP-4 and 1 XHP-2 housings and about 195 SXH-001T-P0.6 contacts.</li>
<li><b>Input level</b>The PCM1808 reaches full scale at about 1 V rms (0.6 × VCC peak to peak). Consumer line level (0.3 V rms) has plenty of headroom, but a 2 V rms CD player or DAC will clip: turn it down or fit an attenuator. The PCM5102A outputs up to 2.1 V rms.</li>
<li><b>Amplifier gain and level</b>Set each TPA3116D2 module to 20 dB if it has a gain jumper or gain resistors (GAIN/SLV pins). At 20 dB the amplifier reaches full power just below the DAC's full scale, and the default −3 dBFS output limit keeps it out of clipping. If the modules are fixed at 26 dB, set <code>out limit -9</code>. The limit also applies to the line output sockets.</li>
<li><b>Speaker wiring</b>The amplifier's outputs are bridged: both terminals of each channel carry signal. Never connect a speaker − to GND, to the case or to the other channel's −. Use binding posts insulated from a metal panel. 4 Ω or 8 Ω speakers both work; at 4 Ω a module may reach its thermal limit on long, loud passages. Some TPA3116D2 modules have the − terminal of one channel common with GND for a parallel (PBTL) option: use the module in its stereo (BTL) setting.</li>
<li><b>Before connecting speakers</b>Set PS2 to 5.15 V before connecting it to the board. Then power up with a meter on J16 pin 1: AMP_MUTE should sit at about 5 V (muted), then fall to near 0 V a second later. Unplug the supply: it should rise at once, before +24V has fallen far. If a module has a MUTE jumper or switch, set it to external control (CS).</li>
<li><b>HDMI: use the TV's ARC input</b>Connect M9 to the TV's HDMI input marked ARC or eARC. On the TV, turn on HDMI control (Anynet+, SimpLink, Bravia Sync, CEC), set the sound output to the receiver or HDMI ARC, and set digital audio to PCM. <code>hdmi</code> shows the physical address the amplifier read from the TV; if the cable doesn't pass DDC it falls back to 1.0.0.0 (set it with <code>hdmi pa 2.0.0.0</code> for the TV's HDMI 2, and so on).</li>
<li><b>Setting up the DIR9001 module</b>M7 must bring out SCKO, BCKO, LRCKO, DATA and ERROR at 3.3 V logic. Set its straps for 24-bit I²S output (FMT1, FMT0) and SCKO = 256 fs (PSCK1, PSCK0), checking the levels against the DIR9001 datasheet's tables. If ERROR has no header pin, wire it from the chip or its lock LED. If the board has an optical/coax switch, set it to the input you use; some boards take whichever has a signal.</li>
<li><b>Check the clock switch</b>Play an S/PDIF source: within half a second <code>spdif</code> should report <code>state=active master=dir9001</code> and the source's rate. Unplug it: the amplifier returns to <code>master=pico</code> at 48 kHz. U5 must be a 74AC157 or 74LVC157A: a 96 kHz source makes SCKO 24.576 MHz, too fast for a 74HC part at 3.3 V.</li>
<li><b>Keep the amplifiers away from the inputs</b>Mount A2–A4 at the opposite end from the PCM1808 modules and the Pico's antenna, give them air (or the heatsinks they come with), run W19 and the speaker wires straight out, and keep them away from the audio leads.</li>
<li><b>Front-panel keys and backlight</b>PUSH is the encoder's push switch (select) and BACK the separate button; both close to the module's GND. Some modules pull BLK up on board; R13 holds it low so the backlight stays off until the firmware drives Q1.</li>
<li><b>XSMT needs no Pico pin</b>R1, C17 and D2 un-mute the DACs about 120 ms after power-up and mute them as the supply falls. Leave any XSMT pull-up on the DAC modules open.</li>
<li><b>Hot plug is not wired</b>Earlier builds had R31 and R32 bringing HDMI pin 19 to GP12. GP12 now drives DAC 3: leave the divider out and pin 19 unconnected. The firmware finds the TV over DDC, so a cable that doesn't pass DDC also loses TV detection; CEC still works. If a later change frees a GPIO, hot plug should come back on it (pin 19 through the R31/R32 divider), with the DDC probe kept as a fallback.</li>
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
