#!/usr/bin/env bash
# h-type convergence: fixed domain and order, refine the mesh equally in all
# directions (h = L / NELEM halves at every step). The error is measured at
# the GLL nodes, where the solution superconverges: the expected rate for
# polynomial degree p = npts - 1 is p + 2 (not the p + 1 of the continuous
# L2 norm).
#
# Avoid meshes where every GLL node lies on a zero of the manufactured
# solution: e.g. 2 elements with 3 points puts all x-nodes at multiples of
# 1/4, where sin(4 pi x) = 0, so b = 0, u = 0 and the (nodal) error is
# zero to round-off. That is why the default list starts at 3 elements.
#
# The finest run (largest NELEM, largest NPTS) also writes VTK output to
# $RESULTS_DIR/vtk/finest.pvtu.
#
# GMRES is not restarted, so its cost grows with the square of the iteration
# count; MAX_ITERS caps it. Without a preconditioner the finest meshes may not
# reach TOL within the cap: such runs are reported as not converged (iters =
# -1 in the CSV), which is a result too. Once the discretization error is
# below TOL the error curve flattens at the solver tolerance.
#
#   NELEMS     list of elements per direction   (default: 3 6 12 24 48)
#   NPTS       list of GLL points per element   (default: 3 5)
#   RANKS      MPI ranks                        (default: 32)
#   TOL        GMRES relative tolerance         (default: 1e-10)
#   MAX_ITERS  GMRES iteration cap              (default: 2000)
#   VTK        1 = write VTK for the finest run (default: 1)
# plus the settings in common.sh (PRECOND selects the preconditioner).
# TIME_LIMIT defaults to 01:00:00 here: the finest unpreconditioned runs do
# up to MAX_ITERS iterations.
TIME_LIMIT=${TIME_LIMIT:-01:00:00}
source "$(dirname "$0")/common.sh"

NELEMS=${NELEMS:-"3 6 12 24 48"}
NPTS=${NPTS:-"3 5"}
RANKS=${RANKS:-32}
TOL=${TOL:-1e-10}
MAX_ITERS=${MAX_ITERS:-2000}
VTK=${VTK:-1}

finest_n=$(echo "$NPTS" | tr ' ' '\n' | sort -n | tail -1)
finest_e=$(echo "$NELEMS" | tr ' ' '\n' | sort -n | tail -1)

for n in $NPTS; do
  for e in $NELEMS; do
    extra=()
    if [[ "$VTK" == "1" && "$n" == "$finest_n" && "$e" == "$finest_e" ]]; then
      [[ "$DRY_RUN" != "1" ]] && mkdir -p "$RESULTS_DIR/vtk"
      extra=(--vtk "$RESULTS_DIR/vtk/finest")
    fi
    submit_run h_convergence "$(printf 'npts%02d_nelem%03d' "$n" "$e")" \
      "$RANKS" --nelem "$e" --npts "$n" --tol "$TOL" --max-iters "$MAX_ITERS" \
      "${extra[@]+"${extra[@]}"}"
  done
done
