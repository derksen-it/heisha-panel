"""Heisha Panel / S3 and P4 4B wall mount. All dimensions in mm.
Run with Python, manifold3d, trimesh, numpy, networkx, scipy.
Flat rear face at Z=0, display faces +Z, USB ports toward +X, vents toward -X.
"""
from pathlib import Path

import numpy as np
from manifold3d import Manifold as M
import trimesh as tm

clearance = 0.4
inside = 86.5 + 2 * clearance
wall = 4.4  # Solid geometry. Set perimeter count and infill in the slicer.
outside = inside + 2 * wall
corner = 0.6
height = 18
base = 3
stand = 4
hole = 2.8
head = 5.8
recess = 2.2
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
vents = range(-18, 19, 6)
vent_width = 3.2
vent_height = 7.8
vent_z = 11.9
part -= rect(side, 0, usb_bottom, wall + 4, usb_width, height, 1.5)
for y in vents:
    part -= M.cube((wall + 2, vent_width, vent_height), center=True).translate((-side, y, vent_z))

# Vertical left slot and horizontal right slot, viewed from the display.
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
part -= slot.translate((-pitch / 2, 0, 0))
part -= slot.rotate((0, 0, 90)).translate((pitch / 2, 0, 0))
part-=rect(0,0,-1,21,32,base+2,3)
for x in (-35,35):
    for y in (-37,37):
        part+=cyl(x,y,base-0.5,7.6,stand+0.5)
        part-=cyl(x,y,-1,hole,base+stand+2)
        part-=cyl(x,y,-1,head,1+recess)
assert part.status().name=='NoError'
m=part.to_mesh()
mesh=tm.Trimesh(vertices=m.vert_properties[:,:3],faces=m.tri_verts)
mesh.export(filename)
check=tm.load_mesh(filename)
assert check.is_volume and check.is_winding_consistent and check.is_watertight
assert check.body_count == 1 and len(check.split(only_watertight=False)) == 1
assert np.allclose(check.extents,[outside,outside,height])
assert check.euler_number == 2-2*(4+2+1+7)
print(check,check.extents,check.volume,check.euler_number)
