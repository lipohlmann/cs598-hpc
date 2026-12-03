#pragma once

#include <mpi.h>
#include <stddef.h>

#include "jacobi.h"
#include "vector.h"

/**
 * @brief Create the (dense) Poisson system and solve it using a row-partitioned
 * parallel Jacobi algorithm on MPI_COMM_WORLD, starting from x = 0. Collective:
 * every rank must call it. Only rank 0 prints. See jacobi.h for the stopping
 * rule. Memory grows like N^4, so this is a correctness reference for small N.
 *
 * @param N N
 * @param L Length of the square domain
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 * @param opts Tolerance, iteration limit, printing (gather is ignored)
 * @param stats If not NULL, filled with the iteration count and residuals
 * @return Vector of size (N-1)^2, the full solution on every rank. Caller owns
 * the result and must release it with free_vector().
 */
Vector MPIJacobi(const size_t N, const double L, const int boundary_type,
                 const JacobiOptions opts, JacobiStats* stats);

/**
 * @brief Solve the same problem as MPIJacobi without storing a matrix: 2D block
 * decomposition, 5-point stencil and nearest-neighbor ghost exchange.
 * Collective, like MPIJacobi.
 *
 * @param N N
 * @param L Length of the square domain
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 * @param opts Tolerance, iteration limit, printing, and whether to gather
 * @param stats If not NULL, filled with the iteration count, residuals and
 * timings (on every rank)
 * @return Vector of size (N-1)^2, the full solution on every rank, ordered as
 * in MPIJacobi, or an empty Vector if opts.gather is 0. Caller owns the result
 * and must release it with free_vector().
 */
Vector MPIJacobiMatrixFree(const size_t N, const double L,
                           const int boundary_type, const JacobiOptions opts,
                           JacobiStats* stats);
