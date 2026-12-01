#include "gmres.h"

#include <math.h>

#include "operator.h"

int gmres(Vector* x, const Vector* b, const double tol, const int max_iters,
          void* ctx) {
  const size_t n = b->size;
  Vector r = create_vector(n);

  // r0 = b - Ax0, beta = ||r0||
  Vector Ax = create_vector(n);
  apply_A(&Ax, x, ctx);

  double beta = 0.0;
  for (size_t i = 0; i < n; i++) {
    r.data[i] = b->data[i] - Ax.data[i];
    beta += r.data[i] * r.data[i];
  }
  beta = sqrt(beta);

  // v = r0 / beta
  Matrix v = create_matrix(n, n, 0);
  for (size_t i = 0; i < n; i++) {
    set_matrix_value(r.data[i] / beta, 0, i, &v);
  }

  free_vector(&Ax);

  Vector w = create_vector(n);
  Matrix h = create_matrix(1, 0, 0);  // full Hessenberg matrix
  Matrix R = create_matrix(1, 0, 0);  // Hessenberg matrix w/ rotations
  Vector g = create_vector(1);
  g.data[0] = beta;
  Vector hv = create_vector(n);
  for (int j = 0; j < max_iters; j++) {
    apply_A(&w, &v, ctx);

    add_column_and_row(&h);
    for (int i = 0; i < j; i++) {
      Vector vi = matrix_column(i, &v);
      double inner_product = dot(&w, &vi);
      set_matrix_value(inner_product, i, j, &h);
      hv = vi;
      scale_vector_by_constant(-inner_product, &hv);
      w = vector_addition(&w, &hv);
    }
    set_matrix_value(sqrt(dot(&w, &w)), j + 1, j, &h);
    if (matrix_value_at(j + 1, j, &h) < tol) {
      break;
    }

    for (size_t i = 0; i < n; i++) {
      set_matrix_value(vector_value_at(j, &w) / matrix_value_at(j + 1, j, &h),
                       i, j + 1, &v);
    }

    // update rotation Hessenberg
    add_column_and_row(&R);
    append_zero(&g);
    if (j > 0) {
      const double s = matrix_value_at(j, j - 1, &R) /
                       sqrt(pow(matrix_value_at(j - 1, j - 1, &R), 2.0) +
                            pow(matrix_value_at(j, j - 1, &R), 2));
      const double c = matrix_value_at(j - 1, j - 1, &R) /
                       sqrt(pow(matrix_value_at(j - 1, j - 1, &R), 2.0) +
                            pow(matrix_value_at(j, j - 1, &R), 2));
      for (int i = 0; i < j; i++) {
        R.data[flat_index(j - 1, i, &R)] += c * matrix_value_at(i, j - 1, &h);
        R.data[flat_index(j - 1, i, &R)] += s * matrix_value_at(i, j, &h);
        R.data[flat_index(j, i, &R)] += -c * matrix_value_at(i, j, &h);
        R.data[flat_index(j, i, &R)] += -c * matrix_value_at(i, j, &h);
      }
      g.data[j - 1] *= c;
      g.data[j] *= -s;

      if (g.data[j] < tol) return j;
    }
  }
}