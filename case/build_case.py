# SPDX-License-Identifier: GPL-2.0-or-later
"""Printed case for a Raspberry Pi Zero W, with or without pin header.

Two variants, chosen by the environment variable PI_CASE:
    header (default)  board with soldered 2x20 pin header, 19 mm high
    slim              board without pin header, 10.7 mm high; built with
                      build_case_slim.py, files named pi-zero-case-slim...

Builds the two case parts around a board model "Raspberry PI Zero W.step"
(a STEP model of the board; not part of this repository, see README.md),
checks that they do not touch the board or each other, and writes
    pi-zero-case.FCStd                  (board + Cover + Bottom, assembled)
    pi-zero-case-cover.stl              (print orientation: top face on the bed)
    pi-zero-case-bottom.stl             (print orientation: floor on the bed)
Run in this folder (close pi-zero-case.FCStd in FreeCAD first):
    freecadcmd build_case.py

Coordinates as in the STEP: board corner at the origin, X along the long edge
(microSD end at X=0, camera end at X=65; that end wall is closed), Y across (HDMI/USB edge at Y=0,
pin header edge at Y=30), Z up (board bottom Z=-0.01, top Z=1.61).

Design (printed, screws, pin header covered, round edges,
HDMI/USB sockets flush with the outside): rounded cover over board and pin
header, vent slots over the chip; the bottom is a lid that sits inside the
cover walls, with 4 posts under the mounting holes and matching vent slots.
Front (HDMI/USB side) as a sandwich: the outer face is at the socket fronts
(Y=-0.65, 0.65 mm past the board edge), cover wall above the board, the board
edge visible as a recessed line, a lid lip below the board.
4 x M2.5 x 12 countersunk screws (DIN 7991) from below through lid and board cut their
own thread in the cover posts.
"""

import os

import FreeCAD as App
import Import
import MeshPart
import Part

HERE = os.path.dirname(os.path.abspath(__file__))
VARIANT = os.environ.get("PI_CASE", "header")
assert VARIANT in ("header", "slim"), VARIANT
SLIM = VARIANT == "slim"
NAME = "pi-zero-case-slim" if SLIM else "pi-zero-case"
STEP = os.path.join(HERE, "Raspberry PI Zero W.step")

# ---- parameters (mm) ----
GAP = 0.5            # air between board edge and wall
GAP_CAM = 1.5        # camera end: the camera connector sticks out ~1 mm past the board
FRONT_OUT = -0.65    # front outer face = HDMI/USB socket fronts (flush)
FRONT_IN = 0.8       # inner face of the front wall above the board
FRONT_GAP = 0.2      # front wall / lid lip to board top / bottom
LIP_T = 1.0          # lid lip thickness (front, below the board)
WALL = 2.0           # side walls
TOP = 2.0            # cover top plate
AIR_ABOVE = 0.6 if SLIM else 1.0   # above the tallest part: HDMI socket (slim) / pin tips
R_CORNER = 2.0       # outer corners seen from above; <= WALL so the end walls close at the flush front
R_TOP = 0.8          # rounded top edges = R_BOTTOM
R_BOTTOM = 0.8       # rounded lower outer edge of the cover
FLOOR = 2.0 if SLIM else 3.0     # lid thickness
POST_H = 1.2 if SLIM else 3.0    # board height above the lid (pin tails need 1.4, the HDMI shell alone 0.55)
POST_D = 6.0         # posts = the board's copper keep-out around the holes
LID_CLEAR = 0.2      # lid to cover walls, each side
SCREW_CLEAR = 2.9    # M2.5 clearance hole
PILOT = 2.2          # M2.5 thread-forming hole in PETG
PILOT_DEPTH = 4.5 if SLIM else 6.0   # slim: M2.5 x 8 screws, 1.4 mm of cover left above the hole
CSK_D = 5.6          # 90 deg countersink for M2.5 DIN 7991 (head 5.0) / DIN 965 (5.5): head flush or 0.3 deeper
PORT_MARGIN = 0.75   # around SD and camera
FLUSH_MARGIN = 0.3   # around the flush HDMI/USB sockets
R_WINDOW = 1.0       # window corner radius
VENT_W, VENT_L, VENT_PITCH, VENT_N = 2.0, 14.0, 4.0, 8   # vent slots

# ---- board data (from the STEP, see README) ----
BX, BY = 65.0, 30.0
BB, BT = -0.01, 1.61                 # board bottom/top in the STEP (1.62 thick)
HOLES = [(3.5, 3.5), (61.5, 3.5), (3.5, 26.5), (61.5, 26.5)]
PINS_TOP = 9.98
HEADER_LABEL = "HDRV40"              # the pin header solid in the STEP; left out in the slim variant
HDMI = (6.88, 18.12, -0.55, 4.9)     # x0, x1, z0, z1
USB = [(37.51, 45.29, 0.94, 4.34), (50.11, 57.89, 0.94, 4.34)]
SD_Y = (10.91, 22.86)
VENT_CENTER = (32.75, 13.0)          # over the SoC (19.7-45.8 x 7-19)

# ---- derived ----
IX0, IX1, IY1 = -GAP, BX + GAP_CAM, BY + GAP  # inner walls (front: FRONT_IN)
X0, X1, Y0, Y1 = IX0 - WALL, IX1 + WALL, FRONT_OUT, IY1 + WALL  # outside
PARTS_TOP = HDMI[3] if SLIM else PINS_TOP   # tallest part on the board
Z_CAV_TOP = PARTS_TOP + AIR_ABOVE
Z_TOP = Z_CAV_TOP + TOP
Z_LID_TOP = BB - POST_H
Z_BOT = Z_LID_TOP - FLOOR


def box(x0, x1, y0, y1, z0, z1):
    return Part.makeBox(x1 - x0, y1 - y0, z1 - z0, App.Vector(x0, y0, z0))


def cyl(x, y, d, z0, z1):
    return Part.makeCylinder(d / 2, z1 - z0, App.Vector(x, y, z0))


def round_edges(shape, r, axis):
    """Fillet all edges of a box parallel to axis ('x', 'y' or 'z')."""
    i = "xyz".index(axis)
    edges = []
    for e in shape.Edges:
        d = e.Vertexes[1].Point - e.Vertexes[0].Point
        if abs(abs(d[i]) - d.Length) < 1e-6:
            edges.append(e)
    return shape.makeFillet(r, edges)


def rbox(x0, x1, y0, y1, z0, z1, r, axis="z"):
    return round_edges(box(x0, x1, y0, y1, z0, z1), r, axis)


def make_cover():
    s = rbox(X0, X1, Y0, Y1, Z_BOT, Z_TOP, R_CORNER)
    top = [e for e in s.Edges if abs(e.BoundBox.ZMin - Z_TOP) < 1e-6 and abs(e.BoundBox.ZMax - Z_TOP) < 1e-6]
    s = s.makeFillet(R_TOP, top)
    bot = [e for e in s.Edges if abs(e.BoundBox.ZMin - Z_BOT) < 1e-6 and abs(e.BoundBox.ZMax - Z_BOT) < 1e-6]
    s = s.makeFillet(R_BOTTOM, bot)
    s = s.cut(box(IX0, IX1, FRONT_IN, IY1, Z_BOT - 1, Z_CAV_TOP))
    # front below the wall: open between the end walls (board edge + lid lip)
    s = s.cut(box(IX0, IX1, Y0 - 1, FRONT_IN + 0.01, Z_BOT - 1, BT + FRONT_GAP))
    for x, y in HOLES:
        s = s.fuse(cyl(x, y, POST_D, BT, Z_CAV_TOP + 0.1))
    for x, y in HOLES:
        s = s.cut(cyl(x, y, PILOT, BT - 0.1, BT + PILOT_DEPTH))
    # flush windows in the front wall, open downwards into the board-edge line
    f = FLUSH_MARGIN
    for x0, x1, _z0, z1 in [HDMI] + USB:
        s = s.cut(rbox(x0 - f, x1 + f, Y0 - 1, FRONT_IN + 0.1, 0, z1 + f, R_WINDOW, "y"))
    m = PORT_MARGIN
    s = s.cut(rbox(X0 - 1, IX0 + 0.1, SD_Y[0] - 1, SD_Y[1] + 1, -0.4, 4.6, R_WINDOW, "x"))
    # camera end closed: no camera is used
    for v in vents():
        s = s.cut(v.translated(App.Vector(0, 0, Z_CAV_TOP - 1)))
    return s.removeSplitter()


def vents():
    cx, cy = VENT_CENTER
    out = []
    for i in range(VENT_N):
        x = cx + (i - (VENT_N - 1) / 2) * VENT_PITCH
        out.append(rbox(x - VENT_W / 2, x + VENT_W / 2, cy - VENT_L / 2, cy + VENT_L / 2,
                        0, TOP + 2, VENT_W / 2 - 0.01))
    return out


def make_bottom():
    c = LID_CLEAR
    s = box(IX0 + c, IX1 - c, Y0, IY1 - c, Z_BOT, Z_LID_TOP)
    # front lip up to just under the board, flush with the cover; relief under HDMI
    lip = box(IX0 + c, IX1 - c, Y0, Y0 + LIP_T, Z_LID_TOP - 0.1, BB - FRONT_GAP)
    f = FLUSH_MARGIN
    lip = lip.cut(box(HDMI[0] - f, HDMI[1] + f, Y0 - 1, Y0 + LIP_T + 1, HDMI[2] - f, BB))
    s = s.fuse(lip)
    front_bottom = [e for e in s.Edges if abs(e.BoundBox.YMax - Y0) < 1e-6 and abs(e.BoundBox.YMin - Y0) < 1e-6
                    and abs(e.BoundBox.ZMax - Z_BOT) < 1e-6 and abs(e.BoundBox.ZMin - Z_BOT) < 1e-6]
    s = s.makeFillet(R_BOTTOM, front_bottom)
    for x, y in HOLES:
        s = s.fuse(cyl(x, y, POST_D, Z_LID_TOP, BB))
    for x, y in HOLES:
        s = s.cut(cyl(x, y, SCREW_CLEAR, Z_BOT - 1, 1))
        csk_depth = (CSK_D - SCREW_CLEAR) / 2      # 90 deg cone down to the clearance hole
        s = s.cut(Part.makeCone(CSK_D / 2 + 0.5, SCREW_CLEAR / 2, csk_depth + 0.5, App.Vector(x, y, Z_BOT - 0.5)))
    for v in vents():
        s = s.cut(v.translated(App.Vector(0, 0, Z_BOT - 1)))
    return s.removeSplitter()


def global_solids(doc):
    out = []
    for o in doc.Objects:
        if o.TypeId == "Part::Feature" and o.Shape.Solids:
            sh = o.Shape.copy()
            sh.Placement = o.getGlobalPlacement()
            out.append((o.Label, sh))
    return out


def clashes(part, board_solids):
    hits = []
    for label, sh in board_solids:
        if not part.BoundBox.intersect(sh.BoundBox):
            continue
        v = part.common(sh).Volume
        if v > 1e-4:
            hits.append((label, round(v, 4)))
    return hits


def export_stl(shape, path):
    mesh = MeshPart.meshFromShape(Shape=shape, LinearDeflection=0.01, AngularDeflection=0.1)
    mesh.write(path)


def main():
    doc = App.newDocument("PiZeroCase")
    Import.insert(STEP, doc.Name)
    if SLIM:
        header = [o for o in doc.Objects if o.Label.startswith(HEADER_LABEL)]
        assert len(header) == 1, [o.Label for o in header]
        doc.removeObject(header[0].Name)
    board = global_solids(doc)
    cover, bottom = make_cover(), make_bottom()
    for name, shp in (("Cover", cover), ("Bottom", bottom)):
        assert shp.isValid() and len(shp.Solids) == 1, name
        doc.addObject("Part::Feature", name).Shape = shp
    print(f"Cover  {cover.BoundBox}  volume {cover.Volume:.0f} mm3")
    print(f"Bottom {bottom.BoundBox}  volume {bottom.Volume:.0f} mm3")
    print("CLASH cover:", clashes(cover, board) or "none")
    print("CLASH bottom:", clashes(bottom, board) or "none")
    print("CLASH cover/bottom:", round(cover.common(bottom).Volume, 4))
    print(f"variant {VARIANT}: air above the tallest part {Z_CAV_TOP - PARTS_TOP:.2f}, outside {X1 - X0:.1f} x {Y1 - Y0:.1f} x {Z_TOP - Z_BOT:.2f}")

    # print orientation: cover upside down, both on Z=0
    c = cover.copy()
    c.rotate(App.Vector(0, 0, 0), App.Vector(1, 0, 0), 180)
    c.translate(App.Vector(0, 0, -c.BoundBox.ZMin))
    b = bottom.copy()
    b.translate(App.Vector(0, 0, -b.BoundBox.ZMin))
    export_stl(c, os.path.join(HERE, NAME + "-cover.stl"))
    export_stl(b, os.path.join(HERE, NAME + "-bottom.stl"))
    doc.recompute()
    doc.saveAs(os.path.join(HERE, NAME + ".FCStd"))
    print("saved", doc.FileName)


main()
