#pragma once

#include "matrix.h"
#include "mesh.h"
#include "operator.h"
#include "vector.h"

/**
 * @brief One-level overlapping Schwarz preconditioner: one subdomain per
 * element, minimal overlap, weighted restricted additive combination, exact
 * subdomain solves by fast diagonalization.
 *
 * The block of element e is the principal submatrix of the assembled operator
 * on the element's nodes, without convection: A_e = R_e A_sym R_e^T, where
 * A_sym is the assembled diffusion-reaction operator and R_e picks the
 * element's nodes, excluding Dirichlet nodes. Neighbouring blocks overlap in
 * the shared face, edge and vertex nodes. Unlike the unassembled (Neumann)
 * element matrix, this block carries the full stiffness at shared nodes, so it
 * does not wildly over-amplify element-wise constant modes.
 *
 * Convection is left out because it makes the 1D matrices nonsymmetric (and
 * their eigenvalues possibly complex); with a unit diffusion coefficient it is
 * a small perturbation on any reasonable mesh.
 *
 * Tensor structure: on the structured mesh the block is exactly
 * \f$A_e = \tilde M_z\otimes\tilde M_y\otimes\tilde K_x +
 * \tilde M_z\otimes\tilde K_y\otimes\tilde M_x +
 * \tilde K_z\otimes\tilde M_y\otimes\tilde M_x +
 * \tilde M_z\otimes\tilde M_y\otimes\tilde M_x\f$,
 * where each 1D matrix is the element matrix plus the neighbouring element's
 * corner entry at each endpoint shared with a neighbour, restricted to the
 * non-Dirichlet nodes. Each direction has four variants, depending on which
 * ends of the element lie on the Dirichlet boundary.
 *
 * Fast diagonalization: per direction and variant, solve the generalized
 * eigenproblem K~ S = M~ S Lambda with S^T M~ S = I. Then
 * \f$A_e^{-1} = (S_z\otimes S_y\otimes S_x)\,D^{-1}\,
 * (S_z\otimes S_y\otimes S_x)^T\f$ with D = Lambda_x (+) Lambda_y (+)
 * Lambda_z + I diagonal, so one block solve costs 6 n^4 multiply-adds, about
 * twice one element apply in apply_A. S is stored n x n with zero rows at
 * Dirichlet nodes (and zero columns for the modes that drop out), so all
 * variants share one code path.
 *
 * Application: z = mask * W * sum_e R_e^T A_e^{-1} R_e r, where the sum is the
 * gather-scatter and W = 1 / multiplicity averages the overlapping block
 * solutions at shared nodes. W is a partition of unity, which makes this the
 * weighted restricted additive Schwarz (WRAS) variant of Cai & Sarkis; without
 * W it would be classical additive Schwarz (which converged more slowly
 * here). W makes the preconditioner nonsymmetric: fine for GMRES, not for CG.
 * There is no coarse space, so iteration counts grow with the element count.
 */

/** Which ends of an element are on the Dirichlet boundary, per direction. */
enum {
  SCHWARZ_INTERIOR = 0,  // neighbours on both sides
  SCHWARZ_LOW = 1,       // low end on the boundary
  SCHWARZ_HIGH = 2,      // high end on the boundary
  SCHWARZ_BOTH = 3,      // both ends (a single element in this direction)
  SCHWARZ_N_VARIANTS = 4,
  SCHWARZ_N_COMBOS = 64  // SCHWARZ_N_VARIANTS^3, one per (vx, vy, vz)
};

typedef struct {
  const Operator* op;  // borrowed: gather-scatter, mask, inv_mult, sizes
  size_t n;            // GLL points per direction

  // 1D eigenvector matrices and their transposes (dense, n x n), indexed by
  // [direction][variant]
  Matrix S[3][SCHWARZ_N_VARIANTS];
  Matrix ST[3][SCHWARZ_N_VARIANTS];
  // 1 / (lambda_x[i] + lambda_y[j] + lambda_z[k] + 1), n^3 values for each
  // combination vx + 4 vy + 16 vz of variants
  Vector inv_D[SCHWARZ_N_COMBOS];

  unsigned char* variant;  // per local element: variant combination index
  Vector work1, work2;     // n^3 scratch for the tensor sweeps
} SchwarzPrecond;

/**
 * @brief Build the preconditioner. Purely local (each rank solves the same
 * small 1D eigenproblems), no communication.
 *
 * @param op Fully set-up operator; must outlive the preconditioner
 * @param mesh Mesh (only the structured-grid description is used)
 * @return SchwarzPrecond Release with free_schwarz()
 */
SchwarzPrecond create_schwarz(const Operator* op, const Mesh* mesh);

/**
 * @brief Apply z = M^{-1} r. Collective (one gather-scatter). Matches
 * PrecondFn.
 *
 * @param z Result vector (overwritten)
 * @param r Input vector
 * @param ctx Pointer to a SchwarzPrecond
 */
void apply_schwarz(Vector* z, const Vector* r, void* ctx);

/**
 * @brief Solve A_e u = f for one block by fast diagonalization. Entries of u
 * at Dirichlet nodes are set to zero and f is ignored there.
 *
 * @param pc Preconditioner
 * @param combo Variant combination index (vx + 4 vy + 16 vz)
 * @param f Element right-hand side, n^3 values (x fastest)
 * @param u Element solution, n^3 values (overwritten; must not alias f)
 */
void schwarz_local_solve(SchwarzPrecond* pc, const size_t combo,
                              const double* f, double* u);

/**
 * @brief Free the preconditioner's memory (not the operator).
 */
void free_schwarz(SchwarzPrecond* pc);
