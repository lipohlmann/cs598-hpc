#include "mpi_jacobi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "matrix.h"
#include "poisson.h"

Vector MPIJacobi(const size_t N, const double L, const int boundary_type,
                 const double tol, const int max_iters) {
  // get number of processes
  int world_size;
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  // get the rank of the process
  int this_rank;
  MPI_Comm_rank(MPI_COMM_WORLD, &this_rank);

  // the system is cheap to assemble and deterministic, so every rank builds its
  // own copy rather than receiving it from rank 0
  Matrix poisson_matrix = CreatePoissonMatrix(N, L);
  Vector boundary_vector = CreateBoundaryVector(N, L, boundary_type);
  const size_t n = boundary_vector.size;  // (N-1)^2 unknowns

  // split the n rows as evenly as possible; the first (n % world_size) ranks
  // get one extra row
  int* counts = malloc(world_size * sizeof(int));
  int* displs = malloc(world_size * sizeof(int));
  int offset = 0;
  for (int r = 0; r < world_size; r++) {
    counts[r] = (int)(n / world_size) + ((size_t)r < n % world_size ? 1 : 0);
    displs[r] = offset;
    offset += counts[r];
  }
  const size_t n_local_rows = counts[this_rank];
  const size_t local_offset = displs[this_rank];

  Vector xk = create_vector(n);               // full solution, initialized to 0
  Vector xkp1 = create_vector(n_local_rows);  // only the rows this rank owns

  int k = 0;
  int converged = 0;
  while (k <= max_iters && !converged) {
    k++;
    double local_residual_sqrd = 0.0;
    double global_residual_sqrd = 0.0;

    // Jacobi method
    for (size_t i_local = 0; i_local < n_local_rows; i_local++) {
      const size_t i = local_offset + i_local;  // global row
      double diag = poisson_matrix.data[flat_index(i, i, &poisson_matrix)];
      double bi = boundary_vector.data[i];

      double sum = 0.0;
      for (size_t j = 0; j < i; j++)
        sum +=
            poisson_matrix.data[flat_index(i, j, &poisson_matrix)] * xk.data[j];
      for (size_t j = i + 1; j < n; j++)
        sum +=
            poisson_matrix.data[flat_index(i, j, &poisson_matrix)] * xk.data[j];

      xkp1.data[i_local] = 1.0 / diag * (bi - sum);
      local_residual_sqrd += pow(bi - sum - diag * xk.data[i], 2.0);
    }

    // update global residual
    MPI_Allreduce(&local_residual_sqrd, &global_residual_sqrd, 1, MPI_DOUBLE,
                  MPI_SUM, MPI_COMM_WORLD);
    const double residual_norm = sqrt(global_residual_sqrd);

    // every rank needs all of x for the next iteration
    MPI_Allgatherv(xkp1.data, counts[this_rank], MPI_DOUBLE, xk.data, counts,
                   displs, MPI_DOUBLE, MPI_COMM_WORLD);

    if (this_rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // all ranks have the same residual_norm, so they all stop together
    converged = residual_norm < tol;
  }

  if (!converged && this_rank == 0)
    printf("WARNING: MPIJacobi did not converge!\n");

  free_matrix(&poisson_matrix);
  free_vector(&boundary_vector);
  free_vector(&xkp1);
  free(counts);
  free(displs);
  return xk;
}
