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

static inline size_t min_size_t(const size_t a, const size_t b) {
  return (a < b) ? a : b;
}

Vector MPIJacobiMatrixFree(const size_t N, const double L,
                           const int boundary_type, const double tol,
                           const int max_iters) {
  // get number of processes
  int world_size;
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  // Notation: h = L / N, M = N - 1 unknowns per direction. Grid point (i, j)
  // with 0 <= i, j <= N sits at x = h * i, y = h * j; it is an unknown when
  // 1 <= i, j <= M and a boundary point otherwise. i <-> x and j <-> y, as in
  // poisson.h.
  //
  // Short names used in the comments below, and their names in the code:
  //    mx, my = my_x, my_y          is, js = before_my_x, before_my_y
  //    lo_x, hi_x, lo_y, hi_y = low_x, high_x, low_y, high_y

  const size_t M = N - 1;

  // ---------------------------------------------------------------------------
  // STEP 1: arrange the ranks in a 2D grid
  // ---------------------------------------------------------------------------
  //  - MPI_Dims_create(world_size, 2, dims): picks dims[0] x dims[1]. Set
  //    dims = {0, 0} first; nonzero entries are treated as fixed by you.
  //  - MPI_Cart_create with periods = {0, 0} (the domain does not wrap around)
  //    gives a new communicator, "cart". Use cart from here on.
  //  - MPI_Comm_rank(cart, ...) gives this rank, then MPI_Cart_coords gives its
  //    position (px, py) in the grid. px <-> x direction, py <-> y direction.
  int dims[2] = {0, 0};
  MPI_Dims_create(world_size, 2, dims);

  const int periods[2] = {0, 0};  // 0 = false, not periodic in each dimension
  MPI_Comm cart_comm;             // create Cartesian communicator
  MPI_Cart_create(MPI_COMM_WORLD, 2, dims, periods, 0, &cart_comm);

  // get the rank of the process
  int this_rank;
  MPI_Comm_rank(cart_comm, &this_rank);

  int this_coords[2] = {0, 0};
  MPI_Cart_coords(cart_comm, this_rank, 2, this_coords);
  const int px = this_coords[0];
  const int py = this_coords[1];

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
  int low_x, high_x, low_y, high_y;
  MPI_Cart_shift(cart_comm, 0, 1, &low_x, &high_x);
  MPI_Cart_shift(cart_comm, 1, 1, &low_y, &high_y);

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
  //  - The (size_t) casts: M is size_t and px is int. Comparing the two
  //    converts px to unsigned anyway, so the cast just says so (and quiets the
  //    compiler).
  //  - The check: with more ranks than unknowns in a direction, some rank owns
  //    nothing, and its neighbors would read ghosts that were never filled.
  if ((size_t)dims[0] > M || (size_t)dims[1] > M) {
    if (this_rank == 0)
      fprintf(stderr, "MPIJacobiMatrixFree: %d x %d ranks is too many for N\n",
              dims[0], dims[1]);
    MPI_Abort(MPI_COMM_WORLD, 1);
  }

  size_t my_x = M / dims[0] + ((size_t)px < M % dims[0] ? 1 : 0);
  size_t before_my_x = px * (M / dims[0]) + min_size_t(px, M % dims[0]);

  size_t my_y = M / dims[1] + ((size_t)py < M % dims[1] ? 1 : 0);
  size_t before_my_y = py * (M / dims[1]) + min_size_t(py, M % dims[1]);

  // ---------------------------------------------------------------------------
  // STEP 4: storage
  // ---------------------------------------------------------------------------
  // Two vectors, u and u_new, of size (mx + 2) * (my + 2): owned points
  // plus one ghost line per side. create_vector zeroes them, which is the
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
  Vector u =
      create_vector((my_x + 2) * (my_y + 2));  // my values + 2 ghost points
  Vector u_new =
      create_vector((my_x + 2) * (my_y + 2));  // my values + 2 ghost points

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
  //
  // Easy to get wrong here, and what hides each mistake:
  //  - h = L / N, not L / M: M unknowns have M + 1 = N gaps between the two
  //    edges. boundary_type 1 hides this in the solution (the boundary is 1
  //    everywhere), but h also scales the residual, so the iteration count
  //    moves.
  //  - Four separate ifs, not else-ifs. One block can touch several edges, and
  //    an else-if chain stops after the first. P = 1 shows this at once.
  //  - Loops run 1..my, not 0..my-1. Index 0 is a corner, and h * (js + j) is
  //    only the right coordinate if the owned points start at j = 1.
  //  - The stride (first FlatIndex argument) is always my + 2, the length of a
  //    row in memory, no matter which side is filled. Using mx + 2 happens to
  //    work when the block is square (P = 1 or 4 with N = 11); P = 2 shows it.
  const double h = L / (double)N;
  if (low_x == MPI_PROC_NULL) {
    const double x = 0.0;
    for (size_t j = 1; j <= my_y; j++) {
      const double y = h * (double)(before_my_y + j);
      const size_t index = FlatIndex(my_y + 2, 0, j);
      u.data[index] = EvaluateBoundary(x, y, boundary_type);
      u_new.data[index] = EvaluateBoundary(x, y, boundary_type);
    }
  }
  if (high_x == MPI_PROC_NULL) {
    const double x = L;
    for (size_t j = 1; j <= my_y; j++) {
      const double y = h * (double)(before_my_y + j);
      const size_t index = FlatIndex(my_y + 2, my_x + 1, j);
      u.data[index] = EvaluateBoundary(x, y, boundary_type);
      u_new.data[index] = EvaluateBoundary(x, y, boundary_type);
    }
  }
  if (low_y == MPI_PROC_NULL) {
    const double y = 0.0;
    for (size_t i = 1; i <= my_x; i++) {
      const double x = h * (double)(before_my_x + i);
      const size_t index = FlatIndex(my_y + 2, i, 0);
      u.data[index] = EvaluateBoundary(x, y, boundary_type);
      u_new.data[index] = EvaluateBoundary(x, y, boundary_type);
    }
  }
  if (high_y == MPI_PROC_NULL) {
    const double y = L;
    for (size_t i = 1; i <= my_x; i++) {
      const double x = h * (double)(before_my_x + i);
      const size_t index = FlatIndex(my_y + 2, i, my_y + 1);
      u.data[index] = EvaluateBoundary(x, y, boundary_type);
      u_new.data[index] = EvaluateBoundary(x, y, boundary_type);
    }
  }

  // ---------------------------------------------------------------------------
  // STEP 6: a datatype for the y-direction ghost lines
  // ---------------------------------------------------------------------------
  // Points with fixed i are next to each other in memory: send my MPI_DOUBLEs.
  // Points with fixed j are my + 2 doubles apart, so describe them with
  // MPI_Type_vector(count = mx, blocklength = 1, stride = my + 2, MPI_DOUBLE,
  // ...) followed by MPI_Type_commit. Then send/receive 1 of that type.
  MPI_Datatype y_ghosts;
  MPI_Type_vector(my_x, 1, my_y + 2, MPI_DOUBLE, &y_ghosts);
  MPI_Type_commit(&y_ghosts);

  // ---------------------------------------------------------------------------
  // STEP 7: the Jacobi loop
  // ---------------------------------------------------------------------------
  // This for loop runs at most max_iters iterations; the dense solvers run at
  // most max_iters + 1 (k <= max_iters, with k++ inside). It only matters for a
  // run that does not converge.
  //
  // Until 7b and 7d are written, nothing updates u: the residual sum stays 0,
  // so the loop "converges" at k = 1 and returns zeros. That is expected.
  int converged = 0;
  for (int k = 1; k <= max_iters && !converged; k++) {
    double local_residual_sqrd = 0.0;  // reset every iteration
    double global_residual_sqrd = 0.0;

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
    //     How to think about it: one MPI_Sendrecv is a SHIFT. Every rank passes
    //     a line one way and receives the line coming from the other way. So
    //     "to" and "from" are always opposite neighbors. The arguments are
    //
    //       MPI_Sendrecv(sendbuf, count, type, dest,   sendtag,    <- sending
    //                    recvbuf, count, type, source, recvtag,    <- receiving
    //                    comm, status);
    //
    //     Pitfalls:
    //      - Send from an owned line, e.g. (1, 1), never from (0, 0), which is
    //        a ghost corner.
    //      - The count covers the whole line, not one point.
    //      - The source is the opposite neighbor, never this_rank: nobody sends
    //        to me from me, so the receive would wait forever (a hang).
    //      - The send and receive buffers must not overlap.
    //      - The last argument is required. MPI_STATUS_IGNORE means "I do not
    //        need details about the received message".

    // shift toward low x: my first owned row goes to low_x, and high_x's first
    // owned row arrives in my high ghost row
    MPI_Sendrecv(&u.data[FlatIndex(my_y + 2, 1, 1)],  // send: first owned row
                 my_y, MPI_DOUBLE,                    // a row is my_y doubles
                 low_x, 0,                            // to low_x, with tag 0
                 &u.data[FlatIndex(my_y + 2, my_x + 1, 1)],  // recv: ghosts
                 my_y, MPI_DOUBLE,                           // same size
                 high_x, 0,  // from high_x; the tag matches its send (0)
                 cart_comm, MPI_STATUS_IGNORE);

    // shift toward high x: the mirror image, with its own tag
    MPI_Sendrecv(&u.data[FlatIndex(my_y + 2, my_x, 1)],  // send: last owned row
                 my_y, MPI_DOUBLE,                       //
                 high_x, 1,                              // to high_x, tag 1
                 &u.data[FlatIndex(my_y + 2, 0, 1)],     // recv: low ghosts
                 my_y, MPI_DOUBLE,                       //
                 low_x, 1,                               // from low_x, tag 1
                 cart_comm, MPI_STATUS_IGNORE);

    // TODO (Liam) 3 of 3: the y direction, two more MPI_Sendrecv calls.
    //   Copy the two calls above and change only:
    //    - neighbors:     low_x -> low_y, high_x -> high_y
    //    - count, type:   my_y, MPI_DOUBLE -> 1, y_ghosts (one whole column)
    //    - start points:  rows 3 and 4 of the table above
    //    - tags:          2 and 3
    //   CHECKPOINT: -np 4, 6 and 16 now work too.
    MPI_Sendrecv(&u.data[FlatIndex(my_y + 2, 1, 1)],  // send: first owned col
                 1, y_ghosts,                         // a col is my_x doubles
                 low_y, 2,                            // to low_y, with tag 2
                 &u.data[FlatIndex(my_y + 2, 1, my_y + 1)],  // recv: ghosts
                 1, y_ghosts,                                // same size
                 high_y, 2,  // from high_y; the tag matches its send (2)
                 cart_comm, MPI_STATUS_IGNORE);

    MPI_Sendrecv(&u.data[FlatIndex(my_y + 2, 1, my_y)], 1, y_ghosts, high_y, 3,
                 &u.data[FlatIndex(my_y + 2, 1, 0)], 1, y_ghosts, low_y, 3,
                 cart_comm, MPI_STATUS_IGNORE);

    // 7b. Update every owned point (i = 1..mx, j = 1..my):
    //
    //       u_new(i,j) = 1/4 * (u(i-1,j) + u(i+1,j) + u(i,j-1) + u(i,j+1))
    //
    //     Residual at that point, no extra stencil needed (same b - A x as in
    //     the other solvers, since the diagonal of A is 4/h^2):
    //
    //       r = 4/h^2 * (u_new(i,j) - u(i,j))
    //
    //     Sum r^2 over owned points. Reset the sum to 0 every iteration.

    // TODO (Liam) 1 of 3: the double loop, adding r * r to local_residual_sqrd.
    for (size_t i = 1; i < my_x + 1; i++) {
      for (size_t j = 1; j < my_y + 1; j++) {
        u_new.data[FlatIndex(my_y + 2, i, j)] =
            0.25 * (u.data[FlatIndex(my_y + 2, i - 1, j)] +
                    u.data[FlatIndex(my_y + 2, i + 1, j)] +
                    u.data[FlatIndex(my_y + 2, i, j - 1)] +
                    u.data[FlatIndex(my_y + 2, i, j + 1)]);
        double residual = 4.0 / h / h *
                          (u_new.data[FlatIndex(my_y + 2, i, j)] -
                           u.data[FlatIndex(my_y + 2, i, j)]);
        local_residual_sqrd += residual * residual;
      }
    }

    // 7c. Add up every rank's sum, so all ranks know the global residual.
    MPI_Allreduce(&local_residual_sqrd,   // in: this rank's part
                  &global_residual_sqrd,  // out: the total, on every rank
                  1, MPI_DOUBLE,          // one double per rank
                  MPI_SUM,                // combine by adding
                  cart_comm);             // over all ranks in the grid
    const double residual_norm = sqrt(global_residual_sqrd);
    if (this_rank == 0)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);

    // 7d. Swap u and u_new (swap the Vector structs or data pointers; do not
    //     copy the data), and only then test residual_norm < tol. That way u
    //     always holds the newest iterate after the loop, as in MPIJacobi.

    // TODO (Liam) 2 of 3: swap u and u_new, using a temporary Vector.
    //   CHECKPOINT (after 1 and 2): -np 1, 2 and 7 work. MPI_Dims_create makes
    //   2 x 1 and 7 x 1 grids, so they only need the x exchange. -np 4 is still
    //   wrong. For N = 11 and tol = 1e-8, expect 572 iterations with
    //   boundary_flag = 1 and 543 with 2, and a solution within about 1e-15 of
    //   SerialJacobi.
    Vector temp = u;
    u = u_new;
    u_new = temp;

    // every rank has the same residual_norm, so they all stop together
    converged = residual_norm < tol;
  }

  // ---------------------------------------------------------------------------
  // STEP 8: assemble the full solution, for comparison with MPIJacobi
  // ---------------------------------------------------------------------------
  // Create a zeroed vector of size M * M. Copy each owned u(i, j) into entry
  // FlatIndex(M, is + i - 1, js + j - 1) (-1 because unknowns count from 0).
  // Every entry is owned by exactly one rank and is 0 on all the others, so an
  // MPI_Allreduce with MPI_SUM gives everyone the full solution. This is only
  // for checking: keep it outside of any timing.
  Vector solution = create_vector(M * M);
  for (size_t i = 1; i <= my_x; i++)
    for (size_t j = 1; j <= my_y; j++)
      solution.data[FlatIndex(M, before_my_x + i - 1, before_my_y + j - 1)] =
          u.data[FlatIndex(my_y + 2, i, j)];

  // MPI_IN_PLACE as the send buffer: the input is already in the receive buffer
  // and gets overwritten by the result. (Passing solution.data as both buffers
  // is not allowed, because they would overlap.)
  MPI_Allreduce(MPI_IN_PLACE, solution.data, M * M, MPI_DOUBLE, MPI_SUM,
                cart_comm);

  // ---------------------------------------------------------------------------
  // STEP 9: warn on rank 0 if not converged, then clean up
  // ---------------------------------------------------------------------------
  // Types and communicators made by us are freed like memory.
  if (!converged && this_rank == 0)
    printf("WARNING: MPIJacobiMatrixFree did not converge!\n");

  free_vector(&u);
  free_vector(&u_new);
  MPI_Type_free(&y_ghosts);
  MPI_Comm_free(&cart_comm);
  return solution;
}
