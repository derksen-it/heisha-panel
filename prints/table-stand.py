"""One-piece Heisha Panel S3/P4 stand, dimensions in mm.

Run with Python 3, manifold3d, numpy, trimesh, scipy and networkx.
Print on the flat foot as exported. Slide the panel down from
the open top, with USB on the right.
"""
from math import cos, radians, sin
from pathlib import Path

import numpy as np
import trimesh
from manifold3d import CrossSection, Manifold as M

tilt = 20
depth = 71
foot = 4
rib_width = 7
rib_spacing = 46
window_radius = 3
panel = 86.5
clearance = 0.4
grip = 0.1  # Nominal interference per side, as on the wall mount.
inside = panel + 2 * clearance
wall = 4.4
outside = inside + 2 * wall
height = 18
base = 3
boss = 4
seat = base + boss
vent_radius = 2.4
vent_depth = 13.4
center = wall + inside / 2
top = wall + inside
vent_low, vent_high = center - 12, center + 16
s, c = sin(radians(tilt)), cos(radians(tilt))
rear = height / c


def placed(shape):
    # Tray coordinates: X across, Y up the incline, Z towards the viewer.
    return shape.rotate((90 - tilt, 0, 0)).translate((0, rear, 0))


def across(section, width, x=0):
    """Extrude a YZ profile along X."""
    return section.extrude(width).rotate((90, 0, 90)).translate((x - width / 2, 0, 0))


def rounded(width, length, radius):
    return CrossSection.square((width - 2 * radius, length - 2 * radius),
                               center=True).offset(radius, quality=80)


def side_grips():
    radius = 2.2
    projection = clearance + grip
    ramp = 1.6
    back, front = seat + 1, height - 3.4
    length = front - back
    assert 0 < projection < radius and length > 2 * ramp
    bump = M.batch_hull([
        M.cylinder(length, radius - projection, quality=80),
        M.cylinder(length - 2 * ramp, radius, quality=80).translate((0, 0, ramp)),
    ])
    offset = inside / 2 + radius - projection
    # Center the left grips in the gaps below and above the vent.
    left = ((wall + vent_low) / 2, (vent_high + top) / 2)
    right = (center - 39, center + 39)  # Clear the sloping USB cutout.
    return sum((bump.translate((x, y, back))
                for x, positions in ((-offset, left), (offset, right))
                for y in positions), M())


def make_tray():
    # Extend below the bed, then trim flat after tilting. The opening runs
    # right through the top, eliminating the unsupported upper crossbar.
    shell = rounded(outside, height, 2).extrude(top + 10)
    shell = shell.rotate((-90, 0, 0)).translate((0, -10, height / 2))
    shell -= M.cube((inside, inside + 1, height)).translate((-inside / 2, wall, base))

    # Keep the original 63 mm USB opening clear. Its top edge grows
    # gradually from the back towards the viewer.
    side = (inside + wall) / 2
    low, high = center - 31.5, center + 31.5
    start, end = seat - 0.8, height + 1
    usb = CrossSection([[(low, start), (high, start), (high + 8, end), (low, end)]])
    usb_cut = across(usb, wall + 2, side)
    shell -= usb_cut

    # Round both ends within the original 28 x 4.8 mm opening.
    ends = [CrossSection.circle(vent_radius, quality=80).translate((y, vent_depth))
            for y in (vent_low + vent_radius, vent_high - vent_radius)]
    vent = CrossSection.batch_hull(ends)
    vent_cut = across(vent, wall + 2, -side)
    shell -= vent_cut
    grips = side_grips()
    assert (grips ^ (usb_cut + vent_cut)).is_empty()
    shell += grips

    # Four flat pads at the same seating depth as the two-piece stand.
    for y in (center - 32, center + 32):
        pad = CrossSection([[(y - 6.8, base - 0.5), (y + 3.8, base - 0.5),
                             (y + 3.8, seat), (y - 3.8, seat)]])
        for x in (-35, 35):
            shell += across(pad, 7.6, x)
    return placed(shell).trim_by_plane((0, 0, 1), 0)


def make_foot():
    # Overlap the tray bottom without extending a ledge past the front.
    start = rear / 2
    support = rounded(outside, depth - start, 5).extrude(foot).translate(
        (0, (depth + start) / 2, 0))

    def edge(z):
        return rear + (z * s - 1) / c  # Embed ribs 1 mm into the rear wall.

    triangle = CrossSection([[(edge(2), 2), (depth - 1, 2), (edge(65), 65)]])
    # Round all three inside corners while retaining 6 mm straight webs.
    core = triangle.offset(-6 - window_radius)
    window = core.offset(window_radius, quality=80)
    assert window.area() > 0
    for x in (-rib_spacing / 2, rib_spacing / 2):
        support += across(triangle - window, rib_width, x)
    return support, core.bounds()[3]


def verify(part):
    assert part.status().name == 'NoError'
    # Sweep the full panel width from above to its seated position.
    sweep = M.cube((panel, panel * 2, height)).translate((-panel / 2, wall, seat))
    # Only the four friction bumps may touch the panel during insertion.
    contacts = part ^ placed(sweep)
    assert len(contacts.decompose()) == 4
    assert abs((contacts - placed(side_grips())).volume()) < 1e-5
    free = M.cube((panel - 2 * grip, panel * 2, height)).translate(
        (-panel / 2 + grip, wall, seat))
    assert abs((part ^ placed(free)).volume()) < 1e-5
    assert (part ^ placed(sweep.translate((0, -0.2, 0)))).volume() > contacts.volume() + 1
    assert (part ^ placed(sweep.translate((0, 0, -0.2)))).volume() > contacts.volume() + 1


if __name__ == '__main__':
    support, window_center_z = make_foot()
    stand = make_tray() + support
    verify(stand)
    path = Path(__file__).with_suffix('.stl')
    raw = stand.to_mesh()
    mesh = trimesh.Trimesh(vertices=raw.vert_properties[:, :3], faces=raw.tri_verts)
    mesh.export(path)
    check = trimesh.load_mesh(path)
    assert check.is_volume and check.is_winding_consistent and check.is_watertight
    assert check.body_count == 1 and check.euler_number == 2 - 2 * 3
    assert np.allclose(check.extents, [outside, depth, top * c + height * s])
    assert np.isclose(check.bounds[0, 2], 0)
    # Downward faces, excluding the build plate. Measure from vertical.
    above = check.triangles_center[:, 2] > 1e-5
    angles = np.degrees(np.arcsin(-check.face_normals[:, 2]))
    # Only the vent and the two rounded window tops may exceed 45 degrees.
    steep = check.triangles[above & (angles > 45.01)]
    for x in (-rib_spacing / 2, rib_spacing / 2):
        on_rib = np.all(np.abs(steep[:, :, 0] - x) <= rib_width / 2 + 1e-5, axis=1)
        arc = steep[on_rib].reshape(-1, 3)
        assert np.all(arc[:, 2] > window_center_z)
        assert np.max(arc[:, 2]) <= window_center_z + window_radius + 1e-5
        rib_span = np.ptp(arc[:, 1])
        assert rib_span < 4.5
        print('Window at', x, 'mm, overhang span', round(rib_span, 2), 'mm')
        steep = steep[~on_rib]
    crown = steep.reshape(-1, 3)
    y = (vent_high - vent_radius) * s + rear - vent_depth * c
    z = (vent_high - vent_radius) * c + vent_depth * s
    assert np.all(crown[:, 0] <= -inside / 2 + 1e-5)
    assert np.all(crown[:, 2] > z)
    assert np.allclose(np.hypot(crown[:, 1] - y, crown[:, 2] - z), vent_radius)
    span = np.ptp(crown[:, 1])
    assert span < 3.6
    print(path, check.extents, 'mm', round(check.volume / 1000, 2), 'cm3',
          'vent overhang span', round(span, 2), 'mm')
