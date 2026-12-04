#!/usr/bin/env python3
"""Post-process the study results written by the scripts in this directory.

Usage:
    python scripts/analyze.py [RESULTS_DIR]      (default: ./results)

Reads RESULTS_DIR/<study>/*.csv (one row per run, written by `final --csv`)
and writes figures to RESULTS_DIR/figures and tables (Markdown and CSV) to
RESULTS_DIR/tables. Studies that have no results are skipped; so are runs
still missing (the scripts can be re-run while jobs are queued).

Studies: p_convergence, h_convergence, strong_scaling, weak_scaling (the
unpreconditioned solver), strong_scaling_<precond> and weak_scaling_<precond>
(the same with a preconditioner; also compared against the unpreconditioned
study in strong_scaling_precond.png / weak_scaling_precond.png), and
precond_h / precond_p (the preconditioner comparison, run_precond_comparison.sh).

Requires pandas and matplotlib.

Definitions
-----------
* Times are the maximum over ranks (the slowest rank sets the wall time).
  Repeated runs are combined with the median.
* Strong scaling, baseline = smallest rank count P0 with time T0:
      speedup S(P) = P0 * T0 / T(P),   efficiency E(P) = S(P) / P.
* Weak scaling: E(P) = T0 / T(P), computed for the total solve time and for
  the time per GMRES iteration (the GMRES iteration count grows with the
  problem size, so the per-iteration efficiency isolates the parallel
  overhead). Time per iteration = solve time / matvecs (one per iteration
  plus the initial residual). The baseline T0 is the 2-rank run (see
  WEAK_BASELINE_RANKS): the 1-rank Schwarz run converges before the
  iteration cap, and its shorter Krylov basis makes each iteration cheaper,
  so it is not comparable to the capped runs at larger rank counts.
* GMRES runs that stopped at the iteration cap have iters = -1 in the CSV;
  the tables show the iterations done and a `converged` column.
* Time breakdown of the solve: Kronecker products, gather-scatter (gslib),
  Allreduce, the local work of the preconditioner, the rest of the matvec
  (mask, loop overhead) and the rest of GMRES (orthogonalization updates,
  local dot products, Givens rotations, forming the solution, preconditioner
  setup). The "rest" columns are differences of maxima over ranks, clipped at
  zero. The gather-scatter timer counts the calls in the matvec and in the
  Schwarz preconditioner together; they move the same data, so the time is
  split between the two in proportion to their call counts.
* Load imbalance = max / average over ranks of the Kronecker time.
* Preconditioner comparison (precond_h, precond_p): medians over the
  repetitions of the iterations, time to solution and time per iteration,
  and the speedup in time to solution over no preconditioner on the same
  problem. GMRES is not restarted, so iteration j orthogonalizes against j
  vectors: the average time per iteration grows with the iteration count,
  and a preconditioner that needs fewer iterations can cost less per
  iteration even though each one also applies the preconditioner.
"""

import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402
from matplotlib.ticker import FixedLocator, NullLocator  # noqa: E402

# large text, so the figures stay readable on presentation slides
plt.rcParams.update({
    "font.size": 16,
    "axes.titlesize": 17,
    "axes.labelsize": 17,
    "xtick.labelsize": 15,
    "ytick.labelsize": 15,
    "legend.fontsize": 14,
    "legend.title_fontsize": 14,
    "lines.linewidth": 2.2,
    "lines.markersize": 8,
    "savefig.bbox": "tight",  # never clip long labels
})
SMALL_TEXT = 14  # the breakdown legend (outside the axes)


def rank_axis(ax, ranks, axis="x"):
    """Log2 axis with a plain-number tick (1, 2, 4, 8, ...) at every rank count."""
    ticks = [int(r) for r in ranks]
    target = ax.xaxis if axis == "x" else ax.yaxis
    (ax.set_xscale if axis == "x" else ax.set_yscale)("log", base=2)
    target.set_major_locator(FixedLocator(ticks))
    target.set_minor_locator(NullLocator())
    target.set_major_formatter(lambda v, _pos: f"{v:g}")


def load(results: Path, study: str) -> pd.DataFrame:
    files = sorted((results / study).glob("*.csv"))
    if not files:
        return pd.DataFrame()
    df = pd.concat([pd.read_csv(f) for f in files], ignore_index=True)
    # iterations actually performed (iters is -1 when the cap was reached);
    # every GMRES iteration does exactly one matvec, plus one for the residual
    df["iters_done"] = df["n_matvec"] - 1
    df["converged"] = df["iters"] >= 0
    if "precond" not in df:  # results written before the preconditioners
        df["precond"] = "none"
    for col in ["t_precond_max", "t_precond_avg", "t_precond_min", "n_precond"]:
        if col not in df:
            df[col] = 0.0
    return df


def write_table(df: pd.DataFrame, tables: Path, name: str, floatfmt: str = "{:.4g}"):
    df.to_csv(tables / f"{name}.csv", index=False)

    def fmt(v):
        if isinstance(v, (float, np.floating)):
            return floatfmt.format(v)
        return str(v)

    lines = ["| " + " | ".join(df.columns) + " |",
             "|" + "|".join("---" for _ in df.columns) + "|"]
    for _, row in df.iterrows():
        lines.append("| " + " | ".join(fmt(v) for v in row) + " |")
    (tables / f"{name}.md").write_text("\n".join(lines) + "\n")
    print(f"\n## {name}\n" + "\n".join(lines))


def p_convergence(df, figures, tables):
    df = df.sort_values(["nx", "npts"])
    fig, ax = plt.subplots(figsize=(6, 4.5))
    for nx, g in df.groupby("nx"):
        ax.semilogy(g["npts"], g["l2_error"], "o-", label=f"L2, ${nx}^3$ elements")
        ax.semilogy(g["npts"], g["linf_error"], "s--", label=f"Linf, ${nx}^3$ elements")
    ax.set_xlabel("GLL points per direction")
    ax.set_ylabel("error")
    ax.set_title("p-convergence")
    ax.grid(True, which="both", alpha=0.3)
    ax.legend()
    fig.tight_layout()
    fig.savefig(figures / "p_convergence.png", dpi=150)
    plt.close(fig)

    write_table(df[["nx", "npts", "dofs", "iters_done", "converged", "l2_error",
                    "linf_error"]]
                .rename(columns={"iters_done": "gmres_iters"}), tables, "p_convergence")


def h_convergence(df, figures, tables):
    df = df.copy()
    df["h"] = df["lx"] / df["nx"]
    df = df.sort_values(["npts", "h"], ascending=[True, False])
    rows = []
    fig, ax = plt.subplots(figsize=(6, 4.5))
    for npts, g in df.groupby("npts"):
        g = g.reset_index(drop=True)
        rate = [np.nan] + [
            np.log(g.l2_error[i - 1] / g.l2_error[i]) / np.log(g.h[i - 1] / g.h[i])
            for i in range(1, len(g))
        ]
        g["l2_rate"] = rate
        rows.append(g)
        line, = ax.loglog(g["h"], g["l2_error"], "o-", label=f"npts={npts} (p={npts - 1})")
        # The error is measured at the GLL nodes, where the function values
        # superconverge: O(h^(p+2)) rather than the O(h^(p+1)) of the
        # continuous L2 norm. Reference slope p+2 through the finest point.
        slope = npts + 1
        h_ref = np.array([g.h.iloc[0], g.h.iloc[-1]])
        ax.loglog(h_ref, g.l2_error.iloc[-1] * (h_ref / h_ref[-1]) ** slope, ":",
                  color=line.get_color(), lw=5, alpha=0.55, zorder=1,
                  dash_capstyle="round", label=f"$h^{{p+2}}$ = $h^{{{slope}}}$")
    # one plain tick per mesh instead of the default log ticks, which overlap
    hs = df.drop_duplicates("h")
    ax.xaxis.set_major_locator(FixedLocator(hs["h"].tolist()))
    ax.xaxis.set_minor_locator(NullLocator())
    ax.set_xticklabels([f"1/{n}" if lx == 1 else f"{h:.3g}"
                        for h, n, lx in zip(hs["h"], hs["nx"], hs["lx"])])
    ax.set_xlabel("element size h")
    ax.set_ylabel("L2 error (GLL nodes)")
    ax.set_title("h-convergence")
    ax.grid(True, which="both", alpha=0.3)
    ax.legend()
    fig.tight_layout()
    fig.savefig(figures / "h_convergence.png", dpi=150)
    plt.close(fig)

    out = pd.concat(rows)
    write_table(out[["npts", "nx", "h", "dofs", "iters_done", "converged", "l2_error",
                     "l2_rate", "linf_error"]].rename(columns={"iters_done": "gmres_iters"}),
                tables, "h_convergence")


def timing_summary(df):
    """Median over repetitions of the max-over-ranks times, per rank count."""
    df = df.copy()
    df["t_per_iter"] = df["t_solve_max"] / df["n_matvec"]
    df["imbalance"] = df["t_kronecker_max"] / df["t_kronecker_avg"]
    # share of the gather-scatter calls made by the matvec (the rest are the
    # preconditioner's, see the module docstring)
    df["gs_matvec_share"] = (df["n_matvec"] / df["n_gather_scatter"]).clip(upper=1)
    cols = ["t_setup_max", "t_solve_max", "t_matvec_max", "t_kronecker_max",
            "t_gather_scatter_max", "t_allreduce_max", "t_precond_max",
            "gs_matvec_share", "t_per_iter", "imbalance", "iters_done", "dofs"]
    g = df.groupby("ranks")[cols].median().reset_index()
    g["reps"] = df.groupby("ranks").size().values
    g["converged"] = df.groupby("ranks")["converged"].all().values
    gs_matvec = g.t_gather_scatter_max * g.gs_matvec_share
    gs_precond = g.t_gather_scatter_max - gs_matvec
    g["precond_local"] = (g.t_precond_max - gs_precond).clip(lower=0)
    g["other_matvec"] = (g.t_matvec_max - g.t_kronecker_max - gs_matvec).clip(lower=0)
    g["other_gmres"] = (g.t_solve_max - g.t_matvec_max - g.t_allreduce_max
                        - g.t_precond_max).clip(lower=0)
    return g.sort_values("ranks").reset_index(drop=True)


def breakdown_plot(g, figures, name, title):
    parts = [("t_kronecker_max", "Kronecker products"),
             ("t_gather_scatter_max", "gather-scatter (gslib)"),
             ("t_allreduce_max", "Allreduce"),
             ("precond_local", "preconditioner (local)"),
             ("other_matvec", "rest of matvec"),
             ("other_gmres", "rest of GMRES")]
    if not g["precond_local"].any():  # unpreconditioned: drop the empty part
        parts = [p for p in parts if p[0] != "precond_local"]
    x = np.arange(len(g))
    fig, axes = plt.subplots(1, 2, figsize=(11, 4.5))
    bottom = np.zeros(len(g))
    frac_bottom = np.zeros(len(g))
    total = sum(g[c].values for c, _ in parts)
    for col, label in parts:
        axes[0].bar(x, g[col], bottom=bottom, label=label)
        axes[1].bar(x, g[col] / total, bottom=frac_bottom, label=label)
        bottom += g[col].values
        frac_bottom += (g[col] / total).values
    for ax in axes:
        ax.set_xticks(x, g["ranks"].astype(str))
        ax.set_xlabel("MPI ranks")
    axes[0].set_ylabel("solve time [s]")
    axes[1].set_ylabel("fraction of solve time")
    axes[0].set_title(title)
    axes[1].set_title(title + " (fractions)")
    # legend outside the axes (the bars fill both panels), in stacking order
    handles, labels = axes[1].get_legend_handles_labels()
    fig.legend(handles[::-1], labels[::-1], loc="center left",
               bbox_to_anchor=(1.0, 0.5), fontsize=SMALL_TEXT, frameon=False)
    fig.tight_layout()
    fig.savefig(figures / f"{name}_breakdown.png", dpi=150, bbox_inches="tight")
    plt.close(fig)


def precond_title(name):
    """', <precond>' for strong_scaling_<precond>, '' for the main study."""
    pc = name.split("_scaling")[1].lstrip("_")
    return f", {pc}" if pc else ""


def strong_scaling(df, figures, tables, name="strong_scaling"):
    g = timing_summary(df)
    title = "strong scaling" + precond_title(name)
    p0, t0 = g.ranks.iloc[0], g.t_solve_max.iloc[0]
    g["speedup"] = p0 * t0 / g.t_solve_max
    g["efficiency"] = g.speedup / g.ranks

    fig, axes = plt.subplots(1, 2, figsize=(11, 4.5))
    axes[0].loglog(g.ranks, g.speedup, "o-", label="measured")
    axes[0].loglog(g.ranks, g.ranks / p0, "k--", label="ideal")
    axes[0].set_ylabel(f"speedup (vs {p0} rank{'s' if p0 > 1 else ''})")
    axes[1].semilogx(g.ranks, g.efficiency, "o-")
    axes[1].axhline(1.0, color="k", ls="--")
    axes[1].set_ylabel("parallel efficiency")
    axes[1].set_ylim(0, 1.2)
    for ax in axes:
        ax.set_xlabel("MPI ranks")
        rank_axis(ax, g.ranks)
        ax.grid(True, which="both", alpha=0.3)
    rank_axis(axes[0], g.ranks / p0, axis="y")  # ideal speedup values
    axes[0].legend()
    axes[0].set_title(f"{title} ({g.dofs.iloc[0] / 1e6:.0f}M dofs)")
    fig.tight_layout()
    fig.savefig(figures / f"{name}.png", dpi=150)
    plt.close(fig)
    breakdown_plot(g, figures, name, title)

    write_table(g[["ranks", "reps", "dofs", "iters_done", "converged", "t_setup_max",
                   "t_solve_max", "t_per_iter", "speedup", "efficiency",
                   "t_kronecker_max", "t_gather_scatter_max", "t_allreduce_max",
                   "t_precond_max", "imbalance"]]
                .rename(columns={"iters_done": "gmres_iters"}), tables, name)


WEAK_BASELINE_RANKS = 2  # see the module docstring


def weak_baseline(g):
    """Row of the weak-scaling baseline: the WEAK_BASELINE_RANKS run, or the
    smallest rank count if that run is missing."""
    match = g.index[g.ranks == WEAK_BASELINE_RANKS]
    return g.loc[match[0] if len(match) else g.index[0]]


def weak_scaling(df, figures, tables, name="weak_scaling"):
    g = timing_summary(df)
    title = "weak scaling" + precond_title(name)
    base = weak_baseline(g)
    g["efficiency_total"] = base.t_solve_max / g.t_solve_max
    g["efficiency_per_iter"] = base.t_per_iter / g.t_per_iter

    fig, axes = plt.subplots(1, 2, figsize=(11, 4.5))
    axes[0].semilogx(g.ranks, g.t_per_iter, "o-", label="time per GMRES iteration")
    axes[0].set_ylabel("time per iteration [s]")
    # efficiency only from the baseline up (the 1-rank run is not comparable)
    ge = g[g.ranks >= base.ranks]
    axes[1].semilogx(ge.ranks, ge.efficiency_per_iter, "o-", label="per iteration")
    axes[1].semilogx(ge.ranks, ge.efficiency_total, "s--", label="total solve")
    axes[1].axhline(1.0, color="k", ls="--")
    axes[1].set_ylabel(f"efficiency (vs {int(base.ranks)} ranks)")
    axes[1].set_ylim(0, 1.2)
    axes[1].legend()
    for ax in axes:
        ax.set_xlabel("MPI ranks")
        rank_axis(ax, g.ranks)
        ax.grid(True, which="both", alpha=0.3)
    per_rank = int(g.dofs.iloc[0])
    axes[0].set_title(f"{title} (~{per_rank / 1e3:.0f}k dofs/rank)")
    fig.tight_layout()
    fig.savefig(figures / f"{name}.png", dpi=150)
    plt.close(fig)
    breakdown_plot(g, figures, name, title)

    write_table(g[["ranks", "reps", "dofs", "iters_done", "converged", "t_setup_max",
                   "t_solve_max", "t_per_iter", "efficiency_per_iter",
                   "efficiency_total", "t_kronecker_max", "t_gather_scatter_max",
                   "t_allreduce_max", "t_precond_max", "imbalance"]]
                .rename(columns={"iters_done": "gmres_iters"}), tables, name)


# one fixed color, marker and line style per preconditioner, so the series are
# told apart without color too, and keep their look across every figure
PRECOND_ORDER = ["none", "jacobi", "schwarz"]
PRECOND_STYLE = {"none": dict(color="C0", marker="o", ls="-"),
                 "jacobi": dict(color="C1", marker="s", ls="--"),
                 "schwarz": dict(color="C2", marker="^", ls="-.")}


def precond_plot(ax, x, y, pc, converged=None, plot=None):
    """One preconditioner's series. Points that did not converge (stopped at
    the iteration cap) are drawn hollow."""
    plot = plot or ax.plot
    st = PRECOND_STYLE.get(pc, dict(marker="o", ls="-"))
    line, = plot(x, y, ls=st["ls"], color=st.get("color"), label=pc)
    color = line.get_color()
    x, y = np.asarray(x), np.asarray(y)
    ok = np.ones(len(x), bool) if converged is None else np.asarray(converged, bool)
    ax.plot(x[ok], y[ok], st["marker"], color=color, ms=7, ls="none")
    if (~ok).any():
        ax.plot(x[~ok], y[~ok], st["marker"], color=color, ms=7, ls="none",
                mfc="white", mew=1.5)


def legend_title(g):
    """Legend title; notes the hollow markers when some runs hit the cap."""
    if g.converged.all():
        return "preconditioner"
    return "preconditioner\n(hollow: hit iteration cap)"


def grid_axes():
    """2x2 grid for the three-panel figures: three plots, with the fourth cell
    holding the legend, so the panels stay large on a 4:3 slide."""
    fig, axs = plt.subplots(2, 2, figsize=(10, 7.8))
    axs = axs.ravel()
    axs[3].axis("off")
    return fig, axs[:3], axs[3]


def grid_legend(axes, legend_ax, title):
    handles, labels = axes[0].get_legend_handles_labels()
    legend_ax.legend(handles, labels, title=title, loc="center",
                     fontsize=17, title_fontsize=17)


def precond_sweep(df, figures, tables, name, xcol, xlabel, fixed):
    """Preconditioner comparison over one discretization parameter (xcol =
    nx for the h sweep, npts for the p sweep): GMRES iterations, time to
    solution and time per iteration, medians over the repetitions."""
    df = df.copy()
    df["t_per_iter"] = df["t_solve_max"] / df["n_matvec"]
    keys = ["precond", "nx", "npts"]
    g = (df.groupby(keys)
           .agg(dofs=("dofs", "first"), reps=("label", "size"),
                iters_done=("iters_done", "median"),
                converged=("converged", "all"),
                t_solve_max=("t_solve_max", "median"),
                t_per_iter=("t_per_iter", "median"),
                t_precond_max=("t_precond_max", "median"),
                l2_error=("l2_error", "median"))
           .reset_index())
    # time to solution relative to no preconditioner on the same problem
    base = g[g.precond == "none"].set_index(["nx", "npts"])["t_solve_max"]
    g["speedup_vs_none"] = [
        base.get((nx, n), np.nan) / t for nx, n, t in zip(g.nx, g.npts, g.t_solve_max)]
    g["precond"] = pd.Categorical(g["precond"], PRECOND_ORDER + sorted(
        set(g.precond) - set(PRECOND_ORDER)), ordered=True)
    g = g.sort_values(["precond", xcol]).reset_index(drop=True)

    fig, axes, legend_ax = grid_axes()
    for pc, gp in g.groupby("precond", observed=True):
        precond_plot(axes[0], gp[xcol], gp.iters_done, pc, gp.converged)
        precond_plot(axes[1], gp[xcol], gp.t_solve_max, pc, gp.converged)
        precond_plot(axes[2], gp[xcol], gp.t_per_iter, pc, gp.converged)
    axes[0].set_ylabel("GMRES iterations")
    axes[1].set_ylabel("solve time [s]")
    axes[2].set_ylabel("time per iteration [s]")
    titles = ["iterations", "time to solution", "cost per iteration"]
    for ax, t in zip(axes, titles):
        if xcol == "nx":
            ax.set_xscale("log", base=2)
            ax.xaxis.set_major_locator(FixedLocator(sorted(g[xcol].unique())))
            ax.xaxis.set_minor_locator(NullLocator())
            ax.xaxis.set_major_formatter(lambda v, _pos: f"{v:g}")
        else:
            ax.set_xticks(sorted(g[xcol].unique()))
        ax.set_yscale("log")
        ax.set_xlabel(xlabel)
        ax.set_title(f"{t} ({fixed})")
        ax.grid(True, which="both", alpha=0.3)
    grid_legend(axes, legend_ax, legend_title(g))
    fig.tight_layout()
    fig.savefig(figures / f"{name}.png", dpi=150)
    plt.close(fig)

    write_table(g[["precond", "nx", "npts", "dofs", "reps", "iters_done", "converged",
                   "t_solve_max", "t_per_iter", "t_precond_max", "speedup_vs_none",
                   "l2_error"]].rename(columns={"iters_done": "gmres_iters"}),
                tables, name)


def precond_h(df, figures, tables):
    npts = ", ".join(str(n) for n in sorted(df.npts.unique()))
    precond_sweep(df, figures, tables, "precond_h", "nx",
                  "elements per direction", f"npts = {npts}")


def precond_p(df, figures, tables):
    nx = ", ".join(str(n) for n in sorted(df.nx.unique()))
    precond_sweep(df, figures, tables, "precond_p", "npts",
                  "GLL points per direction", f"${nx}^3$ elements")


def scaling_comparison(dfs, figures, tables, kind):
    """Strong or weak scaling of every preconditioner on one figure: time per
    iteration and the efficiency based on it."""
    rows = []
    for pc, df in dfs.items():
        g = timing_summary(df)
        g.insert(0, "precond", pc)
        if kind == "strong":
            p0, t0 = g.ranks.iloc[0], g.t_per_iter.iloc[0]
            g["efficiency_per_iter"] = p0 * t0 / (g.t_per_iter * g.ranks)
        else:
            g["efficiency_per_iter"] = weak_baseline(g).t_per_iter / g.t_per_iter
        rows.append(g)
    g = pd.concat(rows, ignore_index=True)

    # no solve-time panel: the runs stop at different iteration counts (most
    # hit the cap), so only the per-iteration cost is comparable
    fig, axes = plt.subplots(1, 2, figsize=(11, 5.2))
    for pc, gp in g.groupby("precond", sort=False):
        plot = axes[0].loglog if kind == "strong" else axes[0].semilogx
        precond_plot(axes[0], gp.ranks, gp.t_per_iter, pc, gp.converged, plot)
        if kind == "weak":  # efficiency only from the baseline up
            gp = gp[gp.ranks >= weak_baseline(gp).ranks]
        precond_plot(axes[1], gp.ranks, gp.efficiency_per_iter, pc, gp.converged,
                     axes[1].semilogx)
    axes[0].set_ylabel("time per iteration [s]")
    axes[1].set_ylabel("efficiency" if kind == "strong" else
                       f"efficiency (vs {WEAK_BASELINE_RANKS} ranks)")
    axes[1].axhline(1.0, color="k", ls="--")
    axes[1].set_ylim(0, 1.2)
    for ax in axes:
        ax.set_xlabel("MPI ranks")
        rank_axis(ax, sorted(g.ranks.unique()))
        ax.grid(True, which="both", alpha=0.3)
    axes[0].set_title("cost per iteration")
    axes[1].set_title("efficiency per iteration")
    # legend in one row below the panels
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, title=legend_title(g).replace("\n", " "),
               loc="lower center", ncol=len(labels), bbox_to_anchor=(0.5, -0.02),
               frameon=False)
    fig.tight_layout(rect=(0, 0.14, 1, 1))
    fig.savefig(figures / f"{kind}_scaling_precond.png", dpi=150)
    plt.close(fig)

    write_table(g[["precond", "ranks", "reps", "iters_done", "converged",
                   "t_solve_max", "t_per_iter", "efficiency_per_iter",
                   "t_precond_max"]].rename(columns={"iters_done": "gmres_iters"}),
                tables, f"{kind}_scaling_precond")


def main():
    results = Path(sys.argv[1] if len(sys.argv) > 1 else "results")
    figures, tables = results / "figures", results / "tables"
    figures.mkdir(parents=True, exist_ok=True)
    tables.mkdir(parents=True, exist_ok=True)

    studies = {"p_convergence": p_convergence, "h_convergence": h_convergence,
               "strong_scaling": strong_scaling, "weak_scaling": weak_scaling,
               "precond_h": precond_h, "precond_p": precond_p}
    for pc in PRECOND_ORDER[1:]:
        studies[f"strong_scaling_{pc}"] = (
            lambda df, f, t, n=f"strong_scaling_{pc}": strong_scaling(df, f, t, n))
        studies[f"weak_scaling_{pc}"] = (
            lambda df, f, t, n=f"weak_scaling_{pc}": weak_scaling(df, f, t, n))
    found = False
    loaded = {}
    for study, func in studies.items():
        df = load(results, study)
        if df.empty:
            print(f"(no results for {study}, skipped)")
            continue
        found = True
        loaded[study] = df
        func(df, figures, tables)

    # scaling of every preconditioner together, once more than one has results
    for kind in ["strong", "weak"]:
        dfs = {pc: loaded[s] for pc in PRECOND_ORDER
               for s in [f"{kind}_scaling" + ("" if pc == "none" else f"_{pc}")]
               if s in loaded}
        if len(dfs) > 1:
            scaling_comparison(dfs, figures, tables, kind)
    if not found:
        sys.exit(f"no results found in {results}")
    print(f"\nfigures: {figures}\ntables:  {tables}")


if __name__ == "__main__":
    main()
