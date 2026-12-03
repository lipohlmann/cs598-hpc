#pragma once

/**
 * Options and results shared by SerialJacobi, MPIJacobi and
 * MPIJacobiMatrixFree.
 *
 * Stopping rule: every solver starts from x_0 = 0, so r_0 = b - A x_0 = b and
 * ||r_0|| is simply the residual of the first iteration. A run stops at the
 * first k with ||r_k|| <= tol * ||r_0|| (relative tolerance), or after
 * max_iters iterations. tol <= 0 turns the test off and runs exactly
 * max_iters iterations, which is what timing runs want.
 */
typedef struct {
  double tol;     // relative tolerance, <= 0 for a fixed number of iterations
  int max_iters;  // upper bound on the number of iterations
  int verbose;    // 1: print the residual every iteration (rank 0 only)
  int gather;     // MPIJacobiMatrixFree only. 1: return the full solution on
                  // every rank. 0: skip that (costly at large N) and return an
                  // empty Vector
} JacobiOptions;

typedef struct {
  int iterations;           // iterations performed
  int converged;            // 1 if the tolerance was reached
  double initial_residual;  // ||r_0|| = ||b||
  double residual_norm;     // ||r|| at the last iteration
  // MPIJacobiMatrixFree only (0 otherwise), in seconds, each the max over
  // ranks: the whole iteration loop, the ghost exchanges, and the residual
  // MPI_Allreduce (which also absorbs any load imbalance, since it waits for
  // the slowest rank)
  double t_solve;
  double t_exchange;
  double t_allreduce;
} JacobiStats;

/**
 * @brief Relative-residual stopping test used by all three solvers.
 *
 * @param opts Solver options (only tol is used)
 * @param initial_residual ||r_0||
 * @param residual_norm ||r_k||
 * @return int 1 to stop, 0 to keep iterating
 */
static inline int JacobiConverged(const JacobiOptions opts,
                                  const double initial_residual,
                                  const double residual_norm) {
  return opts.tol > 0.0 && residual_norm <= opts.tol * initial_residual;
}
