import functools
import pathlib
import sys

import numpy as np
import trimesh
from manifold3d import CrossSection, FillRule, Manifold

LENGTH = 130.0
WIDTH = 85.0
HEIGHT = 45.0
WALL = 2.4
FLOOR = 2.4
LID = 2.4
LID_RIM = 3.0
LID_CLEARANCE = 0.3

CORNER_BOSS_D = 7.0
CORNER_BOSS_INSET = 3.5
SELF_TAP_PILOT_D = 2.6
SCREW_CLEAR_D = 3.4

BOARD_X = WALL + 0.5
BOARD_Y = WIDTH - WALL - 38.0
BOARD_L = 56.0
BOARD_W = 26.0
BOARD_PEDESTAL_H = 16.0
BOARD_PEDESTAL_W = 14.0
PCB_T = 1.6
RJ45_W = 17.5
RJ45_H = 14.0

RELAY_X = WALL + 10.0
RELAY_Y = WALL + 10.0
RELAY_L = 50.0
RELAY_W = 26.0
RELAY_HOLE_INSET = 3.0
STANDOFF_D = 6.0
STANDOFF_H = 5.0

BUCK_X = 75.0
BUCK_Y = WIDTH - WALL - 30.0
BUCK_HOLES = ((37.0, 2.5), (6.5, 18.5))

BOARD_SUPPORT_W = 4.0
BOARD_CLIP_W = 10.0
BOARD_CLIP_T = 1.8
BOARD_CLIP_LIP = 1.0

CABLE_Z = FLOOR + 12.0
CABLE_HOLES = ((35.0, 7.0),)

DC_Y = 20.0
DC_PANEL_HOLE_D = 7.6

LED_D = 5.2
LED_Y = 15.0
LED_XS = (95.0, 105.0, 115.0)

DIN_CLIP_LEN = 40.0
DIN_CLIP_SCREW_SPACING = 20.0
DIN_CLIP_SCREW_Y = 27.0

SEGMENTS = 64
PLATE_GAP = 10.0


def box(x0, y0, z0, x1, y1, z1):
    return Manifold.cube([x1 - x0, y1 - y0, z1 - z0]).translate([x0, y0, z0])


def cyl_z(cx, cy, z0, z1, d):
    return Manifold.cylinder(z1 - z0, d / 2, d / 2, SEGMENTS).translate([cx, cy, z0])


def cyl_x(x0, x1, cy, cz, d):
    return Manifold.cylinder(x1 - x0, d / 2, d / 2, SEGMENTS).rotate([0, 90, 0]).translate([x0, cy, cz])


def union(parts):
    return functools.reduce(lambda a, b: a + b, parts) if parts else Manifold()


def corner_bosses():
    c = WALL + CORNER_BOSS_INSET
    return ((c, c), (LENGTH - c, c), (c, WIDTH - c), (LENGTH - c, WIDTH - c))


def din_screw_points():
    y = WIDTH / 2 - 27.5 + DIN_CLIP_SCREW_Y
    half = DIN_CLIP_SCREW_SPACING / 2
    return ((LENGTH / 2 - half, y), (LENGTH / 2 + half, y))


def board_holder():
    pcb_z = FLOOR + BOARD_PEDESTAL_H
    yc = BOARD_Y + BOARD_W / 2
    half = BOARD_PEDESTAL_W / 2
    supports = [
        box(x - BOARD_SUPPORT_W / 2, yc - half, FLOOR - 0.1, x + BOARD_SUPPORT_W / 2, yc + half, pcb_z)
        for x in (BOARD_X + 12, BOARD_X + BOARD_L - 10)
    ]
    rear = BOARD_X + BOARD_L + 0.3
    clip_top = pcb_z + PCB_T + 0.3 + 2.0
    arm = box(rear, yc - BOARD_CLIP_W / 2, FLOOR - 0.1, rear + BOARD_CLIP_T, yc + BOARD_CLIP_W / 2, clip_top)
    lip = box(rear - BOARD_CLIP_LIP, yc - BOARD_CLIP_W / 2, pcb_z + PCB_T + 0.3, rear + 0.1, yc + BOARD_CLIP_W / 2, clip_top)
    tri = [(rear - BOARD_CLIP_LIP, clip_top - 0.01), (rear + BOARD_CLIP_T, clip_top - 0.01),
           (rear + BOARD_CLIP_T, clip_top + BOARD_CLIP_LIP * 1.5)]
    ramp = (
        CrossSection([tri], FillRule.NonZero)
        .extrude(BOARD_CLIP_W)
        .rotate([90, 0, 0])
        .translate([0, yc + BOARD_CLIP_W / 2, 0])
    )
    return supports + [arm, lip, ramp]


def board_holder_cuts():
    return []


def base():
    shell = box(0, 0, 0, LENGTH, WIDTH, HEIGHT) - box(WALL, WALL, FLOOR, LENGTH - WALL, WIDTH - WALL, HEIGHT + 1)

    i = RELAY_HOLE_INSET
    relay_holes = [
        (RELAY_X + i, RELAY_Y + i),
        (RELAY_X + RELAY_L - i, RELAY_Y + i),
        (RELAY_X + i, RELAY_Y + RELAY_W - i),
        (RELAY_X + RELAY_L - i, RELAY_Y + RELAY_W - i),
    ]
    buck_holes = [(BUCK_X + hx, BUCK_Y + hy) for hx, hy in BUCK_HOLES]
    standoffs = relay_holes + buck_holes

    solids = [shell] + board_holder()
    solids += [cyl_z(x, y, FLOOR - 0.1, HEIGHT, CORNER_BOSS_D) for x, y in corner_bosses()]
    solids += [cyl_z(x, y, FLOOR - 0.1, FLOOR + STANDOFF_H, STANDOFF_D) for x, y in standoffs]
    body = union(solids)

    rj_z0 = FLOOR + BOARD_PEDESTAL_H + PCB_T - 0.5
    rj_yc = BOARD_Y + BOARD_W / 2
    cuts = [box(-1, rj_yc - RJ45_W / 2, rj_z0, WALL + 1, rj_yc + RJ45_W / 2, rj_z0 + RJ45_H)]
    cuts += board_holder_cuts()
    cuts.append(cyl_x(LENGTH - WALL - 1, LENGTH + 1, DC_Y, CABLE_Z, DC_PANEL_HOLE_D))
    cuts += [cyl_z(x, y, HEIGHT - 12, HEIGHT + 1, SELF_TAP_PILOT_D) for x, y in corner_bosses()]
    cuts += [cyl_z(x, y, FLOOR + 0.8, FLOOR + STANDOFF_H + 1, SELF_TAP_PILOT_D) for x, y in standoffs]
    cuts += [cyl_x(LENGTH - WALL - 1, LENGTH + 1, y, CABLE_Z, d) for y, d in CABLE_HOLES]
    return body - union(cuts)


def lid():
    r0 = WALL + LID_CLEARANCE
    r1 = r0 + 1.5
    plate = box(0, 0, 0, LENGTH, WIDTH, LID)
    rim = box(r0, r0, LID - 0.1, LENGTH - r0, WIDTH - r0, LID + LID_RIM) - box(
        r1, r1, LID - 1, LENGTH - r1, WIDTH - r1, LID + LID_RIM + 1
    )
    notch = WALL + CORNER_BOSS_INSET + CORNER_BOSS_D / 2 + 1.0
    corners = [
        box(x0, y0, LID, x1, y1, LID + LID_RIM + 1)
        for x0, x1 in ((-1, notch), (LENGTH - notch, LENGTH + 1))
        for y0, y1 in ((-1, notch), (WIDTH - notch, WIDTH + 1))
    ]
    body = plate + (rim - union(corners))

    holes = [cyl_z(x, y, -1, LID + 1, SCREW_CLEAR_D) for x, y in corner_bosses()]
    holes += [cyl_z(x, WIDTH - LED_Y, -1, LID + 1, LED_D) for x in LED_XS]
    return body - union(holes)


def din_clip():
    profile = [
        (7.8, -2.6), (11.5, -2.6), (11.5, -1.3), (9.8, -1.3), (9.8, 0.0),
        (44.0, 0.0), (44.0, 5.0), (45.2, 5.0), (45.2, -1.3), (43.5, -1.3),
        (45.2, -3.0), (45.2, -5.0), (47.0, -5.0), (47.0, 6.0), (0.0, 6.0),
        (0.0, 0.0), (7.8, 0.0),
    ]
    body = CrossSection([profile], FillRule.NonZero).extrude(DIN_CLIP_LEN)
    half = DIN_CLIP_SCREW_SPACING / 2
    holes = [
        Manifold.cylinder(20, SCREW_CLEAR_D / 2, SCREW_CLEAR_D / 2, SEGMENTS)
        .rotate([-90, 0, 0])
        .translate([DIN_CLIP_SCREW_Y, -7, DIN_CLIP_LEN / 2 + dz])
        for dz in (-half, half)
    ]
    return (body - union(holes)).translate([0, 5.0, 0])


def to_trimesh(m):
    mesh = m.to_mesh()
    return trimesh.Trimesh(vertices=np.asarray(mesh.vert_properties)[:, :3], faces=np.asarray(mesh.tri_verts), process=False)


def main(out_dir):
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    plate = base() + lid().translate([0, WIDTH + PLATE_GAP, 0])
    for name, part in (("enclosure", plate),):
        mesh = to_trimesh(part)
        mesh.export(out / f"{name}.stl")
        lo, hi = mesh.bounds
        size = hi - lo
        print(f"{name}.stl  {size[0]:.1f} x {size[1]:.1f} x {size[2]:.1f} mm  watertight={mesh.is_watertight}  volume={mesh.volume / 1000:.1f} cm3")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "stl")
