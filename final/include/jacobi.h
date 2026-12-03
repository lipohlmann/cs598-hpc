#pragma once

#include "operator.h"
#include "vector.h"

/**
 * @brief Jacobi (diagonal) preconditioner, M = diag(A).
 *
 * The diagonal of the assembled operator is built matrix-free: the diagonal of
 * each element's tensor-product operator (stiffness + convection + mass) is
 * computed from the 1D matrices and summed at shared nodes with the
 * gather-scatter, exactly as apply_A sums the element contributions.
 */
typedef struct {
  Vector inv_diag;  // 1 / diag(A), stored like any other field; 0 on
                    // Dirichlet nodes so the result stays masked
} JacobiPrecond;

/**
 * @brief Build the Jacobi preconditioner for the operator. Collective (one
 * gather-scatter).
 *
 * @param op Fully set-up operator
 * @return JacobiPrecond Release with free_jacobi()
 */
JacobiPrecond create_jacobi(const Operator* op);

/**
 * @brief Apply z = diag(A)^{-1} r. Purely local, no communication. Matches
 * PrecondFn.
 *
 * @param z Result vector (overwritten)
 * @param r Input vector
 * @param ctx Pointer to a JacobiPrecond
 */
void apply_jacobi(Vector* z, const Vector* r, void* ctx);

/**
 * @brief Free the preconditioner's memory.
 */
void free_jacobi(JacobiPrecond* pc);
