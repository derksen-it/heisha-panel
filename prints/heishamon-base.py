"""Open HeishaMon Large tape mount for low-voltage use only. Dimensions in mm.

Print flat, posts up. Check the PCB underside before assembly. The pin locates
the PCB. Provide separate retention for vertical mounting.
Requires manifold3d, numpy, trimesh, scipy and networkx.
"""
from pathlib import Path

import numpy as np
from manifold3d import Manifold as M
import trimesh

pcb = np.array([100., 100.])  # Check width and depth against the actual Large PCB.
gap = 0.0  # Nominal fit, no print tolerance.
wall = 4.4
wall_above_supports = 20
opening = pcb + 2 * gap
outside = opening + 2 * wall
corner = wall + 1  # Outer corner radius.
plate = 3
clearance = 4
pitch = 70  # Support spacing measured on the Large enclosure, Thingiverse 7059079.
pad_diameter = 3
boss_diameter = 8
pin_diameter = 4.15
pin_height = 4
taper_height = 2.0
tip_diameter = 3.2
top = plate + clearance
rim = top + wall_above_supports

# Match the wall mount's friction fit on a nominal PCB.
grip = 0.1
projection = gap + grip
rib_radius = 1.8
ramp = 1.6
rib_bottom = top - ramp  # Full grip starts at the underside of the PCB.
rib_top = rim - 0.6


def rib_positions(distance):
    """Centers along each wall, with positive distance toward the outside."""
    for sign in (-1, 1):
        for offset in (-25, 25):
            yield sign * (opening[0] / 2 + distance), offset
            yield offset, sign * (opening[1] / 2 + distance)


def cylinder(x, y, z, diameter, height):
    return M.cylinder(height, diameter / 2, quality=80).translate((x, y, z))


def corners(width, depth):
    return [(x * width / 2, y * depth / 2) for x in (-1, 1) for y in (-1, 1)]


def post(x, y, diameter):
    # Taper out at the foot while keeping the PCB contact patch small.
    foot = M.batch_hull([
        cylinder(x, y, plate - 0.2, diameter + 5, 0.2),
        cylinder(x, y, plate + 2.8, diameter, 0.2),
    ])
    return foot + cylinder(x, y, plate, diameter, clearance)


def build():
    assert clearance > 3 and 0 < pin_diameter < boss_diameter
    assert 0 < taper_height < pin_height and 0 < tip_diameter < pin_diameter
    assert rim > top + pin_height and gap >= 0
    assert np.all(opening > pitch + pad_diameter + 5)
    # Square inner corners accommodate the PCB at zero clearance.
    centers = corners(*(outside - 2 * corner))
    part = M.batch_hull([cylinder(x, y, 0, 2 * corner, rim) for x, y in centers])
    part -= M.cube([*opening, rim - plate + 1]).translate([*(-opening / 2), plate])
    # Rounded ribs taper flush with the wall at both ends.
    height = rib_top - rib_bottom
    assert 0 < projection < rib_radius and height > 2 * ramp and rib_bottom > plate
    rib = M.batch_hull([
        cylinder(0, 0, rib_bottom, 2 * (rib_radius - projection), height),
        cylinder(0, 0, top, 2 * rib_radius, height - 2 * ramp),
    ])
    for x, y in rib_positions(rib_radius - projection):
        part += rib.translate((x, y, 0))

    for x, y in corners(pitch, pitch):
        part += post(x, y, pad_diameter)
    part += post(0, 0, boss_diameter)
    shoulder = top + pin_height - taper_height
    part += cylinder(0, 0, top - 0.2, pin_diameter, shoulder - top + 0.2)
    part += M.cylinder(taper_height, pin_diameter / 2, tip_diameter / 2,
                       quality=80).translate((0, 0, shoulder))
    assert part.status().name == 'NoError'
    raw = part.to_mesh()
    return trimesh.Trimesh(vertices=raw.vert_properties[:, :3], faces=raw.tri_verts)


if __name__ == '__main__':
    path = Path(__file__).with_suffix('.stl')
    build().export(path)
    mesh = trimesh.load_mesh(path)
    assert mesh.is_volume and mesh.is_watertight and mesh.is_winding_consistent
    assert mesh.body_count == 1 and mesh.euler_number == 2
    assert np.allclose(mesh.bounds, [[*(-outside / 2), 0], [*(outside / 2), rim]])
    for z, count in [(plate / 2, 1), (top - 0.5, 7),
                     (top + (pin_height - taper_height) / 2, 3), (rim - 0.5, 2)]:
        section = mesh.section(plane_normal=[0, 0, 1], plane_origin=[0, 0, z])
        assert len(section.discrete) == count
        if count in (2, 3):
            loops = sorted(section.discrete, key=lambda loop: np.ptp(loop[:, 0]))
            if count == 3:
                assert np.allclose(np.ptp(loops[0][:, :2], axis=0), pin_diameter)
            inner = loops[-2][:, :2]
            assert np.allclose(np.ptp(inner, axis=0), opening)
            for xy in corners(*opening):
                assert np.any(np.all(np.isclose(inner, xy), axis=1))
            if count == 3:
                for tip in rib_positions(-projection):
                    assert np.any(np.all(np.isclose(inner, tip), axis=1))
    print(path, mesh.extents, mesh.volume)
