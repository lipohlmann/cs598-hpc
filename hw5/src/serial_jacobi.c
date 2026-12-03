#include "serial_jacobi.h"

#include <math.h>
#include <stdio.h>

Vector SerialJacobi(const Matrix* A, const Vector* b, const JacobiOptions opts,
                    JacobiStats* stats) {
  const size_t n = b->size;
  Vector x_kp1 = create_vector(n);
  Vector x_k = create_vector(n);  // initial guess x_0 = 0

  double initial_residual = 0.0;
  double residual_norm = 0.0;
  int converged = 0;
  int k = 0;
  while (k < opts.max_iters && !converged) {
    k++;
    double residual_sqrd = 0.0;
    for (size_t i = 0; i < n; i++) {
      // row i of A, read through a pointer: calling flat_index() for every
      // entry made this loop several times slower
      const double* a_i = &A->data[flat_index(i, 0, A)];
      double diag = a_i[i];
      double bi = b->data[i];

      double sum = 0.0;
      for (size_t j = 0; j < i; j++) sum += a_i[j] * x_k.data[j];
      for (size_t j = i + 1; j < n; j++) sum += a_i[j] * x_k.data[j];

      x_kp1.data[i] = 1.0 / diag * (bi - sum);
      // (b - A x_k)_i, from the same sum
      const double r_i = bi - sum - diag * x_k.data[i];
      residual_sqrd += r_i * r_i;
    }
    residual_norm = sqrt(residual_sqrd);
    if (k == 1) initial_residual = residual_norm;  // ||r_0|| = ||b||
    if (opts.verbose)
      printf("k = %d, residual_norm = %.4e\n", k, residual_norm);
    converged = JacobiConverged(opts, initial_residual, residual_norm);

    // the new iterate becomes the old one; swap instead of copying
    Vector temp = x_k;
    x_k = x_kp1;
    x_kp1 = temp;
  }
  if (!converged && opts.tol > 0.0)
    printf("WARNING: SerialJacobi did not converge!\n");

  if (stats != NULL) {
    *stats = (JacobiStats){0};
    stats->iterations = k;
    stats->converged = converged;
    stats->initial_residual = initial_residual;
    stats->residual_norm = residual_norm;
  }
  free_vector(&x_kp1);
  return x_k;  // newest iterate
}
