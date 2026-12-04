#include "jacobi.h"

#include "gather_scatter.h"
#include "kronecker.h"

JacobiPrecond create_jacobi(const Operator* op) {
  const size_t n = op->n;
  const size_t n3 = n * n * n;
  const double* kx = op->Kx.data;  // dense, row-major n x n
  const double* ky = op->Ky.data;
  const double* kz = op->Kz.data;
  const double* c = op->C.data;
  const double* mx = op->Mx.data;  // diagonals, length n
  const double* my = op->My.data;
  const double* mz = op->Mz.data;

  // Diagonal of one element's operator (see SerialLocalOperator()). The mesh
  // is uniform, so it is the same for every element.
  Vector element_diag = create_vector(n3);
  for (size_t k = 0; k < n; k++)
    for (size_t j = 0; j < n; j++)
      for (size_t i = 0; i < n; i++)
        element_diag.data[FlatIndex(i, j, k, n)] =
            (kx[i * n + i] + c[i * n + i]) * my[j] * mz[k] +
            mx[i] * (ky[j * n + j] + c[j * n + j]) * mz[k] +
            mx[i] * my[j] * (kz[k * n + k] + c[k * n + k]) +
            mx[i] * my[j] * mz[k];

  JacobiPrecond pc;
  pc.inv_diag = create_vector(op->n_elements * n3);
  for (size_t e = 0; e < op->n_elements; e++)
    for (size_t p = 0; p < n3; p++)
      pc.inv_diag.data[e * n3 + p] = element_diag.data[p];
  free_vector(&element_diag);

  // assemble: sum the element diagonals at shared nodes
  direct_stiffness_sum(&pc.inv_diag, op->gsh);

  // invert; zero on Dirichlet nodes (A's rows are zero there)
  for (size_t i = 0; i < pc.inv_diag.size; i++)
    pc.inv_diag.data[i] = op->mask.data[i] / pc.inv_diag.data[i];
  return pc;
}

void apply_jacobi(Vector* z, const Vector* r, void* ctx) {
  const JacobiPrecond* pc = ctx;
  for (size_t i = 0; i < r->size; i++)
    z->data[i] = pc->inv_diag.data[i] * r->data[i];
}

void free_jacobi(JacobiPrecond* pc) { free_vector(&pc->inv_diag); }
