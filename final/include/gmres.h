#pragma once

#include "vector.h"

/**
 * @brief Matrix-free preconditioner application z = M^{-1} r. Must overwrite
 * z, and must not change r. z and r never alias.
 *
 * @param z Result vector (overwritten)
 * @param r Input vector
 * @param ctx Opaque pointer to the preconditioner's own data
 */
typedef void (*PrecondFn)(Vector* z, const Vector* r, void* ctx);

/**
 * @brief Solve A x = b with right-preconditioned GMRES (no restarts).
 *
 * Builds the Krylov space of A M^{-1} and solves the least-squares problem
 * for y in A M^{-1} y = b - A x0, then sets x = x0 + M^{-1} V y. With right
 * preconditioning the GMRES residual is the true residual ||b - A x||, so the
 * stopping test does not depend on the preconditioner.
 *
 * @param x On entry, the initial guess; on exit, the solution
 * @param b Right-hand side (already assembled and masked)
 * @param rel_tol Stop when ||b - A x|| / ||b|| < rel_tol
 * @param max_iters Iteration cap
 * @param ctx Opaque pointer passed through to apply_A and global_dot
 * @param precond Preconditioner, or NULL for none (M = I)
 * @param precond_ctx Opaque pointer passed through to precond
 * @return Number of iterations taken, or -1 if not converged
 */
int gmres(Vector* x, const Vector* b, const double rel_tol, const int max_iters,
          void* ctx, PrecondFn precond, void* precond_ctx);
