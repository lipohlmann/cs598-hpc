#pragma once

#include "grid.h"
#include "vector.h"

/**
 * Matrix-free operators on grid vectors (see grid.h), for the Krylov solvers.
 *
 * A is the 5-point finite-difference matrix of -Laplacian with homogeneous
 * Dirichlet conditions: 4/h^2 on the diagonal, -1/h^2 for each neighbor. It is
 * symmetric positive definite, with D = diag(A) = (4/h^2) I.
 *
 * Every operator has the signature of ApplyFn: y = Op(x), with y overwritten
 * on owned points, and ctx pointing to whatever the operator needs (for the
 * ones here, the Grid). A solver only ever sees the ApplyFn, so swapping the
 * preconditioner (e.g. adding the coarse-grid correction) does not touch it.
 * x is not const because an operator may first refresh x's ghost lines.
 */
typedef void (*ApplyFn)(Vector* y, Vector* x, void* ctx);

/** Flops per owned point, for GFLOPS counts. */
enum {
  kApplyAFlops = 6,      // ApplyStencil / ApplyA: 1 mult, 4 sub, 1 mult
  kApplyJacobiFlops = 1  // ApplyJacobi: 1 mult
};

/**
 * @brief Av = A_grid v on owned points: (4 v_ij - v_i-1,j - v_i+1,j - v_i,j-1 -
 * v_i,j+1) / h^2, reading v's ghost lines as they are. No communication.
 *
 * With zeros in v's domain-edge ghosts and v's interior ghosts exchanged,
 * this is the product A v. With Dirichlet data in the domain-edge ghosts it
 * is the grid function of the assignment, which CreateBoundaryRHS uses.
 */
void ApplyStencil(const Grid* grid, const Vector* v, Vector* Av);

/**
 * @brief Av = A v: ExchangeGhosts(v), then ApplyStencil. Collective (nearest
 * neighbors only). v's domain-edge ghosts must be 0, which they are for any
 * vector from CreateGridVector that is only ever written on owned points.
 *
 * @param Av Result (owned points overwritten, ghosts untouched)
 * @param v Input (its interior ghost lines are refreshed)
 * @param ctx Grid*
 */
void ApplyA(Vector* Av, Vector* v, void* ctx);

/**
 * @brief Jacobi preconditioner z = D^{-1} r = (h^2/4) r on owned points. Not
 * collective.
 *
 * @param z Result (owned points overwritten, ghosts untouched)
 * @param r Input
 * @param ctx Grid*
 */
void ApplyJacobi(Vector* z, Vector* r, void* ctx);

/**
 * @brief Right-hand side of the homogeneous problem A u0 = b, b = -A_grid u_b,
 * where u_b is zero at the unknowns and the exact solution (EvaluateBoundary)
 * at the boundary points (assignment, eq. (6)). Only unknowns next to the
 * boundary get nonzero entries. Not collective.
 *
 * The full solution is u0 + u_b. Since u_b is zero at every unknown, the
 * unknowns of the full solution are just those of u0 (fill the domain-edge
 * ghosts with FillBoundary if the boundary values are wanted too).
 *
 * @param grid Grid
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 * @return Grid vector b, ghosts zero. Caller releases it with free_vector().
 */
Vector CreateBoundaryRHS(const Grid* grid, const int boundary_type);
