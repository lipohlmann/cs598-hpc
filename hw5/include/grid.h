#pragma once

#include <mpi.h>
#include <stddef.h>

#include "vector.h"

/**
 * 2D block decomposition of the (N-1) x (N-1) interior grid of the Poisson
 * problem over a Cartesian communicator, shared by MPIJacobiMatrixFree and the
 * conjugate gradient solvers.
 *
 * Notation: h = L / N, M = N - 1 unknowns per direction. Grid point (i, j) with
 * 0 <= i, j <= N sits at x = h * i, y = h * j; it is an unknown when
 * 1 <= i, j <= M and a boundary point otherwise. i <-> x and j <-> y, as in
 * poisson.h.
 *
 * Each rank owns an mx x my block of unknowns. LOCAL (i, j), with i = 1..mx
 * and j = 1..my, IS GLOBAL GRID POINT (is + i, js + j). A grid vector (see
 * CreateGridVector) stores the block plus one ghost line per side, row by row:
 *
 *                  j=0    1..my   my+1
 *        i=0              G G G
 *        i=1..mx    G     o o o    G       o = owned: I update these
 *                   G     o o o    G       G = ghost: I only read these
 *        i=mx+1           G G G
 *
 * Point (i, j) is at index i * stride + j (GridIndex), so (i -+ 1, j) is
 * -+ stride away and (i, j -+ 1) is -+ 1 away. The corners are allocated but
 * never read: the 5-point stencil has no diagonals.
 *
 * Ghost lines on the edge of the domain (neighbor MPI_PROC_NULL) hold boundary
 * values: either the Dirichlet data (FillBoundary) or 0 (homogeneous problem,
 * the state CreateGridVector leaves them in). ExchangeGhosts never touches
 * them. The other ghost lines are copies of the neighbors' owned points and
 * are valid only right after ExchangeGhosts.
 */
typedef struct {
  double exchange;   // seconds in ExchangeGhosts
  double allreduce;  // seconds in GridSum (and so GridDot)
} GridTimers;

typedef struct {
  size_t N;  // intervals per direction
  size_t M;  // unknowns per direction, N - 1
  double L;  // side of the square domain
  double h;  // grid spacing, L / N

  MPI_Comm comm;  // Cartesian communicator (owned by the Grid)
  int rank;       // rank in comm
  int size;       // number of ranks
  int dims[2];    // ranks per direction: dims[0] in x, dims[1] in y
  int px, py;     // this rank's position in the rank grid

  // neighbor ranks, MPI_PROC_NULL on the edge of the domain
  int low_x, high_x, low_y, high_y;

  size_t mx, my;    // owned points per direction
  size_t is, js;    // global offset: local (i, j) is global (is + i, js + j)
  size_t stride;    // length of one row in memory, my + 2
  size_t n_owned;   // mx * my
  size_t n_stored;  // (mx + 2) * stride, the length of a grid vector

  MPI_Datatype column;  // one ghost line of fixed j: mx doubles, stride apart

  GridTimers timers;  // accumulated by ExchangeGhosts and GridSum
} Grid;

/**
 * @brief Build the decomposition of the N x N grid over the ranks of comm.
 * Collective. Aborts if some rank would own no points in a direction (more
 * ranks per direction than unknowns). Release with FreeGrid().
 *
 * @param N Intervals per direction
 * @param L Side of the square domain
 * @param comm Communicator to decompose over (it is duplicated, not kept)
 * @return Grid
 */
Grid CreateGrid(const size_t N, const double L, MPI_Comm comm);

/**
 * @brief Free the communicator and datatype owned by the grid.
 */
void FreeGrid(Grid* grid);

/**
 * @brief Reset the communication timers to zero.
 */
void ResetGridTimers(Grid* grid);

/**
 * @brief Storage index of local point (i, j), 0 <= i <= mx + 1,
 * 0 <= j <= my + 1.
 */
static inline size_t GridIndex(const Grid* grid, const size_t i,
                               const size_t j) {
  return i * grid->stride + j;
}

/**
 * @brief Allocate a grid vector (owned block plus ghost lines), all zeros.
 * Caller releases it with free_vector().
 */
Vector CreateGridVector(const Grid* grid);

/**
 * @brief Write the Dirichlet data of EvaluateBoundary into the ghost lines on
 * the edge of the domain. Owned points and the other ghosts are left alone.
 * Not collective.
 *
 * @param grid Grid
 * @param v Grid vector
 * @param boundary_type 0,1,2 (see EvaluateBoundary in poisson.h/c)
 */
void FillBoundary(const Grid* grid, Vector* v, const int boundary_type);

/**
 * @brief Fill the interior ghost lines of v with the neighbors' owned points
 * (nearest-neighbor exchange, up, down, left, right). The ghost lines on the
 * edge of the domain are untouched. Collective. Time goes to
 * grid->timers.exchange.
 */
void ExchangeGhosts(Grid* grid, Vector* v);

/**
 * @brief Sum a per-rank value over all ranks (MPI_Allreduce). Collective. Time
 * goes to grid->timers.allreduce.
 */
double GridSum(Grid* grid, const double local);

/**
 * @brief Sum n per-rank values over all ranks in ONE MPI_Allreduce, in place
 * (e.g. two dot products whose inputs are ready at the same time). Collective.
 * Time goes to grid->timers.allreduce.
 */
void GridSumArray(Grid* grid, double* values, const int n);

/**
 * @brief Local (this rank's) part of a dot product: the sum over owned points
 * only. Not collective; pass the result(s) to GridSum or GridSumArray.
 */
double GridLocalDot(const Grid* grid, const Vector* a, const Vector* b);

/**
 * @brief Global dot product over owned points (ghosts are ignored).
 * Collective: one GridSum.
 */
double GridDot(Grid* grid, const Vector* a, const Vector* b);

/**
 * @brief y = alpha * x + beta * y on owned points (ghosts are untouched). Not
 * collective.
 */
void GridAxpby(const Grid* grid, const double alpha, const Vector* x,
               const double beta, Vector* y);

/**
 * @brief Assemble the owned points of every rank into the full (N-1)^2 vector,
 * ordered as in poisson.h (FlatIndex), on every rank. Collective. For checking
 * results, not for use inside a timed loop. Caller releases the result with
 * free_vector().
 */
Vector GatherGrid(const Grid* grid, const Vector* v);
