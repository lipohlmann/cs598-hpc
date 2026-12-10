#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["matplotlib>=3.8", "numpy"]
# ///
"""Figures for Questions 3 (Jacobi-PCG) and 4 (coarse-grid correction).

    uv run plot_results.py                 # -> report/figures/*.pdf
    uv run plot_results.py --png           # also write PNG previews
    uv run plot_results.py --results DIR --out DIR

Reads the cluster CSVs in results/ and writes one vector PDF per figure, sized
for a 6.5 in text width so they drop into the report with
    \\includegraphics[width=\\linewidth]{figures/<name>.pdf}

    q3_kappa          PCG iterations to d digits against N, and k/sqrt(kappa)
                      against d (kappa_pcg_p16.csv)
    q3_vs_jacobi      Jacobi vs PCG iterations at d = 8 (kappa.csv, kappa_pcg_p16.csv)
    scaling_eff       parallel efficiency and GFLOPS at P = 16 against n/P for
                      Jacobi, PCG and PCG + coarse (efficiency*.csv)
    scaling_breakdown where T_16 goes, one panel per Krylov solver
                      (efficiency_{pcg,coarse16,coarse32}.csv)
    q4_coarse         coarse-grid correction at P = 16: iterations against H/h,
                      solve time relative to plain PCG, coarse share of the
                      solve (coarse_p16.csv)

It also prints the numbers the write-up quotes (n_0.8, peak GFLOPS, best Nc).
"""
import argparse
import csv
import logging
import math
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
logging.getLogger("fontTools").setLevel(logging.ERROR)  # font-subsetting chatter
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
from matplotlib.ticker import FixedLocator, FuncFormatter, NullLocator  # noqa: E402

HERE = Path(__file__).resolve().parent

# --- palette -----------------------------------------------------------------
# Categorical slots in fixed order (validated default palette: adjacent-pair
# CVD-safe). Every series also gets its own marker and a direct label, so
# identity never rests on colour alone.
INK = "#191919"
INK2 = "#666666"
GRID = "#e8e8e8"
REF = "#9a9a9a"  # reference / model lines
SLOT = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17"]
# one-hue sequential ramp (blue) for ordered series: d, N
BLUE_RAMP = ["#84b9f3", "#519ced", "#257de0", "#1b64be", "#0f4a96", "#0e3d7e"]

SOLVERS = [  # key, csv stem, label, colour, marker
    ("jacobi", "efficiency", "Jacobi", SLOT[0], "o"),
    ("pcg", "efficiency_pcg", "PCG", SLOT[1], "s"),
    ("coarse16", "efficiency_coarse16", r"PCG + coarse, $N_c = 16$", SLOT[2], "^"),
    ("coarse32", "efficiency_coarse32", r"PCG + coarse, $N_c = 32$", SLOT[3], "D"),
]

LN10_2 = math.log(10) / 2  # cost per digit of Jacobi, in units of kappa


def style():
    plt.rcParams.update({
        "font.family": "serif",
        "font.serif": ["CMU Serif", "Computer Modern Roman", "DejaVu Serif"],
        "mathtext.fontset": "cm",
        "font.size": 9,
        "axes.titlesize": 9.5,
        "axes.labelsize": 9,
        "axes.edgecolor": INK2,
        "axes.labelcolor": INK,
        "axes.linewidth": 0.6,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": True,
        "axes.axisbelow": True,
        "grid.color": GRID,
        "grid.linewidth": 0.6,
        "xtick.color": INK2,
        "ytick.color": INK2,
        "xtick.labelcolor": INK,
        "ytick.labelcolor": INK,
        "xtick.major.size": 3,
        "ytick.major.size": 3,
        "xtick.minor.size": 1.5,
        "ytick.minor.size": 1.5,
        "xtick.major.width": 0.6,
        "ytick.major.width": 0.6,
        "legend.fontsize": 7.5,
        "legend.frameon": False,
        "legend.handlelength": 2.2,
        "lines.linewidth": 1.5,
        "lines.markersize": 5,
        "savefig.bbox": "tight",
        "savefig.pad_inches": 0.03,
        "pdf.fonttype": 42,
    })


def line(ax, x, y, color, marker, label=None, ls="-", hollow=False, **kw):
    """A 1.5 pt line with markers ringed in the surface colour."""
    ax.plot(x, y, ls=ls, color=color, marker=marker, label=label,
            markerfacecolor="white" if hollow else color,
            markeredgecolor=color if hollow else "white",
            markeredgewidth=1.0 if hollow else 0.8, zorder=3, **kw)


def end_label(ax, x, y, text, color, dx=4, dy=0, ha="left"):
    """Direct label at a series' end; text in ink, a colour swatch carries identity."""
    ax.annotate(text, (x, y), xytext=(dx, dy), textcoords="offset points",
                ha=ha, va="center", fontsize=7.5, color=INK,
                bbox=dict(boxstyle="round,pad=0.15", fc="white", ec="none", alpha=0.85))


def panel_tag(ax, tag):
    ax.set_title(tag, loc="left", fontweight="bold", color=INK, pad=4)


def pow2_axis(ax, which, values):
    """log2 axis ticked at exactly the values sampled."""
    axis = ax.xaxis if which == "x" else ax.yaxis
    (ax.set_xscale if which == "x" else ax.set_yscale)("log", base=2)
    axis.set_major_locator(FixedLocator(values))
    axis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
    axis.set_minor_locator(NullLocator())


def pow10_fmt(v, _):
    e = int(round(math.log10(v))) if v > 0 else 0
    return rf"$10^{{{e}}}$" if abs(v - 10 ** e) < 1e-9 * v else ""


def save(fig, out, name, png):
    out.mkdir(parents=True, exist_ok=True)
    fig.savefig(out / f"{name}.pdf")
    if png:
        fig.savefig(out / f"{name}.png", dpi=200)
    plt.close(fig)
    print(f"  wrote {out / name}.pdf" + (" (+ .png)" if png else ""))


# --- data --------------------------------------------------------------------
def read(path):
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    for r in rows:
        for k, v in r.items():
            try:
                r[k] = float(v)
            except ValueError:
                pass
    return rows


def col(rows, key, **where):
    return np.array([r[key] for r in rows
                     if all(r[k] == v for k, v in where.items())])


def n_at(rows, target=0.8):
    """First crossing of E = target, interpolated linearly in log(n/P)."""
    for a, b in zip(rows, rows[1:]):
        ea, eb = a["efficiency"], b["efficiency"]
        if ea < target <= eb:
            la, lb = math.log(a["n_per_P"]), math.log(b["n_per_P"])
            return math.exp(la + (target - ea) / (eb - ea) * (lb - la))
    return None


# --- figures -----------------------------------------------------------------
def fig_q3_kappa(res, out, png):
    rows = read(res / "kappa_pcg_p16.csv")
    Ns = sorted({int(r["N"]) for r in rows})
    ds = sorted({int(r["d"]) for r in rows})
    fig, (a, b) = plt.subplots(1, 2, figsize=(6.5, 2.7), constrained_layout=True)

    # (a) k against N, one line per d, dashed: (ln10/2) d sqrt(kappa)
    ramp = BLUE_RAMP[1:1 + len(ds)] if len(ds) <= 5 else BLUE_RAMP
    markers = ["o", "s", "^", "D", "v", "P"]
    for d, c, m in zip(ds, ramp, markers):
        N = col(rows, "N", d=d)
        k = col(rows, "k", d=d)
        sk = col(rows, "sqrt_kappa", d=d)
        a.plot(N, d * sk, ls=(0, (4, 2)), lw=1.0, color=c, alpha=0.7, zorder=2)
        line(a, N, k, c, m, label=rf"$d = {d}$")
    pow2_axis(a, "x", Ns)
    a.set_yscale("log")
    a.set_xlabel(r"$N$")
    a.set_ylabel(r"iterations $k$")
    a.plot([], [], ls=(0, (4, 2)), lw=1.0, color=REF, label=r"$d\sqrt{\kappa}$")
    a.legend(loc="upper left", ncol=1)
    panel_tag(a, r"(a) iterations, slope 1 in $N$")

    # (b) k / sqrt(kappa) against d, one line per N
    ramp = BLUE_RAMP[-len(Ns):] if len(Ns) <= len(BLUE_RAMP) else \
        [plt.matplotlib.colors.to_hex(c) for c in
         plt.matplotlib.colors.LinearSegmentedColormap.from_list(
             "b", [BLUE_RAMP[0], BLUE_RAMP[-1]])(np.linspace(0, 1, len(Ns)))]
    dd = np.linspace(min(ds), max(ds), 50)
    b.plot(dd, dd, ls=(0, (4, 2)), color=INK2, lw=1.0, zorder=2)
    b.annotate(r"$k = d\sqrt{\kappa}$", (dd[-1], dd[-1]), xytext=(-4, 6),
               textcoords="offset points", ha="right", fontsize=8, color=INK)
    for N, c in zip(Ns, ramp):
        d = col(rows, "d", N=N)
        r = col(rows, "k", N=N) / col(rows, "sqrt_kappa", N=N)
        line(b, d, r, c, "o", label=rf"$N = {N}$")
    b.set_xticks(ds)
    b.set_xlabel(r"digits $d$")
    b.set_ylabel(r"$k/\sqrt{\kappa}$")
    b.set_ylim(bottom=0)
    b.legend(loc="upper left", ncol=2, columnspacing=1.0)
    panel_tag(b, r"(b) iterations per $\sqrt{\kappa}$")
    save(fig, out, "q3_kappa", png)

    # numbers for the write-up
    print("  PCG cost per digit (k_8 - k_6) / (2 sqrt kappa), and k_8 / (d sqrt kappa):")
    for N in Ns:
        k6 = col(rows, "k", N=N, d=6)[0]
        k8 = col(rows, "k", N=N, d=8)[0]
        sk = col(rows, "sqrt_kappa", N=N, d=8)[0]
        print(f"    N = {N:5d}  {(k8 - k6) / (2 * sk):.3f}   k8/(d sqrt kappa) = {k8 / (8 * sk):.3f}")


def fig_q3_vs_jacobi(res, out, png):
    jac = [r for r in read(res / "kappa.csv") if r["d"] == 8]
    pcg = [r for r in read(res / "kappa_pcg_p16.csv") if r["d"] == 8]
    fig, ax = plt.subplots(figsize=(3.4, 2.6), constrained_layout=True)
    Nj, kj = col(jac, "N"), col(jac, "k")
    Np, kp = col(pcg, "N"), col(pcg, "k")
    # slope guides through the last common point
    for N, k, p in ((Nj, kj, 2), (Np, kp, 1)):
        g = np.array([N[0], N[-1]])
        ax.plot(g, k[-1] * (g / N[-1]) ** p, ls=(0, (4, 2)), lw=1.0, color=REF, zorder=2)
    line(ax, Nj, kj, SLOT[0], "o")
    line(ax, Np, kp, SLOT[1], "s")
    end_label(ax, Nj[-1], kj[-1], r"Jacobi, $\propto N^2$", SLOT[0], dx=8, dy=-2)
    end_label(ax, Np[-1], kp[-1], r"PCG, $\propto N$", SLOT[1], dx=-4, dy=-11, ha="right")
    pow2_axis(ax, "x", sorted(set(Nj) | set(Np)))
    ax.set_yscale("log")
    ax.yaxis.set_major_formatter(FuncFormatter(pow10_fmt))
    ax.set_xlabel(r"$N$")
    ax.set_ylabel(r"iterations to $d = 8$ digits")
    common = sorted(set(Nj) & set(Np))
    if common:
        n = common[-1]
        ratio = kj[list(Nj).index(n)] / kp[list(Np).index(n)]
        ax.text(0.97, 0.04, rf"$N = {n:g}$: PCG needs {ratio:.0f}$\times$ fewer",
                transform=ax.transAxes, va="bottom", ha="right", fontsize=7.5, color=INK2)
    save(fig, out, "q3_vs_jacobi", png)


def fig_scaling_eff(res, out, png):
    data = {key: read(res / f"{stem}.csv") for key, stem, *_ in SOLVERS
            if (res / f"{stem}.csv").exists()}
    fig, (a, b) = plt.subplots(1, 2, figsize=(6.5, 3.0), constrained_layout=True)

    a.axhline(0.8, color=REF, lw=1.0, ls=(0, (4, 2)), zorder=2)
    a.text(40, 0.8, r"$E = 0.8$", va="bottom", fontsize=7.5, color=INK2)
    print("  n_0.8 (log-interpolated) and peak GFLOPS at P = 16:")
    for key, _, label, c, m in SOLVERS:
        if key not in data:
            continue
        rows = data[key]
        x, e = col(rows, "n_per_P"), col(rows, "efficiency")
        line(a, x, e, c, m, label=label)
        n08 = n_at(rows)
        if n08:
            a.plot([n08, n08], [0, 0.8], color=c, lw=0.8, ls=":", zorder=2)
        g = col(rows, "gflops_p")
        line(b, x, g, c, m, label=label)
        i = int(np.argmax(g))
        print(f"    {label.replace('$', ''):28s} n_0.8 = "
              f"{f'{n08:9.3g}' if n08 else '  (never)'}   E_max = {e.max():.2f}   "
              f"peak {g[i]:.1f} GFLOPS at N = {rows[i]['N']:g}")
    for ax in (a, b):
        ax.set_xscale("log")
        ax.xaxis.set_major_formatter(FuncFormatter(pow10_fmt))
        ax.set_xlabel(r"points per rank $n/P$")
    a.set_ylim(0, 1.05)
    a.set_ylabel(r"efficiency $T_1/(P\,T_P)$")
    panel_tag(a, "(a) parallel efficiency, P = 16")
    b.set_ylim(0, 1.15 * max(max(col(r, "gflops_p")) for r in data.values()))
    b.set_ylabel("GFLOPS")
    # one shared legend is enough; name the peak instead
    best = max(((k, max(col(data[k], "gflops_p"))) for k in data), key=lambda t: t[1])
    rows = data[best[0]]
    i = int(np.argmax(col(rows, "gflops_p")))
    b.annotate(f"{best[1]:.1f} GFLOPS", (rows[i]["n_per_P"], best[1]), xytext=(-7, 1),
               textcoords="offset points", ha="right", fontsize=7.5, color=INK)
    panel_tag(b, "(b) throughput, P = 16")
    h, l = a.get_legend_handles_labels()
    fig.legend(h, l, loc="outside lower center", ncol=len(h))
    save(fig, out, "scaling_eff", png)


def fig_scaling_breakdown(res, out, png):
    keys = [s for s in SOLVERS if s[0] != "jacobi" and (res / f"{s[1]}.csv").exists()]
    fig, axes = plt.subplots(1, len(keys), figsize=(6.5, 2.5), sharey=True,
                             constrained_layout=True)
    parts = [  # column, label, colour, marker, linestyle, hollow
        ("exchange_frac", "ghost exchange", SLOT[0], "o", "-", False),
        ("allreduce_frac", r"fine-grid Allreduce", SLOT[1], "s", "-", False),
        ("coarse_frac", "coarse correction (total)", SLOT[2], "^", "-", False),
        ("coarse_allreduce_frac", "  of which Allreduce", SLOT[2], "^", (0, (3, 1.5)), True),
    ]
    for ax, (key, stem, label, *_), tag in zip(axes, keys, "abcd"):
        rows = read(res / f"{stem}.csv")
        x = col(rows, "n_per_P")
        for c_, lab, c, m, ls, hollow in parts:
            y = col(rows, c_)
            if not y.any():
                continue
            line(ax, x, y, c, m, label=lab, ls=ls, hollow=hollow)
        ax.set_xscale("log")
        ax.xaxis.set_major_formatter(FuncFormatter(pow10_fmt))
        ax.set_xlabel(r"$n/P$")
        ax.set_ylim(0, 1)
        panel_tag(ax, f"({tag}) {label}")
    axes[0].set_ylabel(r"fraction of $T_{16}$")
    handles, labels = axes[-1].get_legend_handles_labels()
    fig.legend(handles, labels, loc="outside lower center", ncol=4)
    save(fig, out, "scaling_breakdown", png)


def fig_q4_coarse(res, out, png):
    rows = read(res / "coarse_p16.csv")
    Ns = sorted({int(r["N"]) for r in rows})
    ramp = BLUE_RAMP[-len(Ns):]
    fig, (a, b, c) = plt.subplots(1, 3, figsize=(6.5, 2.55), constrained_layout=True)

    # (a) iterations against H/h: all N collapse onto one line
    allH, allk = [], []
    for N, col_ in zip(Ns, ramp):
        sub = [r for r in rows if int(r["N"]) == N and r["Nc"] > 0]
        H, k = col(sub, "H_over_h"), col(sub, "iters")
        allH += list(H)
        allk += list(k)
        line(a, H, k, col_, "o", label=rf"$N = {N}$")
    slope = np.exp(np.mean(np.log(np.array(allk) / np.array(allH))))
    g = np.array([min(allH), max(allH)])
    a.plot(g, slope * g, ls=(0, (4, 2)), lw=1.0, color=REF, zorder=2)
    a.text(0.97, 0.05, rf"$k \approx {slope:.1f}\,H/h$", transform=a.transAxes,
           ha="right", fontsize=8, color=INK)
    Hs = sorted({int(h) for h in allH})
    pow2_axis(a, "x", Hs)
    a.xaxis.set_major_formatter(FuncFormatter(
        lambda v, _: f"{v:g}" if round(math.log2(v)) % 2 else ""))
    a.set_yscale("log", base=2)
    a.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
    a.set_xlabel(r"$H/h = N/N_c$")
    a.set_ylabel(r"iterations ($d = 8$)")
    a.legend(loc="upper left", fontsize=7)
    panel_tag(a, "(a) iterations")

    # (b) solve time relative to plain PCG (Nc = 0) at the same N
    b.axhline(1.0, color=REF, lw=1.0, ls=(0, (4, 2)), zorder=2)
    b.text(4, 1.03, "plain PCG", va="bottom", fontsize=7.5, color=INK2)
    best = {}
    for N, col_ in zip(Ns, ramp):
        sub = [r for r in rows if int(r["N"]) == N]
        t0 = [r["t_solve"] for r in sub if r["Nc"] == 0][0]
        cs = [r for r in sub if r["Nc"] > 0]
        Nc, rel = col(cs, "Nc"), col(cs, "t_solve") / t0
        line(b, Nc, rel, col_, "o")
        i = int(np.argmin(rel))
        best[N] = (Nc[i], rel[i], t0)
        b.plot(Nc[i], rel[i], marker="o", ms=9, mfc="none", mec=INK, mew=0.8, zorder=4)
    Ncs = sorted({int(r["Nc"]) for r in rows if r["Nc"] > 0})
    pow2_axis(b, "x", Ncs)
    b.set_yscale("log", base=2)
    b.yaxis.set_major_locator(FixedLocator([0.125, 0.25, 0.5, 1, 2, 4]))
    b.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
    b.yaxis.set_minor_locator(NullLocator())
    b.set_xlabel(r"coarse grid $N_c$")
    b.set_ylabel(r"$T_\mathrm{solve}\,/\,T_\mathrm{solve}^\mathrm{PCG}$")
    panel_tag(b, "(b) time vs. plain PCG")

    # (c) coarse share of the solve time
    for N, col_ in zip(Ns, ramp):
        sub = [r for r in rows if int(r["N"]) == N and r["Nc"] > 0]
        line(c, col(sub, "Nc"), col(sub, "coarse_frac"), col_, "o")
    pow2_axis(c, "x", Ncs)
    c.set_ylim(0, 1)
    c.set_xlabel(r"coarse grid $N_c$")
    c.set_ylabel(r"$t_\mathrm{coarse}\,/\,T_\mathrm{solve}$")
    panel_tag(c, "(c) coarse share")
    save(fig, out, "q4_coarse", png)

    print(f"  coarse correction, P = 16: iterations ~ {slope:.2f} H/h; best Nc per N:")
    for N, (nc, rel, t0) in best.items():
        print(f"    N = {N:5d}  Nc = {nc:4g}  {rel:.3f} x plain PCG "
              f"({1 / rel:.1f}x faster; plain {t0 * 1e3:.1f} ms)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--results", type=Path, default=HERE / "results")
    ap.add_argument("--out", type=Path, default=HERE / "report" / "figures")
    ap.add_argument("--png", action="store_true", help="also write PNG previews")
    args = ap.parse_args()
    style()
    for f in (fig_q3_kappa, fig_q3_vs_jacobi, fig_scaling_eff,
              fig_scaling_breakdown, fig_q4_coarse):
        print(f.__name__[4:])
        f(args.results, args.out, args.png)


if __name__ == "__main__":
    main()
