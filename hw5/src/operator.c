#include "operator.h"

void ApplyStencil(const Grid* grid, const Vector* v, Vector* Av) {
  const double inv_h2 = 1.0 / (grid->h * grid->h);
  const size_t s = grid->stride;
  const double* u = v->data;
  double* out = Av->data;
  for (size_t i = 1; i <= grid->mx; i++) {
    for (size_t j = 1; j <= grid->my; j++) {
      const size_t c = GridIndex(grid, i, j);
      out[c] = inv_h2 * (4.0 * u[c] - u[c - s] - u[c + s] - u[c - 1] - u[c + 1]);
    }
  }
}

void ApplyA(Vector* Av, Vector* v, void* ctx) {
  Grid* grid = ctx;
  ExchangeGhosts(grid, v);
  ApplyStencil(grid, v, Av);
}

void ApplyJacobi(Vector* z, Vector* r, void* ctx) {
  const Grid* grid = ctx;
  const double inv_diag = 0.25 * grid->h * grid->h;  // 1 / (4/h^2)
  for (size_t i = 1; i <= grid->mx; i++) {
    const double* ri = &r->data[GridIndex(grid, i, 0)];
    double* zi = &z->data[GridIndex(grid, i, 0)];
    for (size_t j = 1; j <= grid->my; j++) zi[j] = inv_diag * ri[j];
  }
}

Vector CreateBoundaryRHS(const Grid* grid, const int boundary_type) {
  // u_b: zero at the unknowns, Dirichlet data in the domain-edge ghosts. Its
  // interior ghosts would be copies of the neighbors' (zero) unknowns, so no
  // exchange is needed: they are already zero.
  Vector u_b = CreateGridVector(grid);
  FillBoundary(grid, &u_b, boundary_type);

  Vector b = CreateGridVector(grid);
  ApplyStencil(grid, &u_b, &b);  // A_grid u_b
  for (size_t i = 1; i <= grid->mx; i++)
    for (size_t j = 1; j <= grid->my; j++)
      b.data[GridIndex(grid, i, j)] = -b.data[GridIndex(grid, i, j)];

  free_vector(&u_b);
  return b;
}
