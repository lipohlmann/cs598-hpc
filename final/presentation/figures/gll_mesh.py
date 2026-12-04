"""GLL nodes on the reference element mapped onto regular rectangular elements."""
import numpy as np
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import ConnectionPatch
from numpy.polynomial.legendre import Legendre

plt.rcParams.update({"font.size": 15, "axes.titlesize": 15})

BLUE = "#257de0"    # element-interior nodes
ORANGE = "#f47230"  # nodes on element boundaries (shared)
INK = "#191919"
GUIDE = "#c8c8c8"

N = 5  # polynomial order -> N+1 GLL points per direction


def gll_points(n):
    """GLL nodes: -1, +1 and the zeros of L_N'(xi)."""
    interior = np.sort(Legendre.basis(n).deriv().roots().real)
    return np.concatenate(([-1.0], interior, [1.0]))


r = gll_points(N)
R, S = np.meshgrid(r, r)
on_edge = (np.abs(R) == 1.0) | (np.abs(S) == 1.0)

fig, (ax_ref, ax_phys) = plt.subplots(
    1, 2, figsize=(8, 3.9), gridspec_kw={"width_ratios": [1, 1], "wspace": 0.85})

# --- reference element -------------------------------------------------------
for p in r:
    ax_ref.plot([p, p], [-1, 1], color=GUIDE, lw=0.8, ls="--", zorder=1)
    ax_ref.plot([-1, 1], [p, p], color=GUIDE, lw=0.8, ls="--", zorder=1)
ax_ref.plot([-1, 1, 1, -1, -1], [-1, -1, 1, 1, -1], color=INK, lw=1.8, zorder=2)
ax_ref.scatter(R[~on_edge], S[~on_edge], s=40, color=BLUE, marker="o",
               edgecolor="white", linewidth=1.2, zorder=3)
ax_ref.scatter(R[on_edge], S[on_edge], s=40, color=ORANGE, marker="s",
               edgecolor="white", linewidth=1.2, zorder=3)
ax_ref.set_xlim(-1.25, 1.25)
ax_ref.set_ylim(-1.25, 1.25)
ax_ref.set_aspect("equal")
ax_ref.set_xticks([-1, 0, 1])
ax_ref.set_yticks([-1, 0, 1])
ax_ref.set_xlabel(r"$r$")
ax_ref.set_ylabel(r"$s$")
ax_ref.set_title(rf"Reference element, $N={N}$")

# --- physical mesh -----------------------------------------------------------
nx, ny = 3, 2
Lx, Ly = 1.0, 1.0  # unit square -> 1/3 x 1/2 rectangular elements
xe = np.linspace(0.0, Lx, nx + 1)
ye = np.linspace(0.0, Ly, ny + 1)

shared_x, shared_y, int_x, int_y = [], [], [], []
for i in range(nx):
    for j in range(ny):
        hx, hy = xe[i + 1] - xe[i], ye[j + 1] - ye[j]
        X = xe[i] + 0.5 * hx * (1.0 + R)
        Y = ye[j] + 0.5 * hy * (1.0 + S)
        int_x.append(X[~on_edge]); int_y.append(Y[~on_edge])
        shared_x.append(X[on_edge]); shared_y.append(Y[on_edge])

for x in xe:
    ax_phys.plot([x, x], [0, Ly], color=INK, lw=1.8, zorder=2)
for y in ye:
    ax_phys.plot([0, Lx], [y, y], color=INK, lw=1.8, zorder=2)

ax_phys.scatter(np.concatenate(int_x), np.concatenate(int_y), s=22, color=BLUE,
                marker="o", edgecolor="white", linewidth=1.0, zorder=3)
ax_phys.scatter(np.concatenate(shared_x), np.concatenate(shared_y), s=22,
                color=ORANGE, marker="s", edgecolor="white", linewidth=1.0, zorder=3)

# Highlight the target element of the mapping
ti, tj = 0, 1
ax_phys.fill([xe[ti], xe[ti + 1], xe[ti + 1], xe[ti]],
             [ye[tj], ye[tj], ye[tj + 1], ye[tj + 1]],
             color=BLUE, alpha=0.10, zorder=0, lw=0)
ax_phys.text(0.5 * (xe[ti] + xe[ti + 1]), ye[tj + 1] + 0.05, r"$\Omega^e$",
             ha="center", va="bottom", fontsize=16, color=INK)

ax_phys.set_xlim(-0.05, Lx + 0.05)
ax_phys.set_ylim(-0.05, Ly + 0.16)
ax_phys.set_aspect("equal")
ax_phys.set_xticks([0, 1])
ax_phys.set_yticks([0, 1])
ax_phys.set_xlabel(r"$x$")
ax_phys.set_ylabel(r"$y$")
ax_phys.set_title(rf"Physical mesh, ${nx}\times{ny}$")

for ax in (ax_ref, ax_phys):
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.spines["left"].set_color("#999999")
    ax.spines["bottom"].set_color("#999999")
    ax.tick_params(colors="#666666")

# --- mapping arrow -----------------------------------------------------------
arrow = ConnectionPatch(
    xyA=(1.12, 0.45), coordsA=ax_ref.transData,
    xyB=(xe[ti] + 0.03, 0.8), coordsB=ax_phys.transData,
    arrowstyle="-|>", mutation_scale=16, color=INK, lw=1.4,
    connectionstyle="arc3,rad=-0.2")
fig.add_artist(arrow)
fig.subplots_adjust(left=0.1, right=0.97, top=0.9, bottom=0.27)
gap_x = 0.5 * (ax_ref.get_position().x1 + ax_phys.get_position().x0)
fig.text(gap_x, 0.40,
         r"$x = x_0^e + \frac{L_x^e}{2}(1+r)$" "\n" r"$y = y_0^e + \frac{L_y^e}{2}(1+s)$",
         ha="center", va="center", fontsize=15, color=INK)

handles = [
    Line2D([], [], ls="", marker="o", color=BLUE, markersize=8,
           markeredgecolor="white", label="Element-interior node"),
    Line2D([], [], ls="", marker="s", color=ORANGE, markersize=8,
           markeredgecolor="white", label="Element-boundary node"),
]
fig.legend(handles=handles, loc="lower center", ncol=2, frameon=False,
           bbox_to_anchor=(0.5, -0.04), fontsize=14)

fig.savefig("gll_mesh.png", dpi=300)
