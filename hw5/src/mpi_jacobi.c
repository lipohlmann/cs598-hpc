#include "mpi_jacobi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "grid.h"
#include "matrix.h"
#include "poisson.h"

static void FillStats(JacobiStats* stats, const int iterations,
                      const int converged, const double initial_residual,
                      const double residual_norm) {
  if (stats == NULL) return;
  *stats = (JacobiStats){0};
  stats->iterations = iterations;
  stats->converged = converged;
  stats->initial_residual = initial_residual;
  stats->residual_norm = residual_norm;
}

Vector MPIJacobi(const size_t N, const double L, const int boundary_type,
                 const JacobiOptions opts, JacobiStats* stats) {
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

  double initial_residual = 0.0;
  double residual_norm = 0.0;
  int converged = 0;
  int k = 0;
  while (k < opts.max_iters && !converged) {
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
    residual_norm = sqrt(global_residual_sqrd);
    if (k == 1) initial_residual = residual_norm;  // ||r_0|| = ||b||

    // every rank needs all of x for the next iteration
    MPI_Allgatherv(xkp1.data, counts[this_rank], MPI_DOUBLE, xk.data, counts,
                   displs, MPI_DOUBLE, MPI_COMM_WORLD);

    if (opts.verbose && this_rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // all ranks have the same residual_norm, so they all stop together
    converged = JacobiConverged(opts, initial_residual, residual_norm);
  }

  if (!converged && opts.tol > 0.0 && this_rank == 0)
    printf("WARNING: MPIJacobi did not converge!\n");
  FillStats(stats, k, converged, initial_residual, residual_norm);

  free_matrix(&poisson_matrix);
  free_vector(&boundary_vector);
  free_vector(&xkp1);
  free(counts);
  free(displs);
  return xk;
}

Vector MPIJacobiMatrixFree(const size_t N, const double L,
                           const int boundary_type, const JacobiOptions opts,
                           JacobiStats* stats) {
  // The decomposition, storage layout, boundary values and ghost exchange live
  // in grid.h/c; see the comments there.
  Grid grid = CreateGrid(N, L, MPI_COMM_WORLD);

  // u and u_new hold the owned points plus one ghost line per side.
  // create_vector zeroes them (initial guess 0). The domain-edge ghosts hold
  // the boundary values: fill both u and u_new, because they get swapped. The
  // values never change, so once, before the loop, is enough. The other
  // ghosts are filled by the exchange.
  Vector u = CreateGridVector(&grid);
  Vector u_new = CreateGridVector(&grid);
  FillBoundary(&grid, &u, boundary_type);
  FillBoundary(&grid, &u_new, boundary_type);

  // There is no stencil to build: the update below is the same on every rank
  // and at every point, and replaces the rows of A (4/h^2 on the diagonal,
  // -1/h^2 for neighbors).
  const size_t stride = grid.stride;
  const double diag = 4.0 / (grid.h * grid.h);  // diagonal of A, for residual
  double initial_residual = 0.0;
  double residual_norm = 0.0;
  int converged = 0;
  int k = 0;

  ResetGridTimers(&grid);
  MPI_Barrier(grid.comm);  // start the clock together
  const double t_start = MPI_Wtime();

  while (k < opts.max_iters && !converged) {
    k++;

    // a. Exchange ghosts of u with the four neighbors.
    ExchangeGhosts(&grid, &u);

    // b. Update every owned point with the average of its four neighbors.
    //    The residual b - A u at that point needs no extra stencil:
    //    r = 4/h^2 * (u_new - u), the same as in the dense solvers.
    double local_residual_sqrd = 0.0;
    for (size_t i = 1; i <= grid.mx; i++) {
      for (size_t j = 1; j <= grid.my; j++) {
        const size_t c = GridIndex(&grid, i, j);
        u_new.data[c] = 0.25 * (u.data[c - stride] + u.data[c + stride] +
                                u.data[c - 1] + u.data[c + 1]);
        const double residual = diag * (u_new.data[c] - u.data[c]);
        local_residual_sqrd += residual * residual;
      }
    }

    // c. Add up every rank's sum, so all ranks know the global residual.
    residual_norm = sqrt(GridSum(&grid, local_residual_sqrd));
    if (k == 1) initial_residual = residual_norm;  // ||r_0|| = ||b||
    if (opts.verbose && grid.rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // d. Swap the structs (not the data), so u always holds the newest
    //    iterate. All ranks have the same residual_norm and stop together.
    Vector temp = u;
    u = u_new;
    u_new = temp;
    converged = JacobiConverged(opts, initial_residual, residual_norm);
  }
  const double t_solve = MPI_Wtime() - t_start;

  if (!converged && opts.tol > 0.0 && grid.rank == 0)
    printf("WARNING: MPIJacobiMatrixFree did not converge!\n");

  if (stats != NULL) {
    FillStats(stats, k, converged, initial_residual, residual_norm);
    const double local_times[3] = {t_solve, grid.timers.exchange,
                                   grid.timers.allreduce};
    double max_times[3];
    MPI_Allreduce(local_times, max_times, 3, MPI_DOUBLE, MPI_MAX, grid.comm);
    stats->t_solve = max_times[0];
    stats->t_exchange = max_times[1];
    stats->t_allreduce = max_times[2];
  }

  // The full solution, for comparison with the other solvers (outside the
  // timed loop).
  Vector solution = {0};
  if (opts.gather) solution = GatherGrid(&grid, &u);

  free_vector(&u);
  free_vector(&u_new);
  FreeGrid(&grid);
  return solution;
}
