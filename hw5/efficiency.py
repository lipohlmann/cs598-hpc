#!/usr/bin/env python3
"""Parallel efficiency from the rows written by `hw5 scaling` (scaling.sh).

    python3 efficiency.py results/scaling.csv results/efficiency.csv

For every N with a P = 1 row, each P > 1 row becomes one output row:
    E = T_1 / (P * T_P), plus the fractions of T_P spent in the ghost exchange,
    in the fine-grid Allreduces, and (coarse-grid correction runs, whose CSV
    has t_coarse columns) in the whole coarse part and in its Allreduce, and
    the GFLOPS of both runs.
If a (P, N) pair appears more than once (repeated jobs), the fastest is used.
Standard library only.
"""
import csv
import sys


def main(src, dst):
    best = {}  # (P, N) -> row with the smallest t_solve
    with open(src, newline="") as f:
        for row in csv.DictReader(f):
            key = (int(row["P"]), int(row["N"]))
            if key not in best or float(row["t_solve"]) < float(best[key]["t_solve"]):
                best[key] = row

    out = []
    for (p, n), row in sorted(best.items()):
        if p == 1 or (1, n) not in best:
            continue
        serial = best[(1, n)]
        if int(serial["iters"]) != int(row["iters"]):
            sys.exit(f"N = {n}: P = 1 and P = {p} ran different iteration counts")
        t1, tp = float(serial["t_solve"]), float(row["t_solve"])
        out.append({
            "P": p,
            "N": n,
            "n_per_P": float(row["n_per_P"]),
            "iters": int(row["iters"]),
            "t1": t1,
            "tp": tp,
            "speedup": t1 / tp,
            "efficiency": t1 / (p * tp),
            "exchange_frac": float(row["t_exchange"]) / tp,
            "allreduce_frac": float(row["t_allreduce"]) / tp,
            "coarse_frac": float(row.get("t_coarse") or 0.0) / tp,
            "coarse_allreduce_frac":
                float(row.get("t_coarse_allreduce") or 0.0) / tp,
            "gflops_1": float(serial["gflops"]),
            "gflops_p": float(row["gflops"]),
        })

    with open(dst, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(out[0].keys()))
        writer.writeheader()
        writer.writerows(out)
    for r in out:
        print(f"P = {r['P']:3d}  N = {r['N']:5d}  n/P = {r['n_per_P']:10.0f}  "
              f"E = {r['efficiency']:.3f}  exchange {r['exchange_frac']:.1%}  "
              f"allreduce {r['allreduce_frac']:.1%}  "
              f"coarse {r['coarse_frac']:.1%} "
              f"(its allreduce {r['coarse_allreduce_frac']:.1%})  "
              f"{r['gflops_p']:.2f} GFLOPS")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
