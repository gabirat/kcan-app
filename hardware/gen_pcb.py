#!/usr/bin/env python3
"""Generate hardware/fuelsplit.kicad_pcb: placement, nets, routing (own grid router), GND pours.

Run with KiCad's Python (it needs the pcbnew module):
  "C:\\Program Files\\KiCad\\10.0\\bin\\python.exe" hardware/gen_pcb.py
Then check:  kicad-cli pcb drc --severity-all hardware/fuelsplit.kicad_pcb

The netlist comes from the schematic (kicad-cli sch export netlist), so regenerate the schematic
first. Footprints are linked to the schematic symbols (Update PCB from Schematic works in KiCad).
Placement is the table PLACE below (mm, top view, rotation in degrees counter-clockwise).
Once the board is edited by hand in KiCad, stop regenerating it.
"""
import heapq
import math
import os
import re
import subprocess
import sys

import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
SCH = os.path.join(HERE, "fuelsplit.kicad_sch")
PCB = os.path.join(HERE, "fuelsplit.kicad_pcb")
KICAD = r"C:\Program Files\KiCad\10.0"
KICAD_CLI = os.path.join(KICAD, "bin", "kicad-cli.exe")
STD_FP = os.path.join(KICAD, "share", "kicad", "footprints")

# ---------------------------------------------------------------- board
BX0, BY0, BX1, BY1 = 100.0, 100.0, 199.5, 160.0      # outline (mm); < 100 x 100 = cheapest fab tier
EDGE_CLEAR = 0.5
CLEAR = 0.25                                          # copper clearance used by the router
VIA_D, VIA_DRILL = 0.8, 0.4
WIDTH = {"+5V": 0.8, "+12V": 1.0, "VIN_RAW": 1.0, "+3V3": 0.5,
         "CANH": 0.4, "CANL": 0.4, "BAT": 0.4}
SIGNAL_W = 0.3
BOTTOM_COST = 2.5                                     # keep tracks on top, the bottom is the GND plane
STITCH = 10.16                                        # pitch of the GND stitching vias

# ref: (library, footprint, x, y, rotation)
PLACE = {
    "U1": ("fuelsplit", "ESP32_DevKitC_38_W25.4mm", 109.4, 111.48, 0),     # pad 1 (3V3); USB at the board edge
    "U2": ("fuelsplit", "KAmodTXS0108_2x10_W12.7mm", 152.2, 144.5, 180),   # A side faces U1
    "U3": ("Package_SO", "SOIC-14_3.9x8.7mm_P1.27mm", 161.5, 127.0, 0),
    "U4": ("fuelsplit", "KAmod_LM2596_17.78x40.64mm", 197.24, 140.2, 270),  # input end on the right
    "J1": ("TerminalBlock_Phoenix", "TerminalBlock_Phoenix_MKDS-1,5-4-5.08_1x04_P5.08mm_Horizontal",
           194.0, 127.5, 90),    # pin 1 (12 V) at the bottom; wire openings face the board edge
    "D1": ("Diode_THT", "D_DO-41_SOD81_P10.16mm_Horizontal", 182.4, 135.3, 90),
    "R1": ("Resistor_THT", "R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", 178.2, 134.0, 90),
    "R2": ("Resistor_THT", "R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", 169.7, 136.3, 180),
    "R3": ("Resistor_THT", "R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", 170.4, 133.0, 90),
    "R4": ("Resistor_THT", "R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", 174.2, 134.0, 90),
    "C1": ("Capacitor_THT", "C_Disc_D5.0mm_W2.5mm_P5.00mm", 166.9, 128.6, 270),   # at U3 VCC (pin 10)
    "C2": ("Capacitor_THT", "C_Disc_D5.0mm_W2.5mm_P5.00mm", 167.3, 122.4, 90),    # at U3 BAT (pin 14)
}
# board-only parts: mounting holes and the antenna-cable tie anchor
EXTRA = [("H1", "MountingHole", "MountingHole_3.2mm_M3", 104.0, 104.0),
         ("H2", "MountingHole", "MountingHole_3.2mm_M3", 104.0, 156.0),
         ("H3", "MountingHole", "MountingHole_3.2mm_M3", 195.0, 104.0),
         ("H4", "MountingHole", "MountingHole_3.2mm_M3", 195.0, 134.3),
         ("H5", "MountingHole", "MountingHole_2.2mm_M2", 128.0, 104.0),
         ("H6", "MountingHole", "MountingHole_2.2mm_M2", 134.0, 104.0)]
SILK = [("FuelSplit K-CAN  rev B", 162.0, 103.5, 0, 1.2),
        ("LISTEN ONLY - never TX", 162.0, 106.0, 0, 0.8),
        ("ANT cable tie", 131.0, 107.5, 0, 0.8),
        ("CANH", 188.0, 112.26, 0, 1.0), ("CANL", 188.0, 117.34, 0, 1.0),
        ("GND", 188.0, 122.42, 0, 1.0), ("12V", 188.0, 127.5, 0, 1.0),
        ("12 V input: fuse 1-2 A", 162.0, 108.2, 0, 0.8)]
SHOW_VALUE = ["R1", "R2", "R3", "R4", "C1", "C2"]     # value printed inside the part outline
NET_ORDER = ["ERR_LV", "EN_LV", "STB_LV", "TXD_LV", "RXD_LV", "ERR_HV", "EN_HV", "STB_HV",
             "TXD_HV", "RXD_HV", "CANH", "CANL", "RTH", "RTL", "WAKE", "BAT", "+3V3", "VIN_RAW",
             "+12V", "+5V"]      # GND: pours + stitching vias only

mm = pcbnew.FromMM
um = pcbnew.ToMM


def V(x, y):
    return pcbnew.VECTOR2I(mm(x), mm(y))


# ---------------------------------------------------------------- netlist
def sexpr(text):
    stack = [[]]
    for t in re.findall(r'\(|\)|"(?:[^"\\]|\\.)*"|[^\s()"]+', text):
        if t == "(":
            stack.append([])
        elif t == ")":
            x = stack.pop()
            stack[-1].append(x)
        else:
            stack[-1].append(t[1:-1] if t[0] == '"' else t)
    return stack[0][0]


def find(node, key):
    return [e for e in node if isinstance(e, list) and e and e[0] == key]


def netlist():
    out = os.path.join(HERE, "_fuelsplit.net")
    subprocess.run([KICAD_CLI, "sch", "export", "netlist", "--format", "kicadsexpr", "-o", out, SCH],
                   check=True, capture_output=True)
    tree = sexpr(open(out, encoding="utf-8").read())
    os.remove(out)
    comps = {}
    for c in find(find(tree, "components")[0], "comp"):
        ref = find(c, "ref")[0][1]
        comps[ref] = {"value": find(c, "value")[0][1], "tstamp": find(c, "tstamps")[0][1]}
    nets = {}
    for n in find(find(tree, "nets")[0], "net"):
        full = find(n, "name")[0][1]
        nodes = [(find(nd, "ref")[0][1], find(nd, "pin")[0][1]) for nd in find(n, "node")]
        nets[full.lstrip("/")] = (full, nodes)
    return comps, nets


# ---------------------------------------------------------------- router
G = 0.254
OX, OY = 109.4, 111.48         # grid origin on a DevKit pad, so 2.54 mm pads sit on the grid
IX0, IX1 = math.ceil((BX0 - OX) / G), math.floor((BX1 - OX) / G)
IY0, IY1 = math.ceil((BY0 - OY) / G), math.floor((BY1 - OY) / G)
DIRS = [(1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1)]


def gx(i):
    return OX + i * G


def gy(j):
    return OY + j * G


class Shape:
    """Copper obstacle: kind 'rect' (cx, cy, hw, hh), 'circle' (cx, cy, r), 'seg' (x1, y1, x2, y2, hw)."""

    def __init__(self, kind, net, layers, *p):
        self.kind, self.net, self.layers, self.p = kind, net, layers, p

    def bbox(self):
        if self.kind == "rect":
            cx, cy, hw, hh = self.p
            return cx - hw, cy - hh, cx + hw, cy + hh
        if self.kind == "circle":
            cx, cy, r = self.p
            return cx - r, cy - r, cx + r, cy + r
        x1, y1, x2, y2, hw = self.p
        return min(x1, x2) - hw, min(y1, y2) - hw, max(x1, x2) + hw, max(y1, y2) + hw

    def dist(self, x, y):
        """Distance from (x, y) to the copper edge (<= 0 inside)."""
        if self.kind == "rect":
            cx, cy, hw, hh = self.p
            dx, dy = max(abs(x - cx) - hw, 0), max(abs(y - cy) - hh, 0)
            if dx == 0 and dy == 0:
                return -min(hw - abs(x - cx), hh - abs(y - cy))
            return math.hypot(dx, dy)
        if self.kind == "circle":
            cx, cy, r = self.p
            return math.hypot(x - cx, y - cy) - r
        x1, y1, x2, y2, hw = self.p
        vx, vy = x2 - x1, y2 - y1
        L2 = vx * vx + vy * vy
        t = 0 if L2 == 0 else max(0, min(1, ((x - x1) * vx + (y - y1) * vy) / L2))
        return math.hypot(x - x1 - t * vx, y - y1 - t * vy) - hw

    def cells(self, margin):
        x0, y0, x1, y1 = self.bbox()
        for i in range(max(IX0, math.floor((x0 - margin - OX) / G)), min(IX1, math.ceil((x1 + margin - OX) / G)) + 1):
            for j in range(max(IY0, math.floor((y0 - margin - OY) / G)), min(IY1, math.ceil((y1 + margin - OY) / G)) + 1):
                if self.dist(gx(i), gy(j)) < margin:
                    yield i, j


def pad_shape(pad, netname):
    c = pad.GetPosition()
    layers = [l for l, lid in ((0, pcbnew.F_Cu), (1, pcbnew.B_Cu)) if pad.IsOnLayer(lid)]
    bb = pad.GetBoundingBox()
    hw, hh = um(bb.GetWidth()) / 2, um(bb.GetHeight()) / 2
    if pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH:
        r = um(pad.GetDrillSize().x) / 2
        return Shape("circle", None, [0, 1], um(c.x), um(c.y), r)
    try:
        shape = pad.GetShape(pcbnew.F_Cu)
    except TypeError:
        shape = pad.GetShape()
    if shape == pcbnew.PAD_SHAPE_CIRCLE:
        return Shape("circle", netname, layers, um(c.x), um(c.y), hw)
    return Shape("rect", netname, layers, um(c.x), um(c.y), hw, hh)


class Router:
    def __init__(self, obstacles):
        self.obs = list(obstacles)
        self.paths = {}    # net -> list of paths; path = list of (i, j, layer)

    def blocked(self, net, hw):
        """Cells (i, j, layer) a track of half-width hw (or a via of radius hw) of `net` may not use."""
        bl = set()
        for o in self.obs:
            if o.net == net:
                continue
            m = hw + CLEAR + 0.04
            for i, j in o.cells(m):
                for l in o.layers:
                    bl.add((i, j, l))
        # board edge
        m = EDGE_CLEAR + hw + 0.02
        for i in range(IX0, IX1 + 1):
            for j in range(IY0, IY1 + 1):
                x, y = gx(i), gy(j)
                if x - BX0 < m or BX1 - x < m or y - BY0 < m or BY1 - y < m:
                    bl.add((i, j, 0))
                    bl.add((i, j, 1))
        return bl

    def route(self, net, pads, hw):
        """pads: list of Shape (own net). Connects them all; returns list of failures."""
        block = self.blocked(net, hw)
        vblock = self.blocked(net, VIA_D / 2)
        pad_cells = []
        for s in pads:
            cs = set()
            for i, j in s.cells(0.0):
                for l in s.layers:
                    if (i, j, l) not in block:
                        cs.add((i, j, l))
            if not cs:  # pad centre off-grid and tiny: take the nearest grid point
                cx, cy = s.p[0], s.p[1]
                i, j = round((cx - OX) / G), round((cy - OY) / G)
                cs = {(i, j, l) for l in s.layers}
            pad_cells.append(cs)
        tree = set(pad_cells[0])
        todo = list(range(1, len(pads)))
        paths, fails = [], []
        while todo:
            # nearest remaining pad to the tree
            def d(k):
                cx, cy = pads[k].p[0], pads[k].p[1]
                return min(math.hypot(gx(i) - cx, gy(j) - cy) for i, j, _ in tree)
            todo.sort(key=d)
            k = todo.pop(0)
            path = self.astar(tree, pad_cells[k], pads[k], block, vblock)
            if path is None:
                fails.append(k)
                tree |= pad_cells[k]   # keep going with the rest
                continue
            paths.append(path)
            tree |= set(path) | pad_cells[k]
        self.paths[net] = paths
        return fails

    def astar(self, sources, goals, goal_shape, block, vblock):
        gxc, gyc = goal_shape.p[0], goal_shape.p[1]
        ti, tj = (gxc - OX) / G, (gyc - OY) / G

        def h(i, j):
            dx, dy = abs(i - ti), abs(j - tj)
            return (dx + dy) + (math.sqrt(2) - 2) * min(dx, dy)

        openq, came, cost = [], {}, {}
        for s in sources:
            st = (s[0], s[1], s[2], 8)
            cost[st] = 0.0
            heapq.heappush(openq, (h(s[0], s[1]), 0.0, st))
            came[st] = None
        n = 0
        while openq:
            f, c, st = heapq.heappop(openq)
            if c > cost.get(st, 1e18):
                continue
            i, j, l, d = st
            if (i, j, l) in goals and came[st] is not None:
                out = []
                while st is not None:
                    out.append(st[:3])
                    st = came[st]
                return out[::-1]
            n += 1
            if n > 2_000_000:
                return None
            for nd, (di, dj) in enumerate(DIRS):
                ni, nj = i + di, j + dj
                if (ni, nj, l) in block:
                    continue
                if di and dj and ((i + di, j, l) in block or (i, j + dj, l) in block):
                    continue  # no corner cutting
                step = 1.4142 if di and dj else 1.0
                if l == 1:
                    step *= BOTTOM_COST
                if d != 8 and nd != d:
                    turn = min((nd - d) % 8, (d - nd) % 8)
                    step += 0.4 * turn
                ns = (ni, nj, l, nd)
                nc = c + step
                if nc < cost.get(ns, 1e18):
                    cost[ns] = nc
                    came[ns] = st
                    heapq.heappush(openq, (nc + h(ni, nj), nc, ns))
            nl = 1 - l
            if (i, j, 0) not in vblock and (i, j, 1) not in vblock:
                ns = (i, j, nl, 8)
                nc = c + 12.0
                if nc < cost.get(ns, 1e18):
                    cost[ns] = nc
                    came[ns] = st
                    heapq.heappush(openq, (nc + h(i, j), nc, ns))
        return None

    def commit(self, net, hw):
        """Turn the routed paths of `net` into obstacles for the following nets."""
        for path in self.paths.get(net, []):
            for (i1, j1, l1), (i2, j2, l2) in zip(path, path[1:]):
                if l1 != l2:
                    self.obs.append(Shape("circle", net, [0, 1], gx(i1), gy(j1), VIA_D / 2))
                else:
                    self.obs.append(Shape("seg", net, [l1], gx(i1), gy(j1), gx(i2), gy(j2), hw))


def simplify(path):
    """Merge collinear steps; returns list of ('seg', layer, pts) and ('via', x, y)."""
    out, run = [], [path[0]]
    for a, b in zip(path, path[1:]):
        if a[2] != b[2]:
            if len(run) > 1:
                out.append(("seg", run[0][2], run))
            out.append(("via", a[0], a[1]))
            run = [b]
        else:
            run.append(b)
    if len(run) > 1:
        out.append(("seg", run[0][2], run))
    res = []
    for item in out:
        if item[0] != "seg":
            res.append(item)
            continue
        pts = item[2]
        keep = [pts[0]]
        for k in range(1, len(pts) - 1):
            d1 = (pts[k][0] - keep[-1][0], pts[k][1] - keep[-1][1])
            d2 = (pts[k + 1][0] - pts[k][0], pts[k + 1][1] - pts[k][1])
            if d1[0] * d2[1] - d1[1] * d2[0] != 0:
                keep.append(pts[k])
        keep.append(pts[-1])
        res.append(("seg", item[1], keep))
    return res


# ---------------------------------------------------------------- build
def load_fp(lib, name):
    path = os.path.join(HERE, "fuelsplit.pretty") if lib == "fuelsplit" else os.path.join(STD_FP, lib + ".pretty")
    fp = pcbnew.FootprintLoad(path, name)
    if fp is None:
        sys.exit(f"footprint {lib}:{name} not found")
    fp.SetFPID(pcbnew.LIB_ID(lib, name))
    return fp


def main():
    comps, nets = netlist()
    board = pcbnew.NewBoard(PCB)
    ds = board.GetDesignSettings()
    netinfo = {}
    for name, (full, _) in nets.items():
        ni = pcbnew.NETINFO_ITEM(board, full)
        board.Add(ni)
        netinfo[name] = ni
    pin_net = {(r, p): n for n, (_, nodes) in nets.items() for r, p in nodes}

    # outline
    pts = [(BX0, BY0), (BX1, BY0), (BX1, BY1), (BX0, BY1)]
    for a, b in zip(pts, pts[1:] + pts[:1]):
        s = pcbnew.PCB_SHAPE(board)
        s.SetShape(pcbnew.SHAPE_T_SEGMENT)
        s.SetStart(V(*a))
        s.SetEnd(V(*b))
        s.SetLayer(pcbnew.Edge_Cuts)
        s.SetWidth(mm(0.1))
        board.Add(s)

    fps = {}
    for ref, (lib, name, x, y, rot) in PLACE.items():
        fp = load_fp(lib, name)
        fp.SetReference(ref)
        fp.SetValue(comps[ref]["value"])
        fp.SetPosition(V(x, y))
        fp.SetOrientationDegrees(rot)
        if fp.HasField("Description"):
            fp.SetField("Description", "")
        try:
            fp.SetPath(pcbnew.KIID_PATH("/" + comps[ref]["tstamp"]))
            fp.SetSheetfile("fuelsplit.kicad_sch")
            fp.SetSheetname("/")
        except Exception as e:  # older API
            print("note: could not link", ref, e)
        board.Add(fp)
        for pad in fp.Pads():
            n = pin_net.get((ref, pad.GetNumber()))
            if n:
                pad.SetNet(netinfo[n])
        fps[ref] = fp
    missing = set(comps) - set(PLACE)
    if missing:
        sys.exit(f"not placed: {sorted(missing)}")
    for ref, lib, name, x, y in EXTRA:
        fp = load_fp(lib, name)
        fp.SetReference(ref)
        fp.SetPosition(V(x, y))
        fp.Reference().SetVisible(False)
        fp.SetBoardOnly(True)
        fp.SetExcludedFromBOM(True)
        board.Add(fp)
        fps[ref] = fp
    for text, x, y, rot, size in SILK:
        t = pcbnew.PCB_TEXT(board)
        t.SetText(text)
        t.SetPosition(V(x, y))
        t.SetLayer(pcbnew.F_SilkS)
        t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
        t.SetTextThickness(mm(max(size * 0.15, 0.15)))
        if text in ("CANH", "CANL", "GND", "12V"):
            t.SetHorizJustify(pcbnew.GR_TEXT_H_ALIGN_RIGHT)
        board.Add(t)

    # obstacles = every pad / hole
    obstacles, own = [], {}
    for ref, fp in fps.items():
        for pad in fp.Pads():
            n = pin_net.get((ref, pad.GetNumber())) if ref in PLACE else None
            s = pad_shape(pad, n)
            obstacles.append(s)
            if n:
                own.setdefault(n, []).append(s)

    # keep +3V3 away from U1 pin 20, so its GND thermal gets its spokes on the top layer
    router = Router(obstacles + [Shape("circle", None, [0], 134.8, 110.0, 0.9)])
    report = []
    for net in NET_ORDER + [n for n in nets if n not in NET_ORDER]:
        if net == "GND" or net not in own or len(own[net]) < 2 or net.startswith("unconnected"):
            continue
        w = WIDTH.get(net, SIGNAL_W)
        fails = router.route(net, own[net], w / 2)
        router.commit(net, w / 2)
        report.append(f"{net:8s} w={w} pads={len(own[net])} paths={len(router.paths[net])}"
                      + (f"  FAILED pads {fails}" if fails else ""))
        print(report[-1], flush=True)

    # tracks / vias
    for net, paths in router.paths.items():
        w = WIDTH.get(net, SIGNAL_W)
        padmap = {(round((s.p[0] - OX) / G), round((s.p[1] - OY) / G)): s for s in own[net]}
        for path in paths:
            items = simplify(path)
            for it in items:
                if it[0] == "via":
                    v = pcbnew.PCB_VIA(board)
                    v.SetPosition(V(gx(it[1]), gy(it[2])))
                    v.SetWidth(mm(VIA_D))
                    v.SetDrill(mm(VIA_DRILL))
                    v.SetNet(netinfo[net])
                    board.Add(v)
                    continue
                layer = pcbnew.F_Cu if it[1] == 0 else pcbnew.B_Cu
                pts = [(gx(i), gy(j)) for i, j, _ in it[2]]
                # run the ends into pad centres they start / stop in
                for end in (0, -1):
                    x, y = pts[end]
                    for s in own[net]:
                        if it[1] in s.layers and s.dist(x, y) <= 0:
                            if end == 0:
                                pts.insert(0, (s.p[0], s.p[1]))
                            else:
                                pts.append((s.p[0], s.p[1]))
                            break
                for a, b in zip(pts, pts[1:]):
                    if a == b:
                        continue
                    t = pcbnew.PCB_TRACK(board)
                    t.SetStart(V(*a))
                    t.SetEnd(V(*b))
                    t.SetWidth(mm(w))
                    t.SetLayer(layer)
                    t.SetNet(netinfo[net])
                    board.Add(t)

    # GND pours, both layers
    for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
        z = pcbnew.ZONE(board)
        z.SetLayer(layer)
        z.SetNet(netinfo["GND"])
        ol = z.Outline()
        ol.NewOutline()
        for x, y in pts_rect():
            ol.Append(mm(x), mm(y))
        z.SetLocalClearance(mm(0.3))
        z.SetMinThickness(mm(0.25))
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
        z.SetThermalReliefGap(mm(0.4))
        z.SetThermalReliefSpokeWidth(mm(0.5))
        board.Add(z)
    # solid connection for the SOIC GND pin (a thermal there gets only one spoke)
    for pad in fps["U3"].Pads():
        if pad.GetNumber() == "13":
            pad.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)
    place_texts(fps)
    print("stitching vias:", stitch(board, router, netinfo["GND"]))

    pcbnew.SaveBoard(PCB, board)
    # fill the pours on the reloaded board (filling the in-memory board ignored the NPTH holes)
    board = pcbnew.LoadBoard(PCB)
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
    pcbnew.SaveBoard(PCB, board)
    print("wrote", PCB)


def stitch(board, router, net):
    """GND vias on a regular grid (plus next to U3) wherever both layers are free."""
    blocked = router.blocked(None, VIA_D / 2)     # None: keep clear of the GND pads too
    n, step = 0, round(STITCH / G)
    cells = [(i, j) for i in range(IX0 + 6, IX1, step) for j in range(IY0 + 6, IY1, step)]
    cx, cy = 161.5, 124.46                         # under U3, beside its GND pin (13)
    cells.insert(0, (round((cx - OX) / G), round((cy - OY) / G)))
    for i, j in cells:
        near = [(i + a, j + b) for r in range(4) for a in range(-r, r + 1) for b in range(-r, r + 1)]
        spot = next((c for c in near if (*c, 0) not in blocked and (*c, 1) not in blocked), None)
        if not spot:
            continue
        v = pcbnew.PCB_VIA(board)
        v.SetPosition(V(gx(spot[0]), gy(spot[1])))
        v.SetWidth(mm(VIA_D))
        v.SetDrill(mm(VIA_DRILL))
        v.SetNet(net)
        board.Add(v)
        n += 1
    return n


def place_texts(fps):
    """Reference / value positions the footprint defaults get wrong."""
    def put(t, x, y, rot=0, size=1.0):
        t.SetPosition(V(x, y))
        t.SetTextAngleDegrees(rot)
        t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
        t.SetTextThickness(mm(0.15))
    put(fps["J1"].Reference(), 190.0, 131.6)
    put(fps["U4"].Reference(), 160.5, 149.0, 0)
    put(fps["U2"].Reference(), 145.85, 133.0)
    for ref, x, y in (("R1", 178.2, 121.9), ("R3", 170.4, 120.9), ("R4", 174.2, 121.9), ("D1", 182.4, 122.8),
                      ("R2", 172.0, 136.4), ("C1", 164.6, 133.0), ("C2", 167.3, 115.6)):
        put(fps[ref].Reference(), x, y)
    for ref in SHOW_VALUE:
        a, b = [p.GetPosition() for p in sorted(fps[ref].Pads(), key=lambda p: p.GetNumber())]
        t = fps[ref].Value()
        t.SetLayer(pcbnew.F_SilkS)
        put(t, um(a.x + b.x) / 2, um(a.y + b.y) / 2, 90 if a.x == b.x else 0, 0.8)


def pts_rect():
    return [(BX0, BY0), (BX1, BY0), (BX1, BY1), (BX0, BY1)]


if __name__ == "__main__":
    main()
