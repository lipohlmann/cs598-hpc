"""Regular hexahedral mesh of the unit cube for the Domain Discretization slide."""
import numpy as np
import matplotlib.pyplot as plt
from mpl_toolkits.mplot3d.art3d import Poly3DCollection

BLUE = "#257de0"
INK = "#191919"
GRID = "#666666"

nx, ny, nz = 4, 3, 3
xs, ys, zs = (np.linspace(0.0, 1.0, n + 1) for n in (nx, ny, nz))

fig = plt.figure(figsize=(5.8, 5))
ax = fig.add_subplot(projection="3d", computed_zorder=False)
ax.view_init(elev=22, azim=-58)

# Visible faces for this view: z = 1 (top), y = 0 (front), x = 1 (right)
def face_lines(fixed_axis, fixed_val, a_pts, b_pts):
    segs = []
    for a in a_pts:
        line = [(a, b_pts[0]), (a, b_pts[-1])]
        segs.append(line)
    for b in b_pts:
        segs.append([(a_pts[0], b), (a_pts[-1], b)])
    out = []
    for (p, q) in segs:
        P, Q = [], []
        for (a, b), L in ((p, P), (q, Q)):
            if fixed_axis == "z":
                L.extend([a, b, fixed_val])
            elif fixed_axis == "y":
                L.extend([a, fixed_val, b])
            else:
                L.extend([fixed_val, a, b])
        out.append((P, Q))
    return out

faces = [
    face_lines("z", 1.0, xs, ys),
    face_lines("y", 0.0, xs, zs),
    face_lines("x", 1.0, ys, zs),
]

# Light fill on visible faces
fills = [
    [(0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)],
    [(0, 0, 0), (1, 0, 0), (1, 0, 1), (0, 0, 1)],
    [(1, 0, 0), (1, 1, 0), (1, 1, 1), (1, 0, 1)],
]
ax.add_collection3d(Poly3DCollection(fills, facecolor="#f2f2f2",
                                     edgecolor="none", zorder=1))

# Highlighted element e: front-right-top corner element
i, j, k = nx - 1, 0, nz - 1
x0, x1, y0, y1, z0, z1 = xs[i], xs[i+1], ys[j], ys[j+1], zs[k], zs[k+1]
elem = [
    [(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)],  # top
    [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)],  # front
    [(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)],  # right
]
ax.add_collection3d(Poly3DCollection(elem, facecolor=BLUE, alpha=0.55,
                                     edgecolor="none", zorder=2))

for face in faces:
    for P, Q in face:
        ax.plot(*zip(P, Q), color=GRID, lw=0.8, zorder=3)

# Outer edges of the cube (visible ones) a bit heavier
edges = [((0, 0, 0), (1, 0, 0)), ((1, 0, 0), (1, 1, 0)), ((0, 0, 0), (0, 0, 1)),
         ((1, 0, 0), (1, 0, 1)), ((1, 1, 0), (1, 1, 1)), ((0, 0, 1), (1, 0, 1)),
         ((1, 0, 1), (1, 1, 1)), ((0, 0, 1), (0, 1, 1)), ((0, 1, 1), (1, 1, 1))]
for P, Q in edges:
    ax.plot(*zip(P, Q), color=INK, lw=1.6, zorder=4)

ax.text((x0 + x1) / 2, y0 - 0.02, (z0 + z1) / 2, "$e$", color="white",
        fontsize=28, ha="center", va="center", zorder=5, weight="bold")

# Element-count annotations
ax.text(0.5, -0.18, -0.06, f"$N_x = {nx}$", fontsize=22, ha="center", color=INK)
ax.text(1.16, 0.5, -0.06, f"$N_y = {ny}$", fontsize=22, ha="center", color=INK)
ax.text(1.0, 1.06, 0.5, f"$N_z = {nz}$", fontsize=22, ha="left", va="center", color=INK)

ax.set_box_aspect((1, 1, 1))
ax.set_xlim(0, 1); ax.set_ylim(0, 1); ax.set_zlim(0, 1)
ax.set_axis_off()

fig.subplots_adjust(left=-0.04, right=0.86, bottom=-0.03, top=1.03)
fig.savefig("mesh.png", dpi=300)
