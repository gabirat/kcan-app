#!/usr/bin/env python3
"""Generate the FuelSplit KiCad schematic (hardware/fuelsplit.kicad_sch) from a netlist kept in this file.

The board reproduces the breadboard prototype (verified 2026-12-20) with the same modules:
ESP32 DevKit (38 pin, ESP-32U), Kamami KAmodTXS0108 level shifter, TJA1055T on an SO-14 -> DIP
adapter, LM2596S-ADJ step-down module set to ~5.1 V.

Run:  python hardware/gen_schematic.py   (needs KiCad 10 installed for the standard symbols)
Check: kicad-cli sch erc hardware/fuelsplit.kicad_sch
Edit the netlist / layout here and regenerate rather than editing the .kicad_sch by hand –
or stop using this script once the schematic is maintained in KiCad.
"""
import copy
import json
import os
import re
import sys
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = "fuelsplit"
KICAD_SYMBOLS = os.environ.get("KICAD_SYMBOL_DIR", r"C:\Program Files\KiCad\10.0\share\kicad\symbols")
G = 2.54  # grid

# ---------------------------------------------------------------- s-expressions
class Q(str):
    """Quoted string atom (stored escaped, written verbatim between quotes)."""


def q(s):
    return Q(s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n"))


def parse(text):
    stack = [[]]
    for t in re.findall(r'\(|\)|"(?:[^"\\]|\\.)*"|[^\s()"]+', text):
        if t == "(":
            stack.append([])
        elif t == ")":
            x = stack.pop()
            stack[-1].append(x)
        elif t[0] == '"':
            stack[-1].append(Q(t[1:-1]))
        else:
            stack[-1].append(t)
    return stack[0][0]


def num(v):
    if isinstance(v, str):
        return v
    s = f"{v:.4f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def dump(x, ind=0):
    if not isinstance(x, list):
        return f'"{x}"' if isinstance(x, Q) else num(x)
    if all(not isinstance(e, list) for e in x) or (len(x) <= 4 and all(
            not isinstance(e, list) or all(not isinstance(f, list) for f in e) for e in x)):
        return "(" + " ".join(dump(e) for e in x) + ")"
    pad = "\t" * (ind + 1)
    head = [dump(e) for e in x if not isinstance(e, list)]
    body = [pad + dump(e, ind + 1) for e in x if isinstance(e, list)]
    return "(" + " ".join(head) + "\n" + "\n".join(body) + "\n" + "\t" * ind + ")"


def uid(*parts):
    return Q(str(uuid.uuid5(uuid.NAMESPACE_URL, "fuelsplit/" + "/".join(map(str, parts)))))


def font(size=1.27):
    return ["font", ["size", size, size]]


def effects(justify=None, hide=False, size=1.27):
    e = ["effects", font(size)]
    if justify:
        e.append(["justify"] + justify.split())
    if hide:
        e.append(["hide", "yes"])
    return e


# ---------------------------------------------------------------- symbols
def prop(name, value, x=0, y=0, hide=False, justify=None):
    p = ["property", q(name), q(value), ["at", x, y, 0]]
    if hide:
        p.append(["hide", "yes"])
    p.append(effects(justify))
    return p


def make_ic(name, ref, value, left, right, body_w, desc, footprint="", top=None, bottom=None):
    """left/right: list of (number, name, type) from top to bottom; None leaves a gap.
    Pins are 2.54 mm long, on a 2.54 mm grid; body is centred on the origin."""
    n = max(len(left), len(right))
    y0 = (n - 1) * G / 2
    y0 = round(y0 / G) * G
    h_top, h_bot = y0 + G, y0 - (n - 1) * G - G
    hw = body_w / 2
    pins = []
    for side, lst in (("L", left), ("R", right)):
        for i, p in enumerate(lst):
            if p is None:
                continue
            numb, pname, ptype = p
            x = -hw - G if side == "L" else hw + G
            pins.append(["pin", ptype, "line", ["at", x, y0 - i * G, 0 if side == "L" else 180],
                         ["length", G], ["name", q(pname), effects()], ["number", q(numb), effects()]])
    sym = ["symbol", q(name), ["exclude_from_sim", "no"], ["in_bom", "yes"], ["on_board", "yes"],
           prop("Reference", ref, -hw, h_top + 1.27, justify="left bottom"),
           prop("Value", value, -hw, h_bot - 1.27, justify="left top"),
           prop("Footprint", footprint, 0, 0, hide=True),
           prop("Datasheet", "", 0, 0, hide=True),
           prop("Description", desc, 0, 0, hide=True),
           ["symbol", q(name + "_0_1"),
            ["rectangle", ["start", -hw, h_top], ["end", hw, h_bot],
             ["stroke", ["width", 0.254], ["type", "default"]], ["fill", ["type", "background"]]]],
           ["symbol", q(name + "_1_1")] + pins,
           ["embedded_fonts", "no"]]
    return sym


def make_conn(name, ref, value, pins_, desc, footprint=""):
    """Connector with pins on the left side (wires come from the left)."""
    n = len(pins_)
    y0 = round((n - 1) * G / 2 / G) * G
    pins = [["pin", "passive", "line", ["at", -2 * G, y0 - i * G, 0], ["length", G],
             ["name", q(pname), effects()], ["number", q(str(i + 1)), effects()]]
            for i, pname in enumerate(pins_)]
    return ["symbol", q(name), ["exclude_from_sim", "no"], ["in_bom", "yes"], ["on_board", "yes"],
            prop("Reference", ref, -G, y0 + G + 1.27, justify="left bottom"),
            prop("Value", value, -G, y0 - n * G - 1.27, justify="left top"),
            prop("Footprint", footprint, 0, 0, hide=True),
            prop("Datasheet", "", 0, 0, hide=True),
            prop("Description", desc, 0, 0, hide=True),
            ["symbol", q(name + "_0_1"),
             ["rectangle", ["start", -G, y0 + G], ["end", 3 * G, y0 - n * G],
              ["stroke", ["width", 0.254], ["type", "default"]], ["fill", ["type", "background"]]]],
            ["symbol", q(name + "_1_1")] + pins,
            ["embedded_fonts", "no"]]


GPIO = "bidirectional"
DEVKIT_LEFT = [("3V3", "power_out"), ("EN", GPIO), ("VP/IO36", "input"), ("VN/IO39", "input"),
               ("IO34", "input"), ("IO35", "input"), ("IO32", GPIO), ("IO33", GPIO), ("IO25", GPIO),
               ("IO26", GPIO), ("IO27", GPIO), ("IO14", GPIO), ("IO12", GPIO), ("GND", "power_in"),
               ("IO13", GPIO), ("D2/IO9", GPIO), ("D3/IO10", GPIO), ("CMD/IO11", GPIO),
               ("5V", "power_in")]
DEVKIT_RIGHT = [("GND", "power_in"), ("IO23", GPIO), ("IO22", GPIO), ("TX/IO1", GPIO),
                ("RX/IO3", GPIO), ("IO21", GPIO), ("GND", "power_in"), ("IO19", GPIO), ("IO18", GPIO),
                ("IO5", GPIO), ("IO17", GPIO), ("IO16", GPIO), ("IO4", GPIO), ("IO0", GPIO),
                ("IO2", GPIO), ("IO15", GPIO), ("D1/IO8", GPIO), ("D0/IO7", GPIO),
                ("CLK/IO6", GPIO)]


def custom_symbols():
    devkit = make_ic(
        "ESP32_DevKit_38", "U", "ESP32 DevKit 38-pin (ESP-32U)",
        [(str(i + 1), n, t) for i, (n, t) in enumerate(DEVKIT_LEFT)],
        [(str(20 + i), n, t) for i, (n, t) in enumerate(DEVKIT_RIGHT)],
        30.48, "ESP32 DevKit, 38 pins, USB-C, CP2102, AMS1117-3.3, ESP-32U module (IPEX antenna). "
               "Pins 1-19 = left header top to bottom (3V3..5V), 20-38 = right header top to bottom "
               "(GND..CLK), USB connector at the bottom.")
    txs = make_ic(
        "KAmodTXS0108", "U", "KAmodTXS0108",
        [("1", "OE", "input")] + [(str(2 + i), f"A{8 - i}", GPIO) for i in range(8)]
        + [("10", "VCCA", "power_in")],
        [("11", "GND", "power_in")] + [(str(12 + i), f"B{8 - i}", GPIO) for i in range(8)]
        + [("20", "VCCB", "power_in")],
        20.32, "Kamami KAmodTXS0108: TI TXS0108E 8-channel auto-direction level shifter module. "
               "A side 1.2-3.6 V, B side 1.65-5.5 V. Pins 1-10 = A header top to bottom (OE, A8..A1, VCCA), "
               "11-20 = B header top to bottom (GND, B8..B1, VCCB).")
    tja = make_ic(
        "TJA1055T", "U", "TJA1055T",
        [("10", "VCC", "power_in"), None, ("2", "TXD", "input"), ("3", "RXD", "output"),
         ("4", "~{ERR}", "output"), ("5", "~{STB}", "input"), ("6", "EN", "input"),
         ("13", "GND", "power_in")],
        [("14", "BAT", "power_in"), ("1", "INH", "output"), ("7", "~{WAKE}", "input"),
         ("8", "RTH", "passive"), ("9", "RTL", "passive"), ("11", "CANH", GPIO), ("12", "CANL", GPIO)],
        20.32, "NXP TJA1055T fault-tolerant low-speed CAN transceiver (SO-14), soldered directly on the PCB "
               "(moved from the breadboard SO-14 -> DIP adapter).")
    buck = make_ic(
        "LM2596_Module", "U", "LM2596S-ADJ module",
        [("1", "IN+", "power_in"), ("2", "IN-", "power_in")],
        [("3", "OUT+", "power_out"), ("4", "OUT-", "passive")],
        15.24, "LM2596S-ADJ step-down module (~43 x 21 mm, pins in the 4 corners). Set to 5.1 V before connecting.")
    conn = make_conn("Car_KCAN_4", "J", "To car (radio quadlock)",
                     ["12V IN", "GND", "CANL", "CANH"],
                     "Car connection: 12 V (KL15 via fuse tap; prototype: quadlock pin 15 KL30), "
                     "GND (quadlock 12), K-CAN H (quadlock 11), K-CAN L (quadlock 9).",
                     "TerminalBlock_Phoenix:TerminalBlock_Phoenix_MKDS-1,5-4-5.08_1x04_P5.08mm_Horizontal")
    return [devkit, txs, tja, buck, conn]


def lib_symbol(lib, name):
    path = os.path.join(KICAD_SYMBOLS, lib + ".kicad_sym")
    with open(path, encoding="utf-8") as f:
        tree = parse(f.read())
    for item in tree:
        if isinstance(item, list) and item[:2] == ["symbol", name]:
            s = copy.deepcopy(item)
            if any(isinstance(e, list) and e and e[0] == "extends" for e in s):
                sys.exit(f"{lib}:{name} uses extends – not supported")
            s[1] = Q(f"{lib}:{name}")
            return s
    sys.exit(f"symbol {lib}:{name} not found in {path}")


def pins_of(sym):
    out = {}

    def walk(x):
        if isinstance(x, list):
            if x and x[0] == "pin":
                at = next(e for e in x if isinstance(e, list) and e[0] == "at")
                nb = next(e for e in x if isinstance(e, list) and e[0] == "number")
                out[str(nb[1])] = (float(at[1]), float(at[2]), int(float(at[3])))
            for e in x:
                walk(e)
    walk(sym)
    return out


# ---------------------------------------------------------------- netlist
# Nets: power nets get power symbols, others get net labels. None = not connected (no-connect flag).
POWER = {"+12V": "+12V", "+5V": "+5V", "+3V3": "+3V3", "GND": "GND"}

LIB_IDS = {"U1": "fuelsplit:ESP32_DevKit_38", "U2": "fuelsplit:KAmodTXS0108", "U3": "fuelsplit:TJA1055T",
           "U4": "fuelsplit:LM2596_Module", "J1": "fuelsplit:Car_KCAN_4"}

# ref: (lib_id, value, x, y, footprint, {pin: net})
devkit_nets = {str(i): None for i in range(1, 39)}
devkit_nets.update({"1": "+3V3", "14": "GND", "19": "+5V", "20": "GND", "26": "GND",
                    "30": "TXD_LV",  # IO17 TWAI TX
                    "31": "RXD_LV",  # IO16 TWAI RX
                    "25": "ERR_LV",  # IO21
                    "28": "STB_LV",  # IO18
                    "27": "EN_LV"})  # IO19
txs_nets = {str(i): None for i in range(1, 21)}
txs_nets.update({"1": "+3V3", "10": "+3V3", "11": "GND", "20": "+5V",
                 # PCB channel order follows the DevKit pin order (IO21, IO19, IO18, IO17, IO16) so the
                 # 3.3 V side needs no crossings; the breadboard used A1 TXD, A2 RXD, A3 ERR, A4 STB, A5 EN.
                 "9": "ERR_LV", "8": "EN_LV", "7": "STB_LV", "6": "TXD_LV", "5": "RXD_LV",          # A1..A5
                 "19": "ERR_HV", "18": "EN_HV", "17": "STB_HV", "16": "TXD_HV", "15": "RXD_HV"})  # B1..B5
COMPONENTS = {
    "U1": (LIB_IDS["U1"], "ESP32 DevKit 38-pin (ESP-32U)", 60.96, 96.52,
           "fuelsplit:ESP32_DevKitC_38_W25.4mm", devkit_nets),
    "U2": (LIB_IDS["U2"], "KAmodTXS0108", 137.16, 93.98, "fuelsplit:KAmodTXS0108_2x10_W12.7mm", txs_nets),
    "U3": (LIB_IDS["U3"], "TJA1055T", 215.9, 93.98, "Package_SO:SOIC-14_3.9x8.7mm_P1.27mm",
           {"10": "+5V", "2": "TXD_HV", "3": "RXD_HV", "4": "ERR_HV", "5": "STB_HV", "6": "EN_HV",
            "13": "GND", "14": "BAT", "1": None, "7": "WAKE", "8": "RTH", "9": "RTL",
            "11": "CANH", "12": "CANL"}),
    "U4": (LIB_IDS["U4"], "KAmod LM2596, set to 5.1 V", 137.16, 149.86, "fuelsplit:KAmod_LM2596_17.78x40.64mm",
           {"1": "+12V", "2": "GND", "3": "+5V", "4": "GND"}),
    "J1": (LIB_IDS["J1"], "To car", 261.62, 96.52,
           "TerminalBlock_Phoenix:TerminalBlock_Phoenix_MKDS-1,5-4-5.08_1x04_P5.08mm_Horizontal",
           {"1": "VIN_RAW", "2": "GND", "3": "CANL", "4": "CANH"}),
    # reverse-polarity protection: series 1N4007 (~0.8 V drop, 1 A; load < 0.2 A at 12 V)
    "D1": ("Device:D", "1N4007", 91.44, 149.86, "Diode_THT:D_DO-41_SOD81_P10.16mm_Horizontal",
           {"1": "+12V", "2": "VIN_RAW"}),
}
R_FP = "Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal"
C_FP = "Capacitor_THT:C_Disc_D5.0mm_W2.5mm_P5.00mm"
PASSIVES = [  # ref, lib_id, value, x, top net, bottom net, footprint
    ("C1", "Device:C", "100n", 182.88, "+5V", "GND", C_FP),
    ("R1", "Device:R", "1k", 195.58, "+12V", "BAT", R_FP),
    ("C2", "Device:C", "100n", 208.28, "BAT", "GND", C_FP),
    ("R2", "Device:R", "10k", 220.98, "BAT", "WAKE", R_FP),
    ("R3", "Device:R", "1k", 233.68, "RTH", "CANH", R_FP),
    ("R4", "Device:R", "1k", 246.38, "RTL", "CANL", R_FP),
]
PASSIVE_Y = 149.86
for ref, lib_id, val, x, top, bot, fp in PASSIVES:
    COMPONENTS[ref] = (lib_id, val, x, PASSIVE_Y, fp, {"1": top, "2": bot})

# PWR_FLAG: nets driven only by connector / resistor pins: (net, x, y) of a standalone flag group.
FLAGS = [("+12V", 30.48, 160.02), ("GND", 53.34, 160.02), ("BAT", 76.2, 160.02)]

NOTES = """FuelSplit – breadboard prototype as built (verified 2026-12-20) + D1 reverse-polarity diode (2026-12-21)
- Never transmit on K-CAN: ESP32 TWAI runs in LISTEN_ONLY. TJA1055 itself in normal mode (STB=H, EN=H).
- Shifter channels: LV = A side (3.3 V), HV = B side (5 V). OE tied to 3V3 (always enabled).
  PCB order A1/B1 ERR, A2 EN, A3 STB, A4 TXD, A5 RXD (breadboard: TXD, RXD, ERR, STB, EN) – GPIOs unchanged.
- VIN_RAW: KL15 via mini fuse tap (fit a 1–2 A fuse, not the 10 A ones) in the car; the prototype uses
  quadlock pin 15 (permanent 12 V). D1 1N4007 = reverse-polarity protection (+12V ≈ VIN − 0.8 V).
  No TVS fitted: LM2596 and TJA1055 BAT are both rated 40 V.
- Buck module set to ~5.1 V before connecting (DevKit 5V pin alone gives only ~4.7 V; TJA1055 needs 4.75–5.25 V).
  It feeds the DevKit 5V pin, shifter VCCB and TJA1055 VCC.
- ESP-32U module has no PCB antenna: always connect the IPEX (U.FL) 2.4 GHz antenna.
- K-CAN idle: CANH ≈ 0 V, CANL ≈ 5 V. No 120 Ω termination; RTH/RTL 1 k (datasheet: 0.5–16 k).
- R1 1 k: NXP AH0801 recommends 1–2 k in series with BAT against car transients (breadboard: 220 Ω).
- Unpowered (ignition off) the TJA1055 does not disturb the bus (datasheet, features)."""


# ---------------------------------------------------------------- build
def build():
    lib_syms = {s[1].split(":")[-1]: s for s in custom_symbols()}
    embedded = []
    for s in custom_symbols():
        e = copy.deepcopy(s)
        e[1] = Q("fuelsplit:" + s[1])
        embedded.append(e)
    for lib, name in [("Device", "R"), ("Device", "C"), ("Device", "D"), ("power", "+12V"), ("power", "+5V"),
                      ("power", "+3V3"), ("power", "GND"), ("power", "PWR_FLAG")]:
        embedded.append(lib_symbol(lib, name))
    by_id = {str(s[1]): s for s in embedded}

    root = uid("sheet")
    items = []
    pwr_count = [0]

    def instance(lib_id, ref, value, x, y, footprint="", hide_ref=False, val_pos=None, ref_pos=None,
                 angle=0, val_just="left", hide_val=False, field_angle=0):
        sym = by_id[lib_id]
        pins = pins_of(sym)
        rx, ry = ref_pos or (x + 2.54, y - 1.27)
        vx, vy = val_pos or (x + 2.54, y + 1.27)
        node = ["symbol", ["lib_id", q(lib_id)], ["at", x, y, angle], ["unit", 1],
                ["exclude_from_sim", "no"], ["in_bom", "no" if hide_ref else "yes"], ["on_board", "yes"],
                ["dnp", "no"], ["uuid", uid("sym", ref)]]
        for name, val, px, py, hide, just in [("Reference", ref, rx, ry, hide_ref, "left"),
                                              ("Value", value, vx, vy, hide_val, val_just),
                                              ("Footprint", footprint, x, y, True, None),
                                              ("Datasheet", "", x, y, True, None),
                                              ("Description", "", x, y, True, None)]:
            p = ["property", q(name), q(val), ["at", px, py, field_angle if name == "Value" else 0]]
            if hide:
                p.append(["hide", "yes"])
            p.append(effects(just))
            node.append(p)
        for pn in pins:
            node.append(["pin", q(pn), ["uuid", uid("pin", ref, pn)]])
        node.append(["instances", ["project", q(PROJECT), ["path", q("/" + root), ["reference", q(ref)],
                                                            ["unit", 1]]]])
        items.append(node)
        return {pn: (x + px, y - py, a) for pn, (px, py, a) in pins.items()}

    def power(net, x, y, dx=0, dy=0):
        """Power symbol whose graphic points away from the pin, along (dx, dy)."""
        pwr_count[0] += 1
        ref = f"#PWR{pwr_count[0]:02d}"
        gnd = net == "GND"
        if dx == 0:  # vertical stub (or standalone): normal orientation
            angle = 0
            instance(f"power:{POWER[net]}", ref, net, x, y, hide_ref=True, ref_pos=(x, y),
                     val_pos=(x, y + 5.08) if gnd else (x, y - 3.81), val_just=None)
            return
        # sideways: + symbols point up by default, GND points down; KiCad angles are counter-clockwise
        angle = {(-1, False): 90, (1, False): 270, (1, True): 90, (-1, True): 270}[(dx, gnd)]
        instance(f"power:{POWER[net]}", ref, net, x, y, hide_ref=True, ref_pos=(x, y), angle=angle,
                 val_pos=(x + dx * 3.81, y), val_just="right" if dx > 0 else "left", hide_val=gnd,  # justify is mirrored by the rotation
                 field_angle=angle)

    def flag(x, y, key):
        instance("power:PWR_FLAG", f"#FLG{key}", "PWR_FLAG", x, y, hide_ref=True,
                 val_pos=(x, y - 3.81), ref_pos=(x, y), val_just=None)

    def wire(x1, y1, x2, y2, key):
        items.append(["wire", ["pts", ["xy", x1, y1], ["xy", x2, y2]],
                      ["stroke", ["width", 0], ["type", "default"]], ["uuid", uid("wire", key)]])

    def label(net, x, y, direction, key):
        if direction == "left":
            ang, just = 180, "right bottom"
        else:
            ang, just = 0, "left bottom"
        items.append(["label", q(net), ["at", x, y, ang], effects(just), ["uuid", uid("label", key)]])

    flag_n = 0
    for ref, (lib_id, value, x, y, fp, nets) in COMPONENTS.items():
        is_passive = lib_id.startswith("Device:")
        if lib_id == "Device:D":  # horizontal: K (pin 1) left, A (pin 2) right
            pins = instance(lib_id, ref, value, x, y, fp, ref_pos=(x - 2.54, y - 3.81),
                            val_pos=(x - 3.81, y + 5.08))
        elif is_passive:
            pins = instance(lib_id, ref, value, x, y, fp, ref_pos=(x + 2.54, y - 1.27),
                            val_pos=(x + 2.54, y + 1.27))
        elif ref.startswith("J"):
            pins = instance(lib_id, ref, value, x, y, fp, ref_pos=(x - 2.54, y - 7.62),
                            val_pos=(x - 2.54, y + 10.16))
        else:
            sym = by_id[lib_id]
            top = max(p[1] for p in pins_of(sym).values()) + G + 1.27
            bot = min(p[1] for p in pins_of(sym).values()) - G - 1.27
            hw = max(abs(p[0]) for p in pins_of(sym).values()) - G
            pins = instance(lib_id, ref, value, x, y, fp, ref_pos=(x - hw, y - top),
                            val_pos=(x - hw, y - bot + 1.27))
        for pn, (px, py, ang) in sorted(pins.items(), key=lambda kv: int(kv[0])):
            net = nets.get(pn)
            key = f"{ref}.{pn}"
            if net is None:
                items.append(["no_connect", ["at", px, py], ["uuid", uid("nc", key)]])
                continue
            # outward direction (opposite to where the pin points)
            dx, dy = {0: (-1, 0), 180: (1, 0), 90: (0, 1), 270: (0, -1)}[ang]
            ex, ey = px + dx * G, py + dy * G
            wire(px, py, ex, ey, key)
            if net in POWER:
                power(net, ex, ey, dx, dy)
            else:
                label(net, ex, ey, "left" if dx < 0 else "right", key)

    # PWR_FLAG groups: flag --wire-- net symbol / label, standing apart from the parts
    for i, (net, x, y) in enumerate(FLAGS):
        flag(x, y, i + 1)
        wire(x, y, x + 3 * G, y, f"flag{i}")
        if net in POWER:
            power(net, x + 3 * G, y)
        else:
            label(net, x + 3 * G, y, "right", f"flag{i}")
    items.append(["text", q("Power flags (ERC only)"), ["exclude_from_sim", "no"],
                  ["at", FLAGS[0][1] - G, FLAGS[0][2] - 7.62, 0], effects("left bottom"),
                  ["uuid", uid("flagtext")]])

    items.append(["text", q(NOTES), ["exclude_from_sim", "no"], ["at", 20.32, 22.86, 0],
                  effects("left top"), ["uuid", uid("notes")]])

    sch = ["kicad_sch", ["version", 20250610], ["generator", q("fuelsplit_gen")],
           ["generator_version", q("10.0")], ["uuid", root], ["paper", q("A4")],
           ["title_block", ["title", q("FuelSplit – K-CAN fuel splitter")], ["date", q("2026-12-22")],
            ["rev", q("B")], ["comment", 1, q("Breadboard prototype + reverse-polarity diode; generated by hardware/gen_schematic.py")]],
           ["lib_symbols"] + embedded] + items + [
        ["sheet_instances", ["path", q("/"), ["page", q("1")]]], ["embedded_fonts", "no"]]
    return sch, list(lib_syms.values())


def main():
    sch, custom = build()
    with open(os.path.join(HERE, PROJECT + ".kicad_sch"), "w", encoding="utf-8", newline="\n") as f:
        f.write(dump(sch) + "\n")
    lib = ["kicad_symbol_lib", ["version", 20251024], ["generator", q("fuelsplit_gen")],
           ["generator_version", q("10.0")]] + custom
    with open(os.path.join(HERE, PROJECT + ".kicad_sym"), "w", encoding="utf-8", newline="\n") as f:
        f.write(dump(lib) + "\n")
    with open(os.path.join(HERE, "sym-lib-table"), "w", encoding="utf-8", newline="\n") as f:
        f.write('(sym_lib_table\n\t(version 7)\n\t(lib (name "fuelsplit")(type "KiCad")'
                '(uri "${KIPRJMOD}/fuelsplit.kicad_sym")(options "")(descr "FuelSplit custom symbols"))\n)\n')
    pro = os.path.join(HERE, PROJECT + ".kicad_pro")
    if not os.path.exists(pro):  # KiCad fills in the rest on first save
        with open(pro, "w", encoding="utf-8", newline="\n") as f:
            json.dump({"meta": {"filename": PROJECT + ".kicad_pro", "version": 3}}, f, indent=2)
    print("wrote", os.path.join(HERE, PROJECT + ".kicad_sch"))


if __name__ == "__main__":
    main()
