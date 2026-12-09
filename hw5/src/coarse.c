#include "coarse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "operator.h"

// 1D hat of coarse node I at fine point g, with r = N / Nc fine intervals per
// coarse one: max(0, 1 - |g/r - I|).
static double Hat(const size_t g, const size_t I, const size_t r) {
  const double t = fabs((double)g / (double)r - (double)I);
  return t < 1.0 ? 1.0 - t : 0.0;
}

// Entry (I, I') of a symmetric tridiagonal matrix stored as diag[I], off[I] =
// (I, I+1); 1-based I, I'.
static double Tri(const double* diag, const double* off, const size_t I,
                  const size_t Ip) {
  if (I == Ip) return diag[I];
  if (I + 1 == Ip) return off[I];
  if (Ip + 1 == I) return off[Ip];
  return 0.0;
}

// band storage of a lower-triangular band matrix: (k, l) with k - bw <= l <= k
static inline double* Band(double* a, const size_t bw, const size_t k,
                           const size_t l) {
  return &a[k * (bw + 1) + (k - l)];
}
static inline double BandAt(const double* a, const size_t bw, const size_t k,
                            const size_t l) {
  return a[k * (bw + 1) + (k - l)];
}

CoarseCorrection CreateCoarseCorrection(Grid* grid, const size_t Nc) {
  const double t_start = MPI_Wtime();
  const size_t N = grid->N;
  if (Nc < 2 || Nc > N || N % Nc != 0) {
    if (grid->rank == 0)
      fprintf(stderr,
              "CreateCoarseCorrection: need 2 <= Nc <= N and N %% Nc == 0 "
              "(N = %zu, Nc = %zu)\n",
              N, Nc);
    MPI_Abort(grid->comm, 1);
  }

  CoarseCorrection cc = {0};
  cc.grid = grid;
  cc.Nc = Nc;
  cc.nc = (Nc - 1) * (Nc - 1);
  cc.bw = Nc;
  const size_t r = N / Nc;  // fine intervals per coarse interval
  const size_t m = Nc - 1;  // coarse unknowns per direction

  // ---------------------------------------------------------------------------
  // weights of J at the owned fine points: fine g = coarse g / r, so g lies
  // between coarse nodes g / r and g / r + 1 (integer division), at fraction
  // t = (g % r) / r of the way
  // ---------------------------------------------------------------------------
  cc.ix0 = calloc(grid->mx + 1, sizeof(size_t));
  cc.wx0 = calloc(grid->mx + 1, sizeof(double));
  cc.wx1 = calloc(grid->mx + 1, sizeof(double));
  cc.jy0 = calloc(grid->my + 1, sizeof(size_t));
  cc.wy0 = calloc(grid->my + 1, sizeof(double));
  cc.wy1 = calloc(grid->my + 1, sizeof(double));
  for (size_t i = 1; i <= grid->mx; i++) {
    const size_t g = grid->is + i;
    cc.ix0[i] = g / r;
    cc.wx1[i] = (double)(g % r) / (double)r;
    cc.wx0[i] = 1.0 - cc.wx1[i];
  }
  for (size_t j = 1; j <= grid->my; j++) {
    const size_t g = grid->js + j;
    cc.jy0[j] = g / r;
    cc.wy1[j] = (double)(g % r) / (double)r;
    cc.wy0[j] = 1.0 - cc.wy1[j];
  }

  // ---------------------------------------------------------------------------
  // 1D Galerkin matrices K1 = J1^T T J1 and M1 = J1^T J1 (tridiagonal,
  // 1-based). Column I of J1 is nonzero only at fine g in ((I-1) r, (I+1) r),
  // and T only couples g to g -+ 1, so each entry is a short sum.
  // ---------------------------------------------------------------------------
  double* k_diag = calloc(m + 2, sizeof(double));
  double* k_off = calloc(m + 2, sizeof(double));
  double* m_diag = calloc(m + 2, sizeof(double));
  double* m_off = calloc(m + 2, sizeof(double));
  for (size_t I = 1; I <= m; I++) {
    for (size_t Ip = I; Ip <= I + 1 && Ip <= m; Ip++) {
      double k_sum = 0.0, m_sum = 0.0;
      for (size_t g = (I - 1) * r + 1; g < (I + 1) * r; g++) {
        const double jI = Hat(g, I, r);
        // (T J1)(g, Ip) = 2 J1(g) - J1(g-1) - J1(g+1); J1 is 0 at g = 0, N
        const double tj =
            2.0 * Hat(g, Ip, r) - Hat(g - 1, Ip, r) - Hat(g + 1, Ip, r);
        k_sum += jI * tj;
        m_sum += jI * Hat(g, Ip, r);
      }
      if (Ip == I) {
        k_diag[I] = k_sum;
        m_diag[I] = m_sum;
      } else {
        k_off[I] = k_sum;
        m_off[I] = m_sum;
      }
    }
  }

  // ---------------------------------------------------------------------------
  // Ac = (K1 (x) M1 + M1 (x) K1) / h^2 in band storage. Coarse unknown
  // k = (I-1) m + (J-1), like the fine ordering (I <-> x is the slow index).
  // ---------------------------------------------------------------------------
  const double inv_h2 = 1.0 / (grid->h * grid->h);
  const size_t bw = cc.bw, nc = cc.nc;
  cc.ac = calloc(nc * (bw + 1), sizeof(double));
  cc.chol = calloc(nc * (bw + 1), sizeof(double));
  for (size_t k = 0; k < nc; k++) {
    const size_t I = k / m + 1, J = k % m + 1;
    for (size_t d = 0; d <= bw && d <= k; d++) {
      const size_t l = k - d;
      const size_t Ip = l / m + 1, Jp = l % m + 1;
      *Band(cc.ac, bw, k, l) =
          inv_h2 * (Tri(k_diag, k_off, I, Ip) * Tri(m_diag, m_off, J, Jp) +
                    Tri(m_diag, m_off, I, Ip) * Tri(k_diag, k_off, J, Jp));
    }
  }
  free(k_diag);
  free(k_off);
  free(m_diag);
  free(m_off);

  // ---------------------------------------------------------------------------
  // banded Cholesky Ac = L L^T: L(k, l) for k - bw <= l <= k, about
  // nc bw^2 / 2 flops
  // ---------------------------------------------------------------------------
  for (size_t k = 0; k < nc; k++) {
    const size_t first = k > bw ? k - bw : 0;
    for (size_t l = first; l <= k; l++) {
      double s = BandAt(cc.ac, bw, k, l);
      for (size_t q = first; q < l; q++)
        s -= BandAt(cc.chol, bw, k, q) * BandAt(cc.chol, bw, l, q);
      if (l == k) {
        if (s <= 0.0) {
          if (grid->rank == 0)
            fprintf(stderr, "CreateCoarseCorrection: Ac is not SPD\n");
          MPI_Abort(grid->comm, 1);
        }
        *Band(cc.chol, bw, k, k) = sqrt(s);
      } else {
        *Band(cc.chol, bw, k, l) = s / BandAt(cc.chol, bw, l, l);
      }
    }
  }

  cc.padded = calloc((Nc + 1) * (Nc + 1), sizeof(double));
  cc.line = calloc(Nc + 1, sizeof(double));
  cc.packed = calloc(nc, sizeof(double));
  cc.t_setup = MPI_Wtime() - t_start;
  return cc;
}

void FreeCoarseCorrection(CoarseCorrection* cc) {
  free(cc->ac);
  free(cc->chol);
  free(cc->ix0);
  free(cc->wx0);
  free(cc->wx1);
  free(cc->jy0);
  free(cc->wy0);
  free(cc->wy1);
  free(cc->padded);
  free(cc->line);
  free(cc->packed);
  *cc = (CoarseCorrection){0};
}

void ResetCoarseTimers(CoarseCorrection* cc) {
  cc->t_coarse = 0.0;
  cc->t_allreduce = 0.0;
}

double CoarseMatrixEntry(const CoarseCorrection* cc, const size_t k,
                         const size_t l) {
  const size_t hi = k > l ? k : l, lo = k > l ? l : k;
  if (hi - lo > cc->bw) return 0.0;
  return BandAt(cc->ac, cc->bw, hi, lo);
}

void CoarseRestrict(CoarseCorrection* cc, const Vector* r, double* rc) {
  const Grid* grid = cc->grid;
  const size_t Nc = cc->Nc, row = Nc + 1, m = Nc - 1;
  double* c = cc->padded;
  double* t = cc->line;
  memset(c, 0, row * row * sizeof(double));

  // J^T = J1^T (x) J1^T, one direction at a time: restrict each fine row in
  // y to a line of Nc + 1 coarse values (2 flops per fine point), then add
  // that line, with its two x weights, to two coarse rows (O(Nc) per fine
  // row). Contributions to the boundary nodes 0 and Nc are dropped later.
  for (size_t i = 1; i <= grid->mx; i++) {
    memset(t, 0, row * sizeof(double));
    const double* ri = &r->data[GridIndex(grid, i, 0)];
    // Consecutive fine points share coarse nodes J0, J0 + 1 for r points in a
    // row; sum in registers and write out when J0 changes (adding into t[J0]
    // at every point makes each add wait for the previous store).
    size_t J_cur = cc->jy0[1];
    double s0 = 0.0, s1 = 0.0;
    for (size_t j = 1; j <= grid->my; j++) {
      const size_t J0 = cc->jy0[j];
      if (J0 != J_cur) {
        t[J_cur] += s0;
        t[J_cur + 1] += s1;
        s0 = s1 = 0.0;
        J_cur = J0;
      }
      s0 += cc->wy0[j] * ri[j];
      s1 += cc->wy1[j] * ri[j];
    }
    t[J_cur] += s0;
    t[J_cur + 1] += s1;
    double* c0 = &c[cc->ix0[i] * row];
    double* c1 = c0 + row;
    const double a0 = cc->wx0[i], a1 = cc->wx1[i];
    for (size_t J = 0; J <= Nc; J++) {
      c0[J] += a0 * t[J];
      c1[J] += a1 * t[J];
    }
  }

  // interior coarse nodes only, then sum over ranks
  for (size_t I = 1; I <= m; I++)
    for (size_t J = 1; J <= m; J++) rc[(I - 1) * m + (J - 1)] = c[I * row + J];
  const double t0 = MPI_Wtime();
  MPI_Allreduce(MPI_IN_PLACE, rc, (int)cc->nc, MPI_DOUBLE, MPI_SUM,
                grid->comm);
  cc->t_allreduce += MPI_Wtime() - t0;
}

void CoarseProlongAdd(CoarseCorrection* cc, const double* ec, Vector* z) {
  const Grid* grid = cc->grid;
  const size_t Nc = cc->Nc, row = Nc + 1, m = Nc - 1;
  double* c = cc->padded;

  // coarse values on the padded grid, zero on the boundary nodes
  memset(c, 0, row * row * sizeof(double));
  for (size_t I = 1; I <= m; I++)
    for (size_t J = 1; J <= m; J++) c[I * row + J] = ec[(I - 1) * m + (J - 1)];

  // J = J1 (x) J1, one direction at a time: interpolate the two coarse rows
  // around fine row i in x to a line (O(Nc) per fine row), then that line in
  // y to the fine points (4 flops per fine point, with the add).
  double* t = cc->line;
  for (size_t i = 1; i <= grid->mx; i++) {
    const double* c0 = &c[cc->ix0[i] * row];
    const double* c1 = c0 + row;
    const double a0 = cc->wx0[i], a1 = cc->wx1[i];
    for (size_t J = 0; J <= Nc; J++) t[J] = a0 * c0[J] + a1 * c1[J];
    double* zi = &z->data[GridIndex(grid, i, 0)];
    for (size_t j = 1; j <= grid->my; j++) {
      const size_t J0 = cc->jy0[j];
      zi[j] += cc->wy0[j] * t[J0] + cc->wy1[j] * t[J0 + 1];
    }
  }
}

void CoarseSolve(const CoarseCorrection* cc, double* v) {
  const size_t nc = cc->nc, bw = cc->bw;
  const double* L = cc->chol;
  // Both sweeps walk row k of L, which is contiguous in band storage:
  // L(k, k-d) = L[k * (bw+1) + d].
  //
  // L y = v, row by row: y_k = (v_k - sum_{q<k} L(k,q) y_q) / L(k,k). The sum
  // is a dot product; four partial sums keep the adds from waiting on each
  // other (see GridLocalDot).
  for (size_t k = 0; k < nc; k++) {
    const double* Lk = &L[k * (bw + 1)];
    const size_t n = k < bw ? k : bw;  // entries left of the diagonal
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    size_t d = 1;
    for (; d + 3 <= n; d += 4) {
      s0 += Lk[d] * v[k - d];
      s1 += Lk[d + 1] * v[k - d - 1];
      s2 += Lk[d + 2] * v[k - d - 2];
      s3 += Lk[d + 3] * v[k - d - 3];
    }
    for (; d <= n; d++) s0 += Lk[d] * v[k - d];
    v[k] = (v[k] - ((s0 + s1) + (s2 + s3))) / Lk[0];
  }
  // L^T x = y, column-oriented: once x_k is known, remove its contribution
  // L(k,q) x_k from every earlier q, again along row k of L (an axpy, no
  // reduction).
  for (size_t k = nc; k-- > 0;) {
    const double* Lk = &L[k * (bw + 1)];
    const size_t n = k < bw ? k : bw;
    v[k] /= Lk[0];
    const double xk = v[k];
    for (size_t d = 1; d <= n; d++) v[k - d] -= Lk[d] * xk;
  }
}

double CoarseSolveFlops(const CoarseCorrection* cc) {
  return 4.0 * (double)cc->nc * (double)cc->bw;
}

void ApplyCoarseCorrection(Vector* z, Vector* r, void* ctx) {
  CoarseCorrection* cc = ctx;
  ApplyJacobi(z, r, cc->grid);  // z = D^{-1} r
  const double t0 = MPI_Wtime();
  CoarseRestrict(cc, r, cc->packed);       // J^T r, on every rank
  CoarseSolve(cc, cc->packed);             // Ac^{-1} J^T r
  CoarseProlongAdd(cc, cc->packed, z);     // z += J Ac^{-1} J^T r
  cc->t_coarse += MPI_Wtime() - t0;
}
