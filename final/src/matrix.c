#include "matrix.h"

#include "gauss_lobatto_legendre.h"
#include "legendre.h"

Matrix create_matrix(const size_t n_rows, const size_t n_cols,
                     const int is_diagonal) {
  double* data = calloc(n_rows * n_cols, sizeof(double));
  Matrix matrix;
  matrix.n_rows = n_rows;
  matrix.n_cols = n_cols;
  matrix.data = data;
  matrix.is_diagonal = is_diagonal;
  return matrix;
}

void free_matrix(Matrix* matrix) {
  free(matrix->data);
  matrix->data = NULL;
}

size_t flat_index(const size_t row, const size_t col, const Matrix* matrix) {
  return row * matrix->n_cols + col;
}

double matrix_value_at(const size_t i, const size_t j, const Matrix* matrix) {
  if (matrix->is_diagonal != 0) {
    if (i == j)
      return matrix->data[i];
    else
      return 0.0;
  }
  return matrix->data[flat_index(i, j, matrix)];
}

Matrix create_mass_matrix(const QuadSet* gll_set) {
  Matrix mass_matrix = create_matrix(gll_set->nodes.size, 1, 1);
  for (size_t i = 0; i < gll_set->nodes.size; i++) {
    mass_matrix.data[i] = gll_set->weights.data[i];
  }
  return mass_matrix;
}

Matrix create_stiffness_matrix(const QuadSet* gll_set) {
  const size_t n_nodes = gll_set->nodes.size;
  Matrix stiffness_matrix = create_matrix(n_nodes, n_nodes, 0);
  for (size_t i = 0; i < n_nodes; i++) {
    for (size_t j = 0; j < n_nodes; j++) {
      double sum = 0.0;
      for (size_t k = 0; k < n_nodes; k++) {
        double i_derivative = ComputeLagrangeDerivative(k, i, gll_set);
        double j_derivative = ComputeLagrangeDerivative(k, j, gll_set);
        sum += gll_set->weights.data[k] * i_derivative * j_derivative;
      }
      stiffness_matrix.data[flat_index(i, j, &stiffness_matrix)] = sum;
    }
  }
  return stiffness_matrix;
}

Matrix create_convection_matrix(const QuadSet* gll_set) {
  const size_t n_nodes = gll_set->nodes.size;
  Matrix convection_matrix = create_matrix(n_nodes, n_nodes, 0);
  for (size_t i = 0; i < n_nodes; i++) {
    for (size_t j = 0; j < n_nodes; j++) {
      convection_matrix.data[flat_index(i, j, &convection_matrix)] =
          gll_set->weights.data[i] * ComputeLagrangeDerivative(i, j, gll_set);
    }
  }
  return convection_matrix;
}

Vector mat_vec(const Matrix* A, const Vector* x) {
  Vector b = create_vector(x->size);

  if (A->is_diagonal == 1) {
    for (size_t i = 0; i < A->n_rows; i++) {
      b.data[i] = matrix_value_at(i, i, A) * vector_value_at(i, x);
    }
  } else {
    for (size_t i = 0; i < A->n_rows; i++) {
      for (size_t j = 0; j < A->n_cols; j++)
        b.data[i] += matrix_value_at(i, j, A) * vector_value_at(j, x);
    }
  }
  return b;
}

Matrix scale_by_constant(const Matrix* A, const double scale) {
  Matrix result = create_matrix(A->n_rows, A->n_cols, A->is_diagonal);
  for (size_t i = 0; i < A->n_rows * A->n_cols; i++)
    result.data[i] = A->data[i] * scale;
  return result;
}

void set_matrix_value(const double value, const size_t row, const size_t col,
                      Matrix* matrix) {
  matrix->data[flat_index(row, col, matrix)] = value;
}

Vector matrix_column(const size_t col, const Matrix* matrix) {
  Vector column = create_vector(matrix->n_rows);
  for (size_t i = 0; i < matrix->n_rows; i++)
    column.data[i] = matrix_value_at(i, col, matrix);
  return column;
}

void add_column_and_row(Matrix* matrix) {
  const size_t n_rows = matrix->n_rows;
  const size_t n_cols = matrix->n_cols;

  const Matrix old_matrix = *matrix;
  *matrix = create_matrix(n_rows + 1, n_cols + 1, old_matrix.is_diagonal);

  for (size_t i = 0; i < n_rows; i++) {
    for (size_t j = 0; j < n_cols; j++) {
      set_matrix_value(matrix_value_at(i, j, &old_matrix), i, j, matrix);
    }
  }
  free(old_matrix.data);
}
