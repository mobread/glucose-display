"""
Parametric back shell for the Waveshare ESP32-P4-WIFI6-Touch-LCD-5.

Coordinates match the vendor STEP (ESP32-P4-WIFI6-Touch-LCD-5_3d-20260812.stp):
  X = short axis (70.7 glass), Y = long axis (126.9 glass, USB-C end at -Y),
  Z = 0 near the panel, glass front face at Z = +3.0, PCB back face at Z = -4.6.

Design: an open tub. The glass drops in flush with the rim; the board's own
M2.5 standoffs screw down onto bosses in the floor, so nothing presses the glass.
Print it floor-down, opening up, no supports.

Usage:  python case.py            -> case.step, case.stl
        python case.py board.stp  -> also reports collisions with the board model
"""
import sys
import cadquery as cq

# ---------------- parameters (mm) ----------------
WALL = 2.0            # side wall thickness
FLOOR = 2.0           # back plate thickness
GAP = 0.25            # glass-to-wall clearance per side
BACK_CLEAR = 1.5      # space between the tallest part (2x20 header) and the floor

HEADER_CUTOUT = True  # open the back over the 2x20 header so you can plug wires in
VENTS = True          # slots in the back over the ESP32-P4
MIC_HOLES = True      # small holes in the side walls at both mics

SCREW_HOLE = 2.8      # M2.5 clearance
CB_DIA, CB_DEPTH = 5.2, 2.6   # counterbore for M2.5 cap/pan head (leaves ~2 mm under the head)
BOSS_DIA = 6.5

# ---------------- board geometry (from the STEP) ----------------
GLASS_X, GLASS_Y, GLASS_R = 70.7, 126.9, 3.0
GLASS_TOP = 3.0
STANDOFF_BOTTOM = -8.63                      # free end of the SMT M2.5 standoffs
HEADER_BOTTOM = -9.80                        # deepest part on the board
HOLES = [(sx * 28.5, y) for sx in (-1, 1) for y in (-58.65, 53.35)]   # 57 x 112

USB_X = (-8.98, 8.97)                        # 17.95 apart
USB_Z = -5.77
USB_W, USB_H = 12.5, 7.0                     # opening sized for the plug overmold

BTN_Y = (10.87, 22.55, 34.24)                # 11.68 pitch, on the +X edge
BTN_Z = -5.30
BTN_FACE_X = 32.75                           # actuator face of SWITCH-TS24CA

SD_Y0, SD_Y1 = -10.6, 5.2                    # microSD slot on the +X edge
SD_Z0, SD_Z1 = -6.6, -4.3

MIC_Y, MIC_Z = -47.3, -5.1                   # one mic near each long edge

HEADER_BOX = (-31.13, -24.52, -7.35, 43.95)  # x0, x1, y0, y1
P4_BOX = (-8.75, 8.66, -10.10, 11.30)        # SoC area, for vents

# ---------------- derived ----------------
IN_X, IN_Y = GLASS_X + 2 * GAP, GLASS_Y + 2 * GAP
OUT_X, OUT_Y = IN_X + 2 * WALL, IN_Y + 2 * WALL
IN_R, OUT_R = GLASS_R + GAP, GLASS_R + GAP + WALL
FLOOR_TOP = HEADER_BOTTOM - BACK_CLEAR
FLOOR_BOT = FLOOR_TOP - FLOOR
HEIGHT = GLASS_TOP - FLOOR_BOT
WALL_IN_X = IN_X / 2                         # inner face of the +X wall


def rrect(w, h, r, z0, depth):
    return (cq.Workplane("XY").workplane(offset=z0)
            .rect(w, h).extrude(depth).edges("|Z").fillet(r))


def build():
    body = rrect(OUT_X, OUT_Y, OUT_R, FLOOR_BOT, HEIGHT)
    body = body.cut(rrect(IN_X, IN_Y, IN_R, FLOOR_TOP, HEIGHT))

    # screw bosses up to the standoffs, through holes + counterbores from outside
    boss_h = STANDOFF_BOTTOM - FLOOR_TOP
    for x, y in HOLES:
        body = body.union(cq.Workplane("XY").workplane(offset=FLOOR_TOP)
                          .center(x, y).circle(BOSS_DIA / 2).extrude(boss_h))
    body = body.cut(cq.Workplane("XY").workplane(offset=FLOOR_BOT - 1)
                    .pushPoints(HOLES).circle(SCREW_HOLE / 2).extrude(HEIGHT))
    body = body.cut(cq.Workplane("XY").workplane(offset=FLOOR_BOT - 1)
                    .pushPoints(HOLES).circle(CB_DIA / 2).extrude(CB_DEPTH + 1))

    # USB-C openings in the -Y end wall
    for x in USB_X:
        body = body.cut(cq.Workplane("XZ", origin=(0, -OUT_Y / 2 + WALL + 1, 0))
                        .center(x, USB_Z).slot2D(USB_W, USB_H).extrude(WALL + 2))

    # microSD slot + finger scoop on the +X wall
    sd_w, sd_h = SD_Y1 - SD_Y0, SD_Z1 - SD_Z0
    sd_c = ((SD_Y0 + SD_Y1) / 2, (SD_Z0 + SD_Z1) / 2)
    body = body.cut(cq.Workplane("YZ", origin=(WALL_IN_X - 1, 0, 0))
                    .center(*sd_c).rect(sd_w, sd_h).extrude(WALL + 2))
    body = body.cut(cq.Workplane("YZ", origin=(OUT_X / 2 - 1.0, 0, 0))
                    .center(*sd_c).slot2D(sd_w + 4, 7).extrude(2))

    # flexure buttons: U-slot in the +X wall, tongue rooted at the floor,
    # with a nub (45 deg underside, prints without support) reaching the switch
    slit, tongue_w, tongue_top = 0.6, 5.0, BTN_Z + 3.5
    for y in BTN_Y:
        for s in (-1, 1):
            body = body.cut(cq.Workplane("YZ", origin=(WALL_IN_X - 1, 0, 0))
                            .center(y + s * (tongue_w + slit) / 2, (FLOOR_TOP + tongue_top) / 2)
                            .rect(slit, tongue_top - FLOOR_TOP).extrude(WALL + 2))
        body = body.cut(cq.Workplane("YZ", origin=(WALL_IN_X - 1, 0, 0))
                        .center(y, tongue_top + slit / 2)
                        .rect(tongue_w + 2 * slit, slit).extrude(WALL + 2))
        tip = BTN_FACE_X + 0.15
        reach = WALL_IN_X - tip
        top, bot = BTN_Z + 1.25, BTN_Z - 1.25
        nub = (cq.Workplane("XZ", origin=(0, y + 1.5, 0))
               .polyline([(WALL_IN_X + 0.5, top), (tip, top), (tip, bot),
                          (WALL_IN_X, bot - reach), (WALL_IN_X + 0.5, bot - reach)])
               .close().extrude(3.0))
        body = body.union(nub)
        # little bump on the outside so you can find the buttons by feel
        body = body.union(cq.Workplane("YZ", origin=(OUT_X / 2, 0, 0))
                          .center(y, BTN_Z).circle(1.5).extrude(0.6))

    if MIC_HOLES:
        # one cut straight across hits both side walls
        for dy in (-2, 0, 2):
            body = body.cut(cq.Workplane("YZ", origin=(-OUT_X / 2 - 1, 0, 0))
                            .center(MIC_Y + dy, MIC_Z).circle(0.6).extrude(OUT_X + 2))
    if HEADER_CUTOUT:
        x0, x1, y0, y1 = HEADER_BOX
        body = body.cut(cq.Workplane("XY").workplane(offset=FLOOR_BOT - 1)
                        .center((x0 + x1) / 2, (y0 + y1) / 2)
                        .rect(x1 - x0 + 2, y1 - y0 + 2).extrude(FLOOR + 2)
                        .edges("|Z").fillet(1))
    if VENTS:
        x0, x1, y0, y1 = P4_BOX
        pts = [(x, (y0 + y1) / 2) for x in (-12, -7.2, -2.4, 2.4, 7.2, 12)]
        body = body.cut(cq.Workplane("XY").workplane(offset=FLOOR_BOT - 1)
                        .pushPoints(pts).slot2D(30, 2.2, angle=90).extrude(FLOOR + 2))
    return body


def check(case, board_path):
    board = cq.importers.importStep(board_path)
    worst = 0.0
    for s in board.solids().vals():
        bb = s.BoundingBox()
        v = case.val().intersect(s).Volume()
        if v > 1e-3:
            worst = max(worst, v)
            print(f"  COLLISION {v:.3f} mm^3  part bbox x[{bb.xmin:.1f},{bb.xmax:.1f}] "
                  f"y[{bb.ymin:.1f},{bb.ymax:.1f}] z[{bb.zmin:.1f},{bb.zmax:.1f}]")
    print("no collisions" if worst == 0 else "collisions found")


if __name__ == "__main__":
    case = build()
    cq.exporters.export(case, "case.step")
    cq.exporters.export(case, "case.stl", tolerance=0.02, angularTolerance=0.1)
    bb = case.val().BoundingBox()
    print(f"case {bb.xlen:.1f} x {bb.ylen:.1f} x {bb.zlen:.1f} mm, glass flush at top")
    if len(sys.argv) > 1:
        check(case, sys.argv[1])
