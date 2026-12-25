"""Heisha Panel / S3 and P4 4B wall mount. All dimensions in mm.
Run with Python, manifold3d, trimesh, numpy, networkx, scipy.
Flat rear face at Z=0, display faces +Z, USB ports toward +X, vent toward -X.
"""
from pathlib import Path

import numpy as np
from manifold3d import Manifold as M
import trimesh as tm

clearance = 0.4
panel_size = 86.5
inside = panel_size + 2 * clearance
grip = 0.1  # Nominal interference per side. Adjust for printer tolerances.
wall = 4.4  # Solid geometry. Set perimeter count and infill in the slicer.
outside = inside + 2 * wall
corner = 0.6
height = 18
base = 3
stand = 4
pitch = 50
filename = Path(__file__).with_suffix('.stl')

def cyl(x,y,z,d,h):
    return M.cylinder(h,d/2,quality=80).translate((x,y,z))

def rect(x,y,z,w,l,h,r):
    return M.batch_hull([cyl(x+i*(w/2-r),y+j*(l/2-r),z,2*r,h)
                         for i in (-1,1) for j in (-1,1)])

def outline(offset, z, depth):
    size = inside + 2 * offset
    return rect(0, 0, z, size, size, depth, corner + offset)

part = outline(wall, 0, height) - outline(0, base, height)
side = (inside + wall) / 2
usb_bottom = base + stand - 0.8
usb_width = 63
part -= rect(side, 0, usb_bottom, wall + 4, usb_width, height, 1.5)

# Match the table stand's single rounded vent.
vent_length = 24
vent_height = 4.8
vent_z = 13.4
end = (vent_length - vent_height) / 2
vent = M.batch_hull([cyl(0, y, 0, vent_height, wall + 2) for y in (-end, end)])
part -= vent.rotate((0, 90, 0)).translate((-outside / 2 - 1, 0, vent_z))

# Eight rounded friction ribs with printable ramps at both ends. The upper
# ramp guides insertion and leaves the original mouth width at the rim.
rib_radius = 1.8
projection = clearance + grip
ramp = 1.6
rib_bottom = base + stand + 1
rib_top = height - 0.6
assert 0 < projection < rib_radius and rib_top - rib_bottom > 2 * ramp
rib = M.batch_hull([M.cylinder(rib_top - rib_bottom, rib_radius - projection, quality=80),
                    M.cylinder(rib_top - rib_bottom - 2 * ramp, rib_radius, quality=80)
                    .translate((0, 0, ramp))])
# Center each rib on the straight wall between its opening and the corner.
rib_center = inside / 2 + rib_radius - projection
wall_end = inside / 2 - corner
for sign, opening in ((-1, vent_length), (1, usb_width)):
    side_offset = (opening / 2 + wall_end) / 2
    assert opening / 2 + rib_radius < side_offset < wall_end - rib_radius
    for direction in (-1, 1):
        part += rib.translate((direction * 19, sign * rib_center, rib_bottom))
        part += rib.translate((sign * rib_center, direction * side_offset, rib_bottom))

# Duplicate the complete pair with a quarter turn, including countersinks.
# The 45-degree countersink leaves 1.6 mm of straight wall at the rear.
bevel = 1.4
slot_width = 4.6
slot_travel = 12
r = slot_width / 2
ends = (-slot_travel / 2, slot_travel / 2)
neck = M.batch_hull([cyl(0, y, -1, slot_width, base + 2) for y in ends])
seat = M.batch_hull([M.cylinder(bevel + 0.5, r, r + bevel + 0.5, quality=80)
                     .translate((0, y, base - bevel)) for y in ends])
slot = neck + seat
pair = slot.translate((-pitch / 2, 0, 0)) + slot.rotate((0, 0, 90)).translate((pitch / 2, 0, 0))
part -= pair + pair.rotate((0, 0, 90))

# Solid support pads keep the panel at the original height.
for x in (-35, 35):
    for y in (-37, 37):
        part += cyl(x, y, base - 0.5, 7.6, stand + 0.5)
assert part.status().name=='NoError'
m=part.to_mesh()
mesh=tm.Trimesh(vertices=m.vert_properties[:,:3],faces=m.tri_verts)
mesh.export(filename)
check=tm.load_mesh(filename)
assert check.is_volume and check.is_winding_consistent and check.is_watertight
assert check.body_count == 1 and len(check.split(only_watertight=False)) == 1
assert np.allclose(check.extents,[outside,outside,height])
assert check.euler_number == 2-2*(4+1)  # Four mounting slots and vent
print(check,check.extents,check.volume,check.euler_number)
