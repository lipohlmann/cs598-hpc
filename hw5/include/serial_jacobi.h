#pragma once

#include "jacobi.h"
#include "matrix.h"
#include "vector.h"

/**
 * @brief Solve A x = b with Jacobi iteration on a dense matrix, starting from
 * x = 0. See jacobi.h for the stopping rule.
 *
 * @param A Dense matrix
 * @param b Right-hand side
 * @param opts Tolerance, iteration limit, printing
 * @param stats If not NULL, filled with the iteration count and residuals
 * @return Vector The last iterate. Caller owns it (free_vector()).
 */
Vector SerialJacobi(const Matrix* A, const Vector* b, const JacobiOptions opts,
                    JacobiStats* stats);
