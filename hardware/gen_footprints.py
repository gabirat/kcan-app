#!/usr/bin/env python3
"""Generate the FuelSplit footprint library (hardware/fuelsplit.pretty) for the plug-in modules.

Run:  python hardware/gen_footprints.py
Dimensions measured by Gabriel (2026-12-21); origin = pad 1, KiCad PCB coordinates (y down).
- ESP32 DevKit (38 pin): two 1x19 rows, 2.54 mm pitch, rows 25.4 mm apart. Plugged into female
  sockets so it can be removed. Pads 1-19 left row (3V3..5V), 20-38 right row (GND..CLK),
  matching the schematic symbol; USB-C at the bottom (pin 19 / 38 end).
- KAmod LM2596 step-down: header pins in the 4 corners, measured ~17.5 x ~40.0 mm. The module sits in
  a breadboard, so the pins must be on the 2.54 mm grid: 17.78 x 40.64 mm (7 x 16 holes). Holes are
  1.6 mm so that a module with exactly 17.5 x 40.0 mm still goes in. Input end on top: IN- left, IN+ right; output end: OUT- left, OUT+ right.
- KAmodTXS0108: 2x10 pins 2.54 mm, rows ~12.3 mm measured -> 12.7 mm (breadboard grid).
"""
import os
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.join(HERE, "fuelsplit.pretty")


def n(v):
    s = f"{v:.3f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def uid(*parts):
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "fuelsplit-fp/" + "/".join(map(str, parts))))


def rect(x1, y1, x2, y2, layer, width, key):
    return (f'\t(fp_rect (start {n(x1)} {n(y1)}) (end {n(x2)} {n(y2)})\n'
            f'\t\t(stroke (width {n(width)}) (type solid)) (fill no) (layer "{layer}") (uuid "{uid(key, layer)}"))\n')


def text(kind, value, x, y, layer, key, hide=False):
    h = " (hide yes)" if hide else ""
    return (f'\t(property "{kind}" "{value}" (at {n(x)} {n(y)} 0) (layer "{layer}"){h} (uuid "{uid(key, kind)}")\n'
            f'\t\t(effects (font (size 1 1) (thickness 0.15))))\n')


def fp_text(s, x, y, layer, key):
    return (f'\t(fp_text user "{s}" (at {n(x)} {n(y)} 0) (layer "{layer}") (uuid "{uid(key, s)}")\n'
            f'\t\t(effects (font (size 1 1) (thickness 0.15))))\n')


def pad(num, x, y, drill, size, key, square=False):
    shape = "rect" if square else "circle"
    return (f'\t(pad "{num}" thru_hole {shape} (at {n(x)} {n(y)}) (size {n(size)} {n(size)}) (drill {n(drill)})\n'
            f'\t\t(layers "*.Cu" "*.Mask") (remove_unused_layers no) (uuid "{uid(key, "pad", num)}"))\n')


def footprint(name, descr, tags, pads, body, courtyard, ref_at, val_at, notes=()):
    out = [f'(footprint "{name}"\n\t(version 20241229)\n\t(generator "fuelsplit_gen")\n'
           f'\t(generator_version "10.0")\n\t(layer "F.Cu")\n\t(descr "{descr}")\n\t(tags "{tags}")\n']
    out.append(text("Reference", "REF**", *ref_at, "F.SilkS", name))
    out.append(text("Value", name, *val_at, "F.Fab", name))
    out.append(text("Datasheet", "", 0, 0, "F.Fab", name + "ds", hide=True))
    out.append(text("Description", descr, 0, 0, "F.Fab", name + "de", hide=True))
    out.append("\t(attr through_hole)\n")
    x1, y1, x2, y2 = body
    out.append(rect(x1, y1, x2, y2, "F.Fab", 0.1, name + "fab"))
    out.append(rect(x1 - 0.11, y1 - 0.11, x2 + 0.11, y2 + 0.11, "F.SilkS", 0.12, name + "silk"))
    cx1, cy1, cx2, cy2 = courtyard
    out.append(rect(cx1, cy1, cx2, cy2, "F.CrtYd", 0.05, name + "crt"))
    for i, (s, x, y) in enumerate(notes):
        out.append(fp_text(s, x, y, "F.SilkS", f"{name}note{i}"))
    out.extend(pads)
    out.append("\t(embedded_fonts no)\n)\n")
    return "".join(out)


def devkit():
    name = "ESP32_DevKitC_38_W25.4mm"
    pitch, row = 2.54, 25.4
    pads = [pad(i + 1, 0, i * pitch, 1.0, 1.7, name, square=(i == 0)) for i in range(19)]
    pads += [pad(20 + i, row, i * pitch, 1.0, 1.7, name) for i in range(19)]
    # DevKit board ends ~1 mm beyond the first / last pin (breadboard photos); 1x19 sockets reach 1.3 mm.
    # The USB-C shell sticks out ~1.5 mm further, so pin 19 belongs within ~3 mm of the board edge.
    body = (-1.3, -1.3, row + 1.3, 18 * pitch + 1.3)
    court = (body[0] - 0.5, body[1] - 0.5, body[2] + 0.5, body[3] + 0.5)
    return name, footprint(
        name, "ESP32 DevKitC 38 pin (WROOM-32U), 2x19 pins 2.54 mm, rows 25.4 mm apart; use 1x19 female sockets",
        "ESP32 DevKitC module socket", pads, body, court,
        ref_at=(row / 2, 9 * pitch), val_at=(row / 2, 10 * pitch),
        notes=[("USB", row / 2, 18 * pitch - 1.5), ("ANT", row / 2 + 5, 1.5)])


def buck():
    name = "KAmod_LM2596_17.78x40.64mm"
    w, h = 17.78, 40.64
    pads = [pad(1, w, 0, 1.6, 2.6, name, square=True),  # IN+
            pad(2, 0, 0, 1.6, 2.6, name),               # IN-
            pad(3, w, h, 1.6, 2.6, name),               # OUT+
            pad(4, 0, h, 1.6, 2.6, name)]               # OUT-
    body = (-1.6, -1.4, w + 1.6, h + 1.4)  # ~21 x 43 mm module
    court = (body[0] - 0.5, body[1] - 0.5, body[2] + 0.5, body[3] + 0.5)
    return name, footprint(
        name, "KAmod LM2596 step-down module, corner header pins 17.78 x 40.64 mm (7 x 16 breadboard holes), oversize drills",
        "LM2596 buck module", pads, body, court, ref_at=(w / 2, -3), val_at=(w / 2, h + 3),
        notes=[("IN-", 2.5, 2.5), ("IN+", w - 2.5, 2.5), ("OUT-", 3.0, h - 2.5), ("OUT+", w - 3.0, h - 2.5),
               ("SET TO 5.1 V FIRST", w / 2, h / 2)])


def txs0108():
    """Kamami KAmodTXS0108, component side up, OE/GND end on top (as on the breadboard photo):
    A header on the right (pads 1-10: OE, A8..A1, VCCA), B header on the left (pads 11-20: GND, B8..B1,
    VCCB). Rows measured ~12.3 mm; it fits a breadboard, so 12.7 mm (5 x 2.54)."""
    name = "KAmodTXS0108_2x10_W12.7mm"
    pitch, row = 2.54, 12.7
    pads = [pad(1 + i, row, i * pitch, 1.0, 1.7, name, square=(i == 0)) for i in range(10)]
    pads += [pad(11 + i, 0, i * pitch, 1.0, 1.7, name) for i in range(10)]
    body = (-1.9, -2.0, row + 1.9, 9 * pitch + 2.0)  # approx. board outline
    court = (body[0] - 0.5, body[1] - 0.5, body[2] + 0.5, body[3] + 0.5)
    return name, footprint(
        name, "Kamami KAmodTXS0108 (TXS0108E) level shifter module, 2x10 pins 2.54 mm, rows 12.7 mm apart",
        "TXS0108 level shifter module", pads, body, court,
        ref_at=(row / 2, -3.5), val_at=(row / 2, 9 * pitch + 3.5),
        notes=[("OE", row - 3.0, 0), ("GND", 3.6, 0), ("VCCA", row - 3.9, 9 * pitch), ("VCCB", 3.9, 9 * pitch)])


def main():
    os.makedirs(LIB, exist_ok=True)
    for name, data in (devkit(), buck(), txs0108()):
        with open(os.path.join(LIB, name + ".kicad_mod"), "w", encoding="utf-8", newline="\n") as f:
            f.write(data)
        print("wrote", name)
    with open(os.path.join(HERE, "fp-lib-table"), "w", encoding="utf-8", newline="\n") as f:
        f.write('(fp_lib_table\n\t(version 7)\n\t(lib (name "fuelsplit")(type "KiCad")'
                '(uri "${KIPRJMOD}/fuelsplit.pretty")(options "")(descr "FuelSplit module footprints"))\n)\n')


if __name__ == "__main__":
    main()
