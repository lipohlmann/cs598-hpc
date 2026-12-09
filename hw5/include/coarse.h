#pragma once

#include <stddef.h>

#include "grid.h"
#include "vector.h"

/**
 * Two-level preconditioner (Q4): Jacobi plus a coarse-grid correction,
 *
 *      z = M^{-1} r = D^{-1} r + J Ac^{-1} J^T r,      Ac = J^T A J.
 *
 * Coarse space: the uniform grid with Nc intervals per direction (spacing
 * H = L / Nc, N % Nc == 0, so every coarse node is a fine grid point), with
 * nc = (Nc-1)^2 interior coarse unknowns ordered like the fine ones,
 * K = (I-1) (Nc-1) + (J-1). J is bilinear interpolation: column K of J is the
 * piecewise-bilinear "hat" phi_K = hat_I(x) hat_J(y) sampled at the fine
 * unknowns, so J = J1 (x) J1 with J1 the 1D linear interpolation.
 *
 * Ac without forming J: A = (T (x) I + I (x) T) / h^2, T = tridiag(-1, 2, -1),
 * so
 *      Ac = (K1 (x) M1 + M1 (x) K1) / h^2,   K1 = J1^T T J1,  M1 = J1^T J1,
 * and K1, M1 are tridiagonal (Nc-1) x (Nc-1): hats two apart never touch
 * through T because N % Nc == 0. Ac is then a 9-point stencil, banded with
 * half-bandwidth Nc, SPD, and factored once by a banded Cholesky.
 *
 * Every rank holds the whole coarse problem. Each application:
 *   1. restrict: this rank's part of J^T r (owned points only)
 *   2. MPI_Allreduce (sum) of the nc coarse values   <- the extra collective
 *   3. solve Ac e = J^T r, the same on every rank (redundantly)
 *   4. prolong: z = D^{-1} r + J e on owned points (no communication)
 * M is SPD (sum of two SPD/SPSD terms with D^{-1} SPD), so CG applies.
 */
typedef struct {
  Grid* grid;  // fine grid (not owned)
  size_t Nc;   // coarse intervals per direction
  size_t nc;   // coarse unknowns, (Nc-1)^2
  size_t bw;   // half-bandwidth of Ac, Nc (from (I,J) to (I+1,J+1))

  double* ac;    // Ac in band storage: ac[k * (bw+1) + d] = Ac(k, k-d)
  double* chol;  // its Cholesky factor L, same storage: L(k, k-d)

  // Bilinear weights of the owned fine points, per local index (1..mx, 1..my;
  // entry 0 unused). Coarse indices are padded, 0..Nc, where 0 and Nc are the
  // (zero) boundary nodes: fine point i lies between coarse nodes ix0[i] and
  // ix0[i] + 1 with weights wx0[i] and wx1[i] = 1 - wx0[i].
  size_t *ix0, *jy0;
  double *wx0, *wx1, *wy0, *wy1;

  double* padded;  // (Nc+1)^2 coarse work array (padded coarse indices)
  double* line;    // Nc+1 work line for the direction-by-direction J, J^T
  double* packed;  // nc coarse values, the allreduce/solve buffer

  double t_coarse;     // seconds in steps 1-4 (excluding D^{-1} r)
  double t_allreduce;  // seconds in step 2 (included in t_coarse)
  double t_setup;      // seconds in CreateCoarseCorrection
} CoarseCorrection;

/**
 * Flops per FINE owned point per application, besides the coarse solve:
 * D^{-1} r (1), restriction in y (4), prolongation in y with the add (4).
 * J and J^T are applied one direction at a time (J = J1 (x) J1); the other
 * direction costs O(Nc) per fine ROW, which is not counted.
 */
enum { kCoarseFinePointFlops = 9 };

/**
 * @brief Build J's weights, Ac and its Cholesky factor. Not collective
 * (everything is computed redundantly). Aborts if Nc < 2, Nc > N or
 * N % Nc != 0, or if Ac is not positive definite. Release with
 * FreeCoarseCorrection().
 *
 * @param grid Fine grid; must outlive the returned object
 * @param Nc Coarse intervals per direction
 */
CoarseCorrection CreateCoarseCorrection(Grid* grid, const size_t Nc);

/**
 * @brief Free the arrays of a CoarseCorrection (not the grid).
 */
void FreeCoarseCorrection(CoarseCorrection* cc);

/** Reset t_coarse and t_allreduce (not t_setup). */
void ResetCoarseTimers(CoarseCorrection* cc);

/**
 * @brief The preconditioner, as an ApplyFn (operator.h):
 * z = D^{-1} r + J Ac^{-1} J^T r on owned points. Collective (one
 * MPI_Allreduce of nc doubles).
 *
 * @param z Result (owned points overwritten, ghosts untouched)
 * @param r Input
 * @param ctx CoarseCorrection*
 */
void ApplyCoarseCorrection(Vector* z, Vector* r, void* ctx);

/**
 * @brief Flops of one coarse solve, 2 triangular band solves. Done by every
 * rank, but counted once when reporting GFLOPS.
 */
double CoarseSolveFlops(const CoarseCorrection* cc);

// ---------------------------------------------------------------------------
// The steps of ApplyCoarseCorrection, exposed for testing
// ---------------------------------------------------------------------------

/**
 * @brief rc = J^T r (all nc entries, on every rank). Collective.
 */
void CoarseRestrict(CoarseCorrection* cc, const Vector* r, double* rc);

/**
 * @brief z += J ec on owned points. Not collective.
 */
void CoarseProlongAdd(CoarseCorrection* cc, const double* ec, Vector* z);

/**
 * @brief Overwrite v (nc entries) with Ac^{-1} v. Not collective.
 */
void CoarseSolve(const CoarseCorrection* cc, double* v);

/**
 * @brief Entry Ac(k, l), 0 <= k, l < nc (0 outside the band).
 */
double CoarseMatrixEntry(const CoarseCorrection* cc, const size_t k,
                         const size_t l);
