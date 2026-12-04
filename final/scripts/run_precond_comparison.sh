#!/usr/bin/env bash
# Preconditioner comparison: none, Jacobi and overlapping Schwarz (see
# include/jacobi.h, include/schwarz.h) on the same problems. Parts:
#
#   h       fixed order (NPTS_H), refine the mesh (NELEMS_H), solved to TOL:
#           how the iteration count and time to solution grow with 1/h.
#           Study precond_h.
#   p       fixed mesh (NELEM_P), raise the order (NPTS_P), solved to TOL:
#           how they grow with the order. Study precond_p.
#   strong  run_strong_scaling.sh with each preconditioner other than none
#           (none is the main strong_scaling study): the cost per iteration
#           and its scaling, iteration cap as in the main study.
#           Studies strong_scaling_jacobi, strong_scaling_schwarz.
#   weak    the same with run_weak_scaling.sh. Studies weak_scaling_jacobi,
#           weak_scaling_schwarz.
#
# Labels are <precond>_npts<NN>_nelem<NNN>_rep<R>. GMRES is not restarted, so
# its cost grows with the square of the iteration count; MAX_ITERS caps it.
# Runs that do not reach TOL within the cap are reported as not converged
# (iters = -1 in the CSV); for the unpreconditioned solver on the larger
# problems that is the expected result.
#
#   PRECONDS   preconditioners to compare      (default: none jacobi schwarz)
#   PARTS      parts to run                    (default: h p strong weak)
#   NPTS_H     GLL points per element, h part  (default: 8)
#   NELEMS_H   elements per direction, h part  (default: 4 8 16 32)
#   NELEM_P    elements per direction, p part  (default: 8)
#   NPTS_P     GLL points per element, p part  (default: 4 6 8 10 12 14 16)
#   RANKS      MPI ranks for the h and p parts (default: 32)
#   TOL        GMRES relative tolerance        (default: 1e-10)
#   MAX_ITERS  GMRES iteration cap, h and p    (default: 2000)
# plus the settings in common.sh (REPS repetitions of every h and p run, for
# the timings; the iteration counts do not change between repetitions).
# TIME_LIMIT defaults to 01:00:00 for the h and p parts: the largest
# unpreconditioned runs do up to MAX_ITERS iterations. The strong and weak
# parts keep the defaults of their scripts.
dir="$(dirname "$0")"
TIME_LIMIT_SCALING=${TIME_LIMIT-}  # unset: the scaling scripts' defaults
TIME_LIMIT=${TIME_LIMIT:-01:00:00}
source "$dir/common.sh"

PRECONDS=${PRECONDS:-"none jacobi schwarz"}
PARTS=${PARTS:-"h p strong weak"}
NPTS_H=${NPTS_H:-8}
NELEMS_H=${NELEMS_H:-"4 8 16 32"}
NELEM_P=${NELEM_P:-8}
NPTS_P=${NPTS_P:-"4 6 8 10 12 14 16"}
RANKS=${RANKS:-32}
TOL=${TOL:-1e-10}
MAX_ITERS=${MAX_ITERS:-2000}

for pc in $PRECONDS; do
  if [[ "$pc" != "none" && "$pc" != "jacobi" && "$pc" != "schwarz" ]]; then
    echo "error: unknown preconditioner '$pc' in PRECONDS" >&2
    exit 1
  fi
done

has_part() { [[ " $PARTS " == *" $1 "* ]]; }

# one run per preconditioner and repetition
run_case() {
  local study=$1 n=$2 e=$3
  for pc in $PRECONDS; do
    for rep in $(seq 1 "$REPS"); do
      PRECOND=$pc submit_run "$study" \
        "$(printf '%s_npts%02d_nelem%03d_rep%d' "$pc" "$n" "$e" "$rep")" \
        "$RANKS" --nelem "$e" --npts "$n" --tol "$TOL" \
        --max-iters "$MAX_ITERS"
    done
  done
}

if has_part h; then
  for e in $NELEMS_H; do run_case precond_h "$NPTS_H" "$e"; done
fi

if has_part p; then
  for n in $NPTS_P; do run_case precond_p "$n" "$NELEM_P"; done
fi

for part in strong weak; do
  has_part "$part" || continue
  for pc in $PRECONDS; do
    [[ "$pc" == "none" ]] && continue  # the main scaling studies
    # the scaling scripts read their own settings from the environment;
    # don't pass on the h/p part's RANKS, MAX_ITERS and TIME_LIMIT
    env -u RANKS -u MAX_ITERS -u TIME_LIMIT \
      ${TIME_LIMIT_SCALING:+TIME_LIMIT=$TIME_LIMIT_SCALING} \
      EXE="$EXE" RESULTS_DIR="$RESULTS_DIR" SUBMIT="$SUBMIT" \
      DRY_RUN="$DRY_RUN" REPS="$REPS" PRECOND="$pc" \
      STUDY="${part}_scaling_$pc" "$dir/run_${part}_scaling.sh"
  done
done
