#include "grid.h"

#include <stdio.h>

#include "poisson.h"

static inline size_t min_size_t(const size_t a, const size_t b) {
  return (a < b) ? a : b;
}

Grid CreateGrid(const size_t N, const double L, MPI_Comm comm) {
  Grid grid = {0};
  grid.N = N;
  grid.M = N - 1;
  grid.L = L;
  grid.h = L / (double)N;  // M unknowns leave M + 1 = N gaps
  const size_t M = grid.M;

  // ---------------------------------------------------------------------------
  // STEP 1: arrange the ranks in a 2D grid
  // ---------------------------------------------------------------------------
  // MPI_Dims_create picks dims[0] x dims[1] (entries left at 0 are free to
  // choose). MPI_Cart_create builds a communicator for that grid; periods = 0
  // because the domain does not wrap around. MPI_Cart_coords gives this rank's
  // position (px, py): px <-> x direction, py <-> y direction.
  int size;
  MPI_Comm_size(comm, &size);
  grid.size = size;
  MPI_Dims_create(size, 2, grid.dims);

  const int periods[2] = {0, 0};
  MPI_Cart_create(comm, 2, grid.dims, periods, 0, &grid.comm);
  MPI_Comm_rank(grid.comm, &grid.rank);

  int coords[2] = {0, 0};
  MPI_Cart_coords(grid.comm, grid.rank, 2, coords);
  grid.px = coords[0];
  grid.py = coords[1];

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
  // side of my block is on the edge of the domain" (FillBoundary). Neighboring
  // blocks line up because every rank uses the same splitting rule (STEP 3).
  MPI_Cart_shift(grid.comm, 0, 1, &grid.low_x, &grid.high_x);
  MPI_Cart_shift(grid.comm, 1, 1, &grid.low_y, &grid.high_y);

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
  // and likewise my, js. With more ranks than unknowns in a direction, some
  // rank would own nothing and its neighbors would read ghosts that are never
  // filled, so stop.
  if ((size_t)grid.dims[0] > M || (size_t)grid.dims[1] > M) {
    if (grid.rank == 0)
      fprintf(stderr, "CreateGrid: %d x %d ranks is too many for N = %zu\n",
              grid.dims[0], grid.dims[1], N);
    MPI_Abort(comm, 1);
  }

  const size_t px = (size_t)grid.px, py = (size_t)grid.py;
  const size_t dx = (size_t)grid.dims[0], dy = (size_t)grid.dims[1];
  grid.mx = M / dx + (px < M % dx ? 1 : 0);
  grid.is = px * (M / dx) + min_size_t(px, M % dx);
  grid.my = M / dy + (py < M % dy ? 1 : 0);
  grid.js = py * (M / dy) + min_size_t(py, M % dy);

  // ---------------------------------------------------------------------------
  // STEP 4: storage layout (see grid.h)
  // ---------------------------------------------------------------------------
  grid.stride = grid.my + 2;
  grid.n_owned = grid.mx * grid.my;
  grid.n_stored = (grid.mx + 2) * grid.stride;

  // ---------------------------------------------------------------------------
  // STEP 5: a datatype for the y-direction ghost lines
  // ---------------------------------------------------------------------------
  // A line of fixed i (a row) is contiguous: my MPI_DOUBLEs. A line of fixed j
  // (a column) has mx points, stride doubles apart, so describe it once with
  // MPI_Type_vector and then send 1 of that type.
  MPI_Type_vector((int)grid.mx, 1, (int)grid.stride, MPI_DOUBLE, &grid.column);
  MPI_Type_commit(&grid.column);

  return grid;
}

void FreeGrid(Grid* grid) {
  // datatypes and communicators are freed like memory
  MPI_Type_free(&grid->column);
  MPI_Comm_free(&grid->comm);
}

void ResetGridTimers(Grid* grid) { grid->timers = (GridTimers){0}; }

Vector CreateGridVector(const Grid* grid) {
  return create_vector(grid->n_stored);
}

void FillBoundary(const Grid* grid, Vector* v, const int boundary_type) {
  // Each rank fills only the ghost lines on the edge of the domain, i.e. the
  // sides whose neighbor is MPI_PROC_NULL:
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
  //  - Testing tip: boundary_type 1 is the same value everywhere, so it cannot
  //    reveal a wrong coordinate or h, and square blocks (P = 1, 4 with N = 11)
  //    hide a wrong stride. Test with boundary_type 2 and P = 2 or 6 as well.
  const double h = grid->h, L = grid->L;
  const size_t mx = grid->mx, my = grid->my;
  if (grid->low_x == MPI_PROC_NULL) {
    for (size_t j = 1; j <= my; j++) {
      const double y = h * (double)(grid->js + j);
      v->data[GridIndex(grid, 0, j)] = EvaluateBoundary(0.0, y, boundary_type);
    }
  }
  if (grid->high_x == MPI_PROC_NULL) {
    for (size_t j = 1; j <= my; j++) {
      const double y = h * (double)(grid->js + j);
      v->data[GridIndex(grid, mx + 1, j)] =
          EvaluateBoundary(L, y, boundary_type);
    }
  }
  if (grid->low_y == MPI_PROC_NULL) {
    for (size_t i = 1; i <= mx; i++) {
      const double x = h * (double)(grid->is + i);
      v->data[GridIndex(grid, i, 0)] = EvaluateBoundary(x, 0.0, boundary_type);
    }
  }
  if (grid->high_y == MPI_PROC_NULL) {
    for (size_t i = 1; i <= mx; i++) {
      const double x = h * (double)(grid->is + i);
      v->data[GridIndex(grid, i, my + 1)] =
          EvaluateBoundary(x, L, boundary_type);
    }
  }
}

void ExchangeGhosts(Grid* grid, Vector* v) {
  // One MPI_Sendrecv is a SHIFT: every rank passes an owned line one way and
  // receives, into a ghost line, the line coming from the other way, so "to"
  // and "from" are always opposite neighbors. (i, j) is the first point of
  // each line:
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
  // With an MPI_PROC_NULL partner that half does nothing and leaves the buffer
  // alone, so the boundary values on the edge of the domain survive with no
  // if-statements. Pitfalls: send owned points, not ghosts; the count is a
  // whole line; the source is never this rank (that receive would wait
  // forever); send and receive buffers must not overlap.
  const size_t mx = grid->mx, my = grid->my;
  const int ny = (int)my;
  double* u = v->data;
  const double t0 = MPI_Wtime();
  MPI_Sendrecv(&u[GridIndex(grid, 1, 1)], ny, MPI_DOUBLE, grid->low_x, 0,
               &u[GridIndex(grid, mx + 1, 1)], ny, MPI_DOUBLE, grid->high_x, 0,
               grid->comm, MPI_STATUS_IGNORE);
  MPI_Sendrecv(&u[GridIndex(grid, mx, 1)], ny, MPI_DOUBLE, grid->high_x, 1,
               &u[GridIndex(grid, 0, 1)], ny, MPI_DOUBLE, grid->low_x, 1,
               grid->comm, MPI_STATUS_IGNORE);
  MPI_Sendrecv(&u[GridIndex(grid, 1, 1)], 1, grid->column, grid->low_y, 2,
               &u[GridIndex(grid, 1, my + 1)], 1, grid->column, grid->high_y,
               2, grid->comm, MPI_STATUS_IGNORE);
  MPI_Sendrecv(&u[GridIndex(grid, 1, my)], 1, grid->column, grid->high_y, 3,
               &u[GridIndex(grid, 1, 0)], 1, grid->column, grid->low_y, 3,
               grid->comm, MPI_STATUS_IGNORE);
  grid->timers.exchange += MPI_Wtime() - t0;
}

double GridSum(Grid* grid, const double local) {
  double global = 0.0;
  const double t0 = MPI_Wtime();
  MPI_Allreduce(&local, &global, 1, MPI_DOUBLE, MPI_SUM, grid->comm);
  grid->timers.allreduce += MPI_Wtime() - t0;
  return global;
}

void GridSumArray(Grid* grid, double* values, const int n) {
  const double t0 = MPI_Wtime();
  MPI_Allreduce(MPI_IN_PLACE, values, n, MPI_DOUBLE, MPI_SUM, grid->comm);
  grid->timers.allreduce += MPI_Wtime() - t0;
}

double GridLocalDot(const Grid* grid, const Vector* a, const Vector* b) {
  // Four independent partial sums: with a single accumulator every add waits
  // for the previous one (the compiler may not reorder a floating-point sum),
  // which makes a dot product several times slower than a vector update.
  double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
  const size_t my = grid->my;
  for (size_t i = 1; i <= grid->mx; i++) {
    const double* ai = &a->data[GridIndex(grid, i, 1)];
    const double* bi = &b->data[GridIndex(grid, i, 1)];
    size_t j = 0;
    for (; j + 4 <= my; j += 4) {
      s0 += ai[j] * bi[j];
      s1 += ai[j + 1] * bi[j + 1];
      s2 += ai[j + 2] * bi[j + 2];
      s3 += ai[j + 3] * bi[j + 3];
    }
    for (; j < my; j++) s0 += ai[j] * bi[j];
  }
  return (s0 + s1) + (s2 + s3);
}

double GridDot(Grid* grid, const Vector* a, const Vector* b) {
  return GridSum(grid, GridLocalDot(grid, a, b));
}

void GridAxpby(const Grid* grid, const double alpha, const Vector* x,
               const double beta, Vector* y) {
  for (size_t i = 1; i <= grid->mx; i++) {
    const double* xi = &x->data[GridIndex(grid, i, 0)];
    double* yi = &y->data[GridIndex(grid, i, 0)];
    for (size_t j = 1; j <= grid->my; j++) yi[j] = alpha * xi[j] + beta * yi[j];
  }
}

Vector GatherGrid(const Grid* grid, const Vector* v) {
  // Each rank copies its points into a zeroed (N-1)^2 vector at unknown index
  // FlatIndex(M, is + i - 1, js + j - 1). Every entry is owned by exactly one
  // rank and is 0 on all the others, so an MPI_Allreduce with MPI_SUM gives
  // everyone the full vector. MPI_IN_PLACE: the input is already in the
  // receive buffer (passing the same buffer twice is not allowed).
  const size_t M = grid->M;
  Vector full = create_vector(M * M);
  for (size_t i = 1; i <= grid->mx; i++)
    for (size_t j = 1; j <= grid->my; j++)
      full.data[FlatIndex(M, grid->is + i - 1, grid->js + j - 1)] =
          v->data[GridIndex(grid, i, j)];
  MPI_Allreduce(MPI_IN_PLACE, full.data, (int)(M * M), MPI_DOUBLE, MPI_SUM,
                grid->comm);
  return full;
}
