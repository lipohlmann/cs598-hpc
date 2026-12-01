#pragma once

#include <mpi.h>
#include <stddef.h>

#include "vector.h"

/**
 * @brief Create the (dense) Poisson system and solve it using a row-partitioned
 * parallel Jacobi algorithm on MPI_COMM_WORLD. Collective: every rank must call
 * it, between MPI_Init and MPI_Finalize. Only rank 0 prints.
 *
 * @param N N
 * @param L Length of the square domain
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 * @param tol Solver tolerance
 * @param max_iters Max iterations allowed
 * @return Vector of size (N-1)^2, the full solution on every rank. Caller owns
 * the result and must release it with free_vector().
 */
Vector MPIJacobi(const size_t N, const double L, const int boundary_type,
                 const double tol, const int max_iters);
