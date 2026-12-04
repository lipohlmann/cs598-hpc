#include "gmres.h"

#include <math.h>
#include <stdlib.h>

#include "operator.h"
#include "timers.h"

// y += alpha * x
static void axpy(Vector* y, const double alpha, const Vector* x) {
  for (size_t i = 0; i < y->size; i++) y->data[i] += alpha * x->data[i];
}

// z = M^{-1} r, or a copy of r without a preconditioner
static void apply_precond(Vector* z, const Vector* r, PrecondFn precond,
                          void* precond_ctx) {
  if (!precond) {
    for (size_t i = 0; i < r->size; i++) z->data[i] = r->data[i];
    return;
  }
  timer_start(TIMER_PRECOND);
  precond(z, r, precond_ctx);
  timer_stop(TIMER_PRECOND);
}

int gmres(Vector* x, const Vector* b, const double rel_tol, const int max_iters,
          void* ctx, PrecondFn precond, void* precond_ctx) {
  const size_t n = b->size;
  Vector w = create_vector(n);
  Vector r = create_vector(n);
  Vector z = create_vector(n);  // preconditioned Krylov vector M^{-1} v_j

  // r0 = b - A x0, beta = ||r0||
  apply_A(&w, x, ctx);
  for (size_t i = 0; i < n; i++) r.data[i] = b->data[i] - w.data[i];
  const double beta = sqrt(global_dot(&r, &r, ctx));
  const double b_norm = sqrt(global_dot(b, b, ctx));
  const double threshold = rel_tol * (b_norm > 0.0 ? b_norm : 1.0);

  if (beta < threshold) {
    free_vector(&w);
    free_vector(&r);
    free_vector(&z);
    return 0;
  }

  // Krylov basis, one vector allocated per iteration; V[0] = r0 / beta
  Vector* V = calloc((size_t)max_iters + 1, sizeof(Vector));
  scale_vector_by_constant(1.0 / beta, &r);
  V[0] = r;  // V owns r's memory from here on

  Matrix R = create_matrix(1, 0, 0);  // Hessenberg matrix w/ rotations applied
  Vector g = create_vector(1);        // rotated right-hand side, beta * e1
  Vector c = create_vector(0);        // Givens cosines
  Vector s = create_vector(0);        // Givens sines
  g.data[0] = beta;

  size_t m = 0;  // number of usable columns of R
  int iters = -1;
  for (int it = 0; it < max_iters; it++) {
    const size_t j = (size_t)it;
    add_column_and_row(&R);  // R is now (j + 2) x (j + 1)
    append_zero(&g);
    append_zero(&c);
    append_zero(&s);

    // Arnoldi on A M^{-1}, modified Gram-Schmidt
    apply_precond(&z, &V[j], precond, precond_ctx);
    apply_A(&w, &z, ctx);
    for (size_t i = 0; i <= j; i++) {
      const double h_ij = global_dot(&w, &V[i], ctx);
      set_matrix_value(h_ij, i, j, &R);
      axpy(&w, -h_ij, &V[i]);
    }
    const double h_next = sqrt(global_dot(&w, &w, ctx));  // h_{j+1,j}

    // apply the previous rotations to the new column
    for (size_t i = 0; i < j; i++) {
      const double r_i = matrix_value_at(i, j, &R);
      const double r_next = matrix_value_at(i + 1, j, &R);
      set_matrix_value(c.data[i] * r_i + s.data[i] * r_next, i, j, &R);
      set_matrix_value(-s.data[i] * r_i + c.data[i] * r_next, i + 1, j, &R);
    }

    // new rotation that zeroes h_{j+1,j}
    const double h_jj = matrix_value_at(j, j, &R);
    const double denom = hypot(h_jj, h_next);
    if (denom == 0.0) break;  // breakdown with A singular
    c.data[j] = h_jj / denom;
    s.data[j] = h_next / denom;
    set_matrix_value(denom, j, j, &R);  // R(j+1, j) stays 0

    g.data[j + 1] = -s.data[j] * g.data[j];
    g.data[j] *= c.data[j];
    m = j + 1;

    // ||b - A x_{j+1}|| = |g_{j+1}|. Also catches the lucky breakdown
    // h_{j+1,j} = 0, so the division below is safe.
    if (fabs(g.data[j + 1]) < threshold) {
      iters = it + 1;
      break;
    }

    V[j + 1] = create_vector(n);
    for (size_t i = 0; i < n; i++) V[j + 1].data[i] = w.data[i] / h_next;
  }

  // back substitution R y = g (y overwrites g), then x = x0 + M^{-1} V y.
  // M^{-1} is linear and the same every iteration, so it is applied once to
  // V y instead of storing M^{-1} v_j for every j.
  for (size_t i = m; i-- > 0;) {
    for (size_t k = i + 1; k < m; k++)
      g.data[i] -= matrix_value_at(i, k, &R) * g.data[k];
    g.data[i] /= matrix_value_at(i, i, &R);
  }
  for (size_t i = 0; i < n; i++) w.data[i] = 0.0;
  for (size_t i = 0; i < m; i++) axpy(&w, g.data[i], &V[i]);
  apply_precond(&z, &w, precond, precond_ctx);
  axpy(x, 1.0, &z);

  for (size_t i = 0; i <= (size_t)max_iters; i++) free_vector(&V[i]);
  free(V);
  free_vector(&w);
  free_vector(&z);
  free_vector(&g);
  free_vector(&c);
  free_vector(&s);
  free_matrix(&R);
  return iters;
}
