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

Vector MPIJacobiMatrixFree(const size_t N, const double L,
                           const int boundary_type, const double tol,
                           const int max_iters) {
  // Notation: h = L / N, M = N - 1 unknowns per direction. Grid point (i, j)
  // with 0 <= i, j <= N sits at x = h * i, y = h * j; it is an unknown when
  // 1 <= i, j <= M and a boundary point otherwise. i <-> x and j <-> y, as in
  // poisson.h.

  // TODO: remove these once the parameters are used
  (void)L;
  (void)boundary_type;
  (void)tol;
  (void)max_iters;

  // ---------------------------------------------------------------------------
  // STEP 1: arrange the ranks in a 2D grid
  // ---------------------------------------------------------------------------
  //  - MPI_Dims_create(world_size, 2, dims): picks dims[0] x dims[1]. Set
  //    dims = {0, 0} first; nonzero entries are treated as fixed by you.
  //  - MPI_Cart_create with periods = {0, 0} (the domain does not wrap around)
  //    gives a new communicator, "cart". Use cart from here on.
  //  - MPI_Comm_rank(cart, ...) gives this rank, then MPI_Cart_coords gives its
  //    position (px, py) in the grid. px <-> x direction, py <-> y direction.

  // ---------------------------------------------------------------------------
  // STEP 2: Q: "How do I know which rank to get ghost values from?"
  // ---------------------------------------------------------------------------
  // A: It follows from your position (px, py) alone. Your neighbors are the
  //    ranks at (px-1, py), (px+1, py), (px, py-1) and (px, py+1), and they
  //    never change, so find them once. Example, P = 6 with dims = {3, 2}:
  //
  //               py=0  py=1
  //        px=0    0     1       rank 3 is at (1, 1), so
  //        px=1    2     3         lo_x = 1, hi_x = 5
  //        px=2    4     5         lo_y = 2, hi_y = MPI_PROC_NULL (nobody)
  //
  //  - MPI_Cart_shift(cart, 0, 1, &lo_x, &hi_x): neighbors in x
  //  - MPI_Cart_shift(cart, 1, 1, &lo_y, &hi_y): neighbors in y
  //  - A missing neighbor comes back as MPI_PROC_NULL. That is also your test
  //    for "this side of my block is on the edge of the domain" (STEP 5).
  //  - What it does for you: rank = px * dims[1] + py, so the x neighbors are
  //    rank -+ dims[1] and the y neighbors are rank -+ 1, when they exist.
  //  - Blocks of neighboring ranks line up because every rank uses the same
  //    splitting rule (STEP 3): all ranks with equal px own the same x range.

  // ---------------------------------------------------------------------------
  // STEP 3: which unknowns do I own?
  // ---------------------------------------------------------------------------
  // Split the M unknowns in x over dims[0] ranks, and the M in y over dims[1].
  // Same remainder rule as counts/displs in MPIJacobi, once per direction:
  //
  //    mx = M / dims[0] + (px < M % dims[0] ? 1 : 0)        points I own in x
  //    is = px * (M / dims[0]) + min(px, M % dims[0])       points before mine
  //
  // and likewise my, js using dims[1] and py.
  //
  //  - Local owned indices: i = 1..mx, j = 1..my (0 and mx+1/my+1 are ghosts).
  //  - LOCAL (i, j) IS GLOBAL GRID POINT (is + i, js + j). Therefore
  //    x = h * (is + i) and y = h * (js + j). Never use h * i.
  //  - Mind the types: M is size_t, px and dims are int.
  //  - Check dims[0] <= M and dims[1] <= M; otherwise some rank owns nothing.

  // ---------------------------------------------------------------------------
  // STEP 4: storage
  // ---------------------------------------------------------------------------
  // Two vectors, u and u_new, of size (mx + 2) * (my + 2): owned points plus
  // one ghost line per side. create_vector zeroes them, which is the
  // initial guess the other solvers use. Index with FlatIndex(my + 2, i, j)
  // from poisson.h.
  //
  //                  j=0    1..my   my+1
  //        i=0              G G G
  //        i=1..mx    G     o o o    G       o = owned: I update these
  //                   G     o o o    G       G = ghost: I only read these
  //        i=mx+1           G G G
  //
  // The corners are allocated but never read: the stencil has no diagonals.

  // ---------------------------------------------------------------------------
  // STEP 5: Q: "How should each processor make its own stencil and boundary
  //             values?"
  // ---------------------------------------------------------------------------
  // A (stencil): There is nothing to make. The stencil is the formula in
  //    STEP 7b, and it is identical on every rank and at every point. It
  //    replaces the rows of A (4/h^2 on the diagonal, -1/h^2 for neighbors).
  //
  // A (boundary): Boundary values live in ghost points, so each rank fills only
  //    the ghost lines that lie on the edge of the domain, i.e. the sides whose
  //    neighbor is MPI_PROC_NULL. They replace b from CreateBoundaryVector.
  //    Evaluate EvaluateBoundary(x, y, boundary_type) at global coordinates:
  //
  //      if this is      fill ghosts            at x            at y
  //      MPI_PROC_NULL
  //      -------------   --------------------   -------------   -------------
  //      lo_x            (0,    j), j = 1..my   0               h * (js + j)
  //      hi_x            (mx+1, j), j = 1..my   L               h * (js + j)
  //      lo_y            (i,    0), i = 1..mx   h * (is + i)    0
  //      hi_y            (i, my+1), i = 1..mx   h * (is + i)    L
  //
  //  - A rank in the middle of the process grid fills nothing here. With P = 1,
  //    the only rank fills all four sides.
  //  - Fill BOTH u and u_new, because they get swapped. The values never
  //    change, so doing this once, before the loop, is enough.
  //  - Ghosts on the other sides need no setup: the exchange fills them.

  // ---------------------------------------------------------------------------
  // STEP 6: a datatype for the y-direction ghost lines
  // ---------------------------------------------------------------------------
  // Points with fixed i are next to each other in memory: send my MPI_DOUBLEs.
  // Points with fixed j are my + 2 doubles apart, so describe them with
  // MPI_Type_vector(count = mx, blocklength = 1, stride = my + 2, MPI_DOUBLE,
  // ...) followed by MPI_Type_commit. Then send/receive 1 of that type.

  // ---------------------------------------------------------------------------
  // STEP 7: the Jacobi loop (while k <= max_iters, like the other solvers)
  // ---------------------------------------------------------------------------
  // 7a. Exchange ghosts of u: four MPI_Sendrecv calls on cart. Each row below
  //     is one call; (i, j) is the first point of the line. One tag per row.
  //
  //       send line      to        receive into     from      line type
  //       -----------    ------    -------------    ------    ---------------
  //       (1,  1)        lo_x      (mx+1, 1)        hi_x      my MPI_DOUBLEs
  //       (mx, 1)        hi_x      (0,    1)        lo_x      my MPI_DOUBLEs
  //       (1,  1)        lo_y      (1, my+1)        hi_y      1 column type
  //       (1, my)        hi_y      (1,    0)        lo_y      1 column type
  //
  //     I send OWNED lines and receive into GHOST lines. When the partner is
  //     MPI_PROC_NULL that half does nothing and leaves the buffer alone, so
  //     the boundary values from STEP 5 survive without any if-statements.
  //
  // 7b. Update every owned point (i = 1..mx, j = 1..my):
  //
  //       u_new(i,j) = 1/4 * (u(i-1,j) + u(i+1,j) + u(i,j-1) + u(i,j+1))
  //
  //     Residual at that point, no extra stencil needed (same b - A x as in the
  //     other solvers, since the diagonal of A is 4/h^2):
  //
  //       r = 4/h^2 * (u_new(i,j) - u(i,j))
  //
  //     Sum r^2 over owned points. Reset the sum to 0 every iteration.
  //
  // 7c. MPI_Allreduce the sum (MPI_SUM), take the sqrt, print on rank 0 only.
  //
  // 7d. Swap u and u_new (swap the Vector structs or data pointers; do not copy
  //     the data), and only then test residual_norm < tol. That way u always
  //     holds the newest iterate after the loop, as in MPIJacobi.

  // ---------------------------------------------------------------------------
  // STEP 8: assemble the full solution, for comparison with MPIJacobi
  // ---------------------------------------------------------------------------
  // Create a zeroed vector of size M * M. Copy each owned u(i, j) into entry
  // FlatIndex(M, is + i - 1, js + j - 1) (-1 because unknowns count from 0).
  // Every entry is owned by exactly one rank, so an MPI_Allreduce with MPI_SUM
  // (MPI_IN_PLACE as the send buffer) gives everyone the full solution.
  // This is only for checking: keep it outside of any timing.

  // ---------------------------------------------------------------------------
  // STEP 9: warn on rank 0 if not converged, then clean up
  // ---------------------------------------------------------------------------
  // free_vector(u, u_new), MPI_Type_free(column type), MPI_Comm_free(cart).
  // Return the vector from STEP 8 instead of the placeholder below.

  // ---------------------------------------------------------------------------
  // Suggested order of work
  // ---------------------------------------------------------------------------
  //  1. P = 1, everything except 6 and 7a: every neighbor is MPI_PROC_NULL, so
  //     this is the serial matrix-free code. Iteration count and solution
  //     should match MPIJacobi; the last printed digits may differ (rounding).
  //  2. Add 6 and 7a. Try -np 2 (splits x only), then 4 and 6 (both x and y).
  //  3. Check boundary_flag = 2 as well as 1. With 1 every boundary value is
  //     the same, so it cannot reveal a coordinate mistake in STEP 3 or 5.

  // TODO: placeholder, returns zeros until STEP 8 is written
  return create_vector((N - 1) * (N - 1));
}
