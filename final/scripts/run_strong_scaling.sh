#!/usr/bin/env bash
# Strong scaling: fixed global problem, increase the number of ranks.
# Speedup S(P) = T(1) / T(P), efficiency E(P) = S(P) / P.
#
#   NELEM      elements per direction        (default: 32)
#   NPTS       GLL points per element; a high order does more arithmetic per
#              byte of memory traffic, so the runs are less limited by
#              memory bandwidth          (default: 12)
#   RANKS      list of rank counts           (default: powers of 2 up to MAX_RANKS)
#   MAX_RANKS  largest rank count            (default: 256)
#   MAX_ITERS  GMRES iteration cap; a fixed cap keeps every run doing the
#              same work (default: 200)
#   TOL        GMRES relative residual tolerance (default: 1e-10)
#   STUDY      results subdirectory (default: strong_scaling)
# plus the settings in common.sh (REPS repetitions per rank count, PRECOND
# the preconditioner).
#
# GMRES keeps every Krylov vector and orthogonalizes against all of them, so
# the single-rank run at the iteration cap takes far longer than with CG
# (about 200^2 / 2 dot products and updates of 450 MB vectors): TIME_LIMIT
# defaults to 02:00:00 here.
TIME_LIMIT=${TIME_LIMIT:-02:00:00}
source "$(dirname "$0")/common.sh"

NELEM=${NELEM:-32}
NPTS=${NPTS:-12}
MAX_RANKS=${MAX_RANKS:-256}
RANKS=${RANKS:-$(powers_of_two_up_to "$MAX_RANKS")}
MAX_ITERS=${MAX_ITERS:-200}
TOL=${TOL:-1e-10}
STUDY=${STUDY:-strong_scaling}

for p in $RANKS; do
  for rep in $(seq 1 "$REPS"); do
    submit_run "$STUDY" "$(printf 'ranks%05d_rep%d' "$p" "$rep")" "$p" \
      --nelem "$NELEM" --npts "$NPTS" --max-iters "$MAX_ITERS" --tol "$TOL"
  done
done
