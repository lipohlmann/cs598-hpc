#pragma once

#include <stddef.h>

#include "grid.h"
#include "jacobi.h"
#include "operator.h"
#include "vector.h"

/**
 * Preconditioned conjugate gradient on grid vectors (Q3, Q4).
 *
 * Options and stats are the JacobiOptions / JacobiStats of jacobi.h, with the
 * same stopping rule: start from x_0 = 0, stop at the first k with
 * ||r_k|| <= tol ||r_0|| = tol ||b||, k counting applications of A.
 *
 * Fixed-iteration runs (tol <= 0, for timing): once CG has converged, its
 * recursively updated residual keeps shrinking, into denormal numbers (which
 * are very slow) and eventually to 0 (then beta = 0/0). To keep every
 * iteration the same work on normal numbers, PCG then RESTARTS from x = 0
 * whenever ||r|| < kPCGRestartTol ||r_0||, i.e. it solves the same problem
 * again. The iterate returned in that mode is therefore meaningless; only the
 * timings are.
 */

/** Relative residual that triggers a restart in fixed-iteration mode. */
#define kPCGRestartTol 1e-12

typedef enum {
  kPrecondNone,    // M = I: plain CG
  kPrecondJacobi,  // M^{-1} = D^{-1} (ApplyJacobi)
  kPrecondCoarse,  // M^{-1} = D^{-1} + J Ac^{-1} J^T (coarse.h)
} Preconditioner;

typedef struct {
  Preconditioner type;
  size_t coarse_N;  // kPrecondCoarse only: coarse intervals per direction Nc
                    // (N % Nc == 0)
} PrecondOptions;

/**
 * Flops per owned point per iteration, excluding the preconditioner:
 * ApplyA (6), p.Ap (2), x += alpha p (3), r -= alpha Ap (3), r.r and r.z
 * (2 + 2), p = z + beta p (3). Add the preconditioner's own count.
 */
enum { kPCGFlops = kApplyAFlops + 2 + 3 + 3 + 4 + 3 };

/**
 * @brief Solve A x = b with preconditioned CG, starting from x = 0.
 * Collective over grid->comm. The solver only sees A and M^{-1} through the
 * ApplyFn interface (operator.h).
 *
 * Two MPI_Allreduce per iteration: p.Ap, and r.r together with r.z.
 *
 * @param grid Decomposition; its timers accumulate the exchange and allreduce
 * time (they are NOT reset here)
 * @param apply_A y = A x, with A_ctx
 * @param apply_M z = M^{-1} r, with M_ctx; NULL for no preconditioner
 * @param b Right-hand side (grid vector, ghosts zero)
 * @param x Solution (grid vector), overwritten; owned points only
 * @param opts Tolerance, iteration limit, printing (gather is ignored)
 * @param stats If not NULL, filled with the iteration count and residuals
 * (timings are left at 0: see MPIPCG)
 */
void PCG(Grid* grid, ApplyFn apply_A, void* A_ctx, ApplyFn apply_M,
         void* M_ctx, const Vector* b, Vector* x, const JacobiOptions opts,
         JacobiStats* stats);

/**
 * @brief Solve the same Poisson problem as MPIJacobiMatrixFree with PCG:
 * A u0 = b with b = -A_grid u_b (CreateBoundaryRHS), 2D block decomposition
 * on MPI_COMM_WORLD. Collective.
 *
 * @param N N
 * @param L Length of the square domain
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 * @param precond Preconditioner
 * @param opts Tolerance, iteration limit, printing, and whether to gather
 * @param stats If not NULL, filled with the iteration count, residuals and
 * timings of the iteration loop (each the max over ranks, as in
 * MPIJacobiMatrixFree)
 * @return Vector of size (N-1)^2, the unknowns of u0 + u_b on every rank,
 * ordered as in MPIJacobi, or an empty Vector if opts.gather is 0. Caller owns
 * the result and must release it with free_vector().
 */
Vector MPIPCG(const size_t N, const double L, const int boundary_type,
              const PrecondOptions precond, const JacobiOptions opts,
              JacobiStats* stats);

/**
 * @brief Useful flops of one MPIPCG iteration on the whole N x N problem,
 * for GFLOPS: the per-point work times (N-1)^2, plus, with the coarse-grid
 * correction, ONE coarse solve (every rank repeats it, but that repetition
 * is overhead, not useful work).
 */
double PCGFlopsPerIteration(const size_t N, const PrecondOptions precond);
