#include "pcg.h"

#include <math.h>
#include <stdio.h>

#include "coarse.h"

// dst = src on owned points (ghosts untouched). A plain copy, not
// GridAxpby(1, src, 0, dst): 0 * dst would keep a NaN already in dst.
static void CopyOwned(const Grid* grid, const Vector* src, Vector* dst) {
  for (size_t i = 1; i <= grid->mx; i++)
    for (size_t j = 1; j <= grid->my; j++)
      dst->data[GridIndex(grid, i, j)] = src->data[GridIndex(grid, i, j)];
}

// v = 0 on owned points (ghosts untouched)
static void ZeroOwned(const Grid* grid, Vector* v) {
  for (size_t i = 1; i <= grid->mx; i++)
    for (size_t j = 1; j <= grid->my; j++) v->data[GridIndex(grid, i, j)] = 0.0;
}

void PCG(Grid* grid, ApplyFn apply_A, void* A_ctx, ApplyFn apply_M,
         void* M_ctx, const Vector* b, Vector* x, const JacobiOptions opts,
         JacobiStats* stats) {
  // Work vectors. Each is written on owned points only, so its domain-edge
  // ghosts stay 0, which ApplyA requires of p. Without a preconditioner,
  // z IS r (no copy, and r.z is just r.r).
  Vector r = CreateGridVector(grid);
  Vector p = CreateGridVector(grid);
  Vector Ap = CreateGridVector(grid);
  Vector z_storage = {0};
  Vector* z = &r;
  if (apply_M != NULL) {
    z_storage = CreateGridVector(grid);
    z = &z_storage;
  }

  // x_0 = 0, so r_0 = b, z_0 = M^{-1} r_0, p_0 = z_0
  ZeroOwned(grid, x);
  CopyOwned(grid, b, &r);
  if (apply_M != NULL) apply_M(z, &r, M_ctx);
  double sums[2] = {GridLocalDot(grid, &r, &r), GridLocalDot(grid, &r, z)};
  GridSumArray(grid, sums, 2);
  const double rr_0 = sums[0], rz_0 = sums[1];
  const double initial_residual = sqrt(rr_0);
  CopyOwned(grid, z, &p);

  double rz = rz_0;
  double residual_norm = initial_residual;
  // b = 0 means x = 0 is exact; stop before dividing 0 by 0
  int converged = (opts.tol > 0.0 && initial_residual == 0.0);
  int k = 0;
  int restarts = 0;
  while (k < opts.max_iters && !converged) {
    k++;

    // step along p: alpha = (r.z) / (p.Ap)
    apply_A(&Ap, &p, A_ctx);
    const double pAp = GridDot(grid, &p, &Ap);
    const double alpha = rz / pAp;
    GridAxpby(grid, alpha, &p, 1.0, x);
    GridAxpby(grid, -alpha, &Ap, 1.0, &r);

    // precondition, then ||r|| and r.z in one allreduce
    if (apply_M != NULL) apply_M(z, &r, M_ctx);
    sums[0] = GridLocalDot(grid, &r, &r);
    sums[1] = GridLocalDot(grid, &r, z);
    GridSumArray(grid, sums, 2);
    residual_norm = sqrt(sums[0]);
    const double rz_new = sums[1];
    if (opts.verbose && grid->rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // all ranks have the same sums, so they all decide alike
    converged = JacobiConverged(opts, initial_residual, residual_norm);
    if (converged) break;

    if (opts.tol <= 0.0 && residual_norm < kPCGRestartTol * initial_residual) {
      // fixed-iteration mode: start the same solve over (see pcg.h). r_0, z_0
      // and r_0.z_0 are known, so this needs no communication.
      ZeroOwned(grid, x);
      CopyOwned(grid, b, &r);
      if (apply_M != NULL) apply_M(z, &r, M_ctx);
      CopyOwned(grid, z, &p);
      rz = rz_0;
      restarts++;
      continue;
    }

    // new search direction p = z + beta p, beta = (r.z)_new / (r.z)_old
    const double beta = rz_new / rz;
    rz = rz_new;
    GridAxpby(grid, 1.0, z, beta, &p);
  }

  if (!converged && opts.tol > 0.0 && grid->rank == 0)
    printf("WARNING: PCG did not converge!\n");
  if (opts.verbose && restarts > 0 && grid->rank == 0)
    printf("PCG: %d restarts (fixed-iteration mode)\n", restarts);

  if (stats != NULL) {
    *stats = (JacobiStats){0};
    stats->iterations = k;
    stats->converged = converged;
    stats->initial_residual = initial_residual;
    stats->residual_norm = residual_norm;
  }

  free_vector(&r);
  free_vector(&p);
  free_vector(&Ap);
  if (apply_M != NULL) free_vector(&z_storage);
}

Vector MPIPCG(const size_t N, const double L, const int boundary_type,
              const PrecondOptions precond, const JacobiOptions opts,
              JacobiStats* stats) {
  Grid grid = CreateGrid(N, L, MPI_COMM_WORLD);

  // A u0 = b with b = -A_grid u_b; the unknowns of u0 + u_b are those of u0
  Vector b = CreateBoundaryRHS(&grid, boundary_type);
  Vector u0 = CreateGridVector(&grid);

  // the preconditioner, as an ApplyFn and its context
  ApplyFn apply_M = NULL;
  void* M_ctx = NULL;
  CoarseCorrection cc = {0};
  switch (precond.type) {
    case kPrecondJacobi:
      apply_M = ApplyJacobi;
      M_ctx = &grid;
      break;
    case kPrecondCoarse:
      cc = CreateCoarseCorrection(&grid, precond.coarse_N);
      apply_M = ApplyCoarseCorrection;
      M_ctx = &cc;
      break;
    case kPrecondNone:
    default:
      break;
  }

  JacobiStats local_stats;
  ResetGridTimers(&grid);
  ResetCoarseTimers(&cc);
  MPI_Barrier(grid.comm);  // start the clock together
  const double t_start = MPI_Wtime();
  PCG(&grid, ApplyA, &grid, apply_M, M_ctx, &b, &u0, opts, &local_stats);
  const double t_solve = MPI_Wtime() - t_start;

  if (stats != NULL) {
    *stats = local_stats;
    const double local_times[6] = {t_solve,     grid.timers.exchange,
                                   grid.timers.allreduce, cc.t_coarse,
                                   cc.t_allreduce,        cc.t_setup};
    double max_times[6];
    MPI_Allreduce(local_times, max_times, 6, MPI_DOUBLE, MPI_MAX, grid.comm);
    stats->t_solve = max_times[0];
    stats->t_exchange = max_times[1];
    stats->t_allreduce = max_times[2];
    stats->t_coarse = max_times[3];
    stats->t_coarse_allreduce = max_times[4];
    stats->t_setup = max_times[5];
  }
  if (precond.type == kPrecondCoarse) FreeCoarseCorrection(&cc);

  Vector solution = {0};
  if (opts.gather) solution = GatherGrid(&grid, &u0);

  free_vector(&b);
  free_vector(&u0);
  FreeGrid(&grid);
  return solution;
}

double PCGFlopsPerIteration(const size_t N, const PrecondOptions precond) {
  const double points = (double)(N - 1) * (double)(N - 1);
  switch (precond.type) {
    case kPrecondJacobi:
      return (kPCGFlops + kApplyJacobiFlops) * points;
    case kPrecondCoarse: {
      // CoarseSolveFlops without building the object: 4 nc bw
      const double Nc = (double)precond.coarse_N;
      return (kPCGFlops + kCoarseFinePointFlops) * points +
             4.0 * (Nc - 1.0) * (Nc - 1.0) * Nc;
    }
    case kPrecondNone:
    default:
      return kPCGFlops * points;
  }
}
