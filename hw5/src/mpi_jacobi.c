#include "mpi_jacobi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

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

static inline size_t min_size_t(const size_t a, const size_t b) {
  return (a < b) ? a : b;
}

Vector MPIJacobiMatrixFree(const size_t N, const double L,
                           const int boundary_type, const JacobiOptions opts,
                           JacobiStats* stats) {
  // Notation: h = L / N, M = N - 1 unknowns per direction. Grid point (i, j)
  // with 0 <= i, j <= N sits at x = h * i, y = h * j; it is an unknown when
  // 1 <= i, j <= M and a boundary point otherwise. i <-> x and j <-> y, as in
  // poisson.h.
  //
  // Short names used in the comments below, and their names in the code:
  //    mx, my = my_x, my_y          is, js = before_my_x, before_my_y
  //    lo_x, hi_x, lo_y, hi_y = low_x, high_x, low_y, high_y
  const size_t M = N - 1;
  const double h = L / (double)N;  // M unknowns leave M + 1 = N gaps

  int world_size;
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  // ---------------------------------------------------------------------------
  // STEP 1: arrange the ranks in a 2D grid
  // ---------------------------------------------------------------------------
  // MPI_Dims_create picks dims[0] x dims[1] (entries left at 0 are free to
  // choose). MPI_Cart_create builds a communicator for that grid; periods = 0
  // because the domain does not wrap around. MPI_Cart_coords gives this rank's
  // position (px, py): px <-> x direction, py <-> y direction.
  int dims[2] = {0, 0};
  MPI_Dims_create(world_size, 2, dims);

  const int periods[2] = {0, 0};
  MPI_Comm cart_comm;
  MPI_Cart_create(MPI_COMM_WORLD, 2, dims, periods, 0, &cart_comm);

  int this_rank;
  MPI_Comm_rank(cart_comm, &this_rank);

  int this_coords[2] = {0, 0};
  MPI_Cart_coords(cart_comm, this_rank, 2, this_coords);
  const int px = this_coords[0];
  const int py = this_coords[1];

  // ---------------------------------------------------------------------------
  // STEP 2: who are my neighbors? (where ghost values come from)
  // ---------------------------------------------------------------------------
  // They follow from (px, py) alone: the ranks at (px -+ 1, py) and
  // (px, py -+ 1). They never change, so look them up once. Example, P = 6
  // with dims = {3, 2}:
  //
  //               py=0  py=1
  //        px=0    0     1       rank 3 is at (1, 1), so
  //        px=1    2     3         lo_x = 1, hi_x = 5
  //        px=2    4     5         lo_y = 2, hi_y = MPI_PROC_NULL (nobody)
  //
  // A missing neighbor is MPI_PROC_NULL. That doubles as the test for "this
  // side of my block is on the edge of the domain" (STEP 5). Neighboring blocks
  // line up because every rank uses the same splitting rule (STEP 3).
  int low_x, high_x, low_y, high_y;
  MPI_Cart_shift(cart_comm, 0, 1, &low_x, &high_x);
  MPI_Cart_shift(cart_comm, 1, 1, &low_y, &high_y);

  // ---------------------------------------------------------------------------
  // STEP 3: which unknowns do I own?
  // ---------------------------------------------------------------------------
  // Split the M unknowns per direction as evenly as possible (the first
  // M % dims[d] ranks get one extra), the same rule as counts/displs in
  // MPIJacobi:
  //
  //    mx = M / dims[0] + (px < M % dims[0] ? 1 : 0)        points I own in x
  //    is = px * (M / dims[0]) + min(px, M % dims[0])       points before mine
  //
  // and likewise my, js. Owned local indices are i = 1..mx, j = 1..my, and
  // LOCAL (i, j) IS GLOBAL GRID POINT (is + i, js + j), at
  // x = h * (is + i), y = h * (js + j).
  //
  // With more ranks than unknowns in a direction, some rank would own nothing
  // and its neighbors would read ghosts that are never filled, so stop.
  if ((size_t)dims[0] > M || (size_t)dims[1] > M) {
    if (this_rank == 0)
      fprintf(stderr, "MPIJacobiMatrixFree: %d x %d ranks is too many for N\n",
              dims[0], dims[1]);
    MPI_Abort(MPI_COMM_WORLD, 1);
  }

  const size_t my_x = M / dims[0] + ((size_t)px < M % dims[0] ? 1 : 0);
  const size_t before_my_x = px * (M / dims[0]) + min_size_t(px, M % dims[0]);

  const size_t my_y = M / dims[1] + ((size_t)py < M % dims[1] ? 1 : 0);
  const size_t before_my_y = py * (M / dims[1]) + min_size_t(py, M % dims[1]);

  // ---------------------------------------------------------------------------
  // STEP 4: storage
  // ---------------------------------------------------------------------------
  // u and u_new hold the owned points plus one ghost line per side, row by row:
  // point (i, j) is at index i * stride + j, so (i -+ 1, j) is -+ stride away
  // and (i, j -+ 1) is -+ 1 away. create_vector zeroes them (initial guess 0).
  //
  //                  j=0    1..my   my+1
  //        i=0              G G G
  //        i=1..mx    G     o o o    G       o = owned: I update these
  //                   G     o o o    G       G = ghost: I only read these
  //        i=mx+1           G G G
  //
  // The corners are allocated but never read: the stencil has no diagonals.
  const size_t stride = my_y + 2;  // length of one row in memory
  Vector u = create_vector((my_x + 2) * stride);
  Vector u_new = create_vector((my_x + 2) * stride);

  // ---------------------------------------------------------------------------
  // STEP 5: the stencil and the boundary values
  // ---------------------------------------------------------------------------
  // There is no stencil to build: the update in STEP 7b is the same on every
  // rank and at every point, and replaces the rows of A (4/h^2 on the
  // diagonal, -1/h^2 for neighbors).
  //
  // Boundary values live in ghost points. Each rank fills only the ghost lines
  // on the edge of the domain, i.e. the sides whose neighbor is MPI_PROC_NULL;
  // they replace b from CreateBoundaryVector:
  //
  //      MPI_PROC_NULL   fill ghosts            at x            at y
  //      -------------   --------------------   -------------   -------------
  //      lo_x            (0,    j), j = 1..my   0               h * (js + j)
  //      hi_x            (mx+1, j), j = 1..my   L               h * (js + j)
  //      lo_y            (i,    0), i = 1..mx   h * (is + i)    0
  //      hi_y            (i, my+1), i = 1..mx   h * (is + i)    L
  //
  //  - Separate ifs, not else-ifs: one block can touch several edges (with
  //    P = 1, all four).
  //  - Fill both u and u_new, because they get swapped. The values never
  //    change, so once, before the loop, is enough. The other ghosts are filled
  //    by the exchange.
  //  - Testing tip: boundary_type 1 is the same value everywhere, so it cannot
  //    reveal a wrong coordinate or h, and square blocks (P = 1, 4 with N = 11)
  //    hide a wrong stride. Test with boundary_type 2 and P = 2 or 6 as well.
  if (low_x == MPI_PROC_NULL) {
    for (size_t j = 1; j <= my_y; j++) {
      const double y = h * (double)(before_my_y + j);
      u.data[j] = u_new.data[j] = EvaluateBoundary(0.0, y, boundary_type);
    }
  }
  if (high_x == MPI_PROC_NULL) {
    for (size_t j = 1; j <= my_y; j++) {
      const double y = h * (double)(before_my_y + j);
      const size_t index = (my_x + 1) * stride + j;
      u.data[index] = u_new.data[index] = EvaluateBoundary(L, y, boundary_type);
    }
  }
  if (low_y == MPI_PROC_NULL) {
    for (size_t i = 1; i <= my_x; i++) {
      const double x = h * (double)(before_my_x + i);
      const size_t index = i * stride;
      u.data[index] = u_new.data[index] =
          EvaluateBoundary(x, 0.0, boundary_type);
    }
  }
  if (high_y == MPI_PROC_NULL) {
    for (size_t i = 1; i <= my_x; i++) {
      const double x = h * (double)(before_my_x + i);
      const size_t index = i * stride + my_y + 1;
      u.data[index] = u_new.data[index] = EvaluateBoundary(x, L, boundary_type);
    }
  }

  // ---------------------------------------------------------------------------
  // STEP 6: a datatype for the y-direction ghost lines
  // ---------------------------------------------------------------------------
  // A line of fixed i (a row) is contiguous: my MPI_DOUBLEs. A line of fixed j
  // (a column) has mx points, stride doubles apart, so describe it once with
  // MPI_Type_vector and then send 1 of that type.
  MPI_Datatype column;
  MPI_Type_vector(my_x, 1, stride, MPI_DOUBLE, &column);
  MPI_Type_commit(&column);

  // ---------------------------------------------------------------------------
  // STEP 7: the Jacobi loop
  // ---------------------------------------------------------------------------
  const double diag = 4.0 / (h * h);  // diagonal of A, for the residual
  double initial_residual = 0.0;
  double residual_norm = 0.0;
  int converged = 0;
  int k = 0;

  double t_exchange = 0.0;
  double t_allreduce = 0.0;
  MPI_Barrier(cart_comm);  // start the clock together
  const double t_start = MPI_Wtime();

  while (k < opts.max_iters && !converged) {
    k++;

    // 7a. Exchange ghosts of u. One MPI_Sendrecv is a SHIFT: every rank passes
    //     an owned line one way and receives, into a ghost line, the line
    //     coming from the other way, so "to" and "from" are always opposite
    //     neighbors. (i, j) is the first point of each line:
    //
    //       send line      to        receive into     from      line
    //       -----------    ------    -------------    ------    ------------
    //       (1,  1)        lo_x      (mx+1, 1)        hi_x      my doubles
    //       (mx, 1)        hi_x      (0,    1)        lo_x      my doubles
    //       (1,  1)        lo_y      (1, my+1)        hi_y      1 column
    //       (1, my)        hi_y      (1,    0)        lo_y      1 column
    //
    //       MPI_Sendrecv(sendbuf, count, type, dest,   sendtag,    <- sending
    //                    recvbuf, count, type, source, recvtag,    <- receiving
    //                    comm, status);
    //
    //     With an MPI_PROC_NULL partner that half does nothing and leaves the
    //     buffer alone, so the boundary values from STEP 5 survive with no
    //     if-statements. Pitfalls: send owned points, not ghosts; the count is
    //     a whole line; the source is never this_rank (that receive would wait
    //     forever); send and receive buffers must not overlap.
    double t0 = MPI_Wtime();
    MPI_Sendrecv(&u.data[1 * stride + 1], my_y, MPI_DOUBLE, low_x, 0,
                 &u.data[(my_x + 1) * stride + 1], my_y, MPI_DOUBLE, high_x, 0,
                 cart_comm, MPI_STATUS_IGNORE);
    MPI_Sendrecv(&u.data[my_x * stride + 1], my_y, MPI_DOUBLE, high_x, 1,
                 &u.data[0 * stride + 1], my_y, MPI_DOUBLE, low_x, 1, cart_comm,
                 MPI_STATUS_IGNORE);
    MPI_Sendrecv(&u.data[1 * stride + 1], 1, column, low_y, 2,
                 &u.data[1 * stride + my_y + 1], 1, column, high_y, 2,
                 cart_comm, MPI_STATUS_IGNORE);
    MPI_Sendrecv(&u.data[1 * stride + my_y], 1, column, high_y, 3,
                 &u.data[1 * stride + 0], 1, column, low_y, 3, cart_comm,
                 MPI_STATUS_IGNORE);
    t_exchange += MPI_Wtime() - t0;

    // 7b. Update every owned point with the average of its four neighbors.
    //     The residual b - A u at that point needs no extra stencil:
    //     r = 4/h^2 * (u_new - u), the same as in the dense solvers.
    double local_residual_sqrd = 0.0;
    for (size_t i = 1; i <= my_x; i++) {
      for (size_t j = 1; j <= my_y; j++) {
        const size_t c = i * stride + j;
        u_new.data[c] = 0.25 * (u.data[c - stride] + u.data[c + stride] +
                                u.data[c - 1] + u.data[c + 1]);
        const double residual = diag * (u_new.data[c] - u.data[c]);
        local_residual_sqrd += residual * residual;
      }
    }

    // 7c. Add up every rank's sum, so all ranks know the global residual.
    double global_residual_sqrd = 0.0;
    t0 = MPI_Wtime();
    MPI_Allreduce(&local_residual_sqrd, &global_residual_sqrd, 1, MPI_DOUBLE,
                  MPI_SUM, cart_comm);
    t_allreduce += MPI_Wtime() - t0;
    residual_norm = sqrt(global_residual_sqrd);
    if (k == 1) initial_residual = residual_norm;  // ||r_0|| = ||b||
    if (opts.verbose && this_rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // 7d. Swap the structs (not the data), so u always holds the newest
    //     iterate. All ranks have the same residual_norm and stop together.
    Vector temp = u;
    u = u_new;
    u_new = temp;
    converged = JacobiConverged(opts, initial_residual, residual_norm);
  }
  const double t_solve = MPI_Wtime() - t_start;

  if (!converged && opts.tol > 0.0 && this_rank == 0)
    printf("WARNING: MPIJacobiMatrixFree did not converge!\n");

  if (stats != NULL) {
    FillStats(stats, k, converged, initial_residual, residual_norm);
    const double local_times[3] = {t_solve, t_exchange, t_allreduce};
    double max_times[3];
    MPI_Allreduce(local_times, max_times, 3, MPI_DOUBLE, MPI_MAX, cart_comm);
    stats->t_solve = max_times[0];
    stats->t_exchange = max_times[1];
    stats->t_allreduce = max_times[2];
  }

  // ---------------------------------------------------------------------------
  // STEP 8: assemble the full solution, for comparison with the other solvers
  // ---------------------------------------------------------------------------
  // Each rank copies its points into a zeroed (N-1)^2 vector at unknown index
  // FlatIndex(M, is + i - 1, js + j - 1). Every entry is owned by exactly one
  // rank and is 0 on all the others, so an MPI_Allreduce with MPI_SUM gives
  // everyone the full solution. MPI_IN_PLACE: the input is already in the
  // receive buffer (passing the same buffer twice is not allowed). This is
  // for checking only; it is outside the timed loop.
  Vector solution = {0};
  if (opts.gather) {
    solution = create_vector(M * M);
    for (size_t i = 1; i <= my_x; i++)
      for (size_t j = 1; j <= my_y; j++)
        solution.data[FlatIndex(M, before_my_x + i - 1, before_my_y + j - 1)] =
            u.data[i * stride + j];
    MPI_Allreduce(MPI_IN_PLACE, solution.data, M * M, MPI_DOUBLE, MPI_SUM,
                  cart_comm);
  }

  // ---------------------------------------------------------------------------
  // STEP 9: clean up (datatypes and communicators are freed like memory)
  // ---------------------------------------------------------------------------
  free_vector(&u);
  free_vector(&u_new);
  MPI_Type_free(&column);
  MPI_Comm_free(&cart_comm);
  return solution;
}
