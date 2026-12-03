#include "schwarz.h"

#include <math.h>

#include "gather_scatter.h"
#include "kronecker.h"

// Eigen-decomposition of the dense symmetric n x n matrix a (row-major,
// destroyed) by the cyclic Jacobi method: a = Q diag(lambda) Q^T. Column j of
// q (row-major) is the eigenvector of lambda[j]. Accurate to machine precision
// and plenty fast for the n <= ~30 of a spectral element.
static void symmetric_eigen(const size_t n, double* a, double* lambda,
                            double* q) {
  for (size_t i = 0; i < n * n; i++) q[i] = 0.0;
  for (size_t i = 0; i < n; i++) q[i * n + i] = 1.0;

  double norm = 0.0;
  for (size_t i = 0; i < n * n; i++) norm += a[i] * a[i];

  for (int sweep = 0; sweep < 100; sweep++) {
    double off = 0.0;
    for (size_t p = 0; p < n; p++)
      for (size_t r = p + 1; r < n; r++) off += a[p * n + r] * a[p * n + r];
    if (off <= 1e-32 * norm) break;

    for (size_t p = 0; p < n; p++)
      for (size_t r = p + 1; r < n; r++) {
        const double apr = a[p * n + r];
        if (apr == 0.0) continue;
        // rotation J (J_pp = J_rr = c, J_pr = s, J_rp = -s) zeroing a_pr
        const double theta = (a[r * n + r] - a[p * n + p]) / (2.0 * apr);
        const double t = (theta >= 0.0 ? 1.0 : -1.0) /
                         (fabs(theta) + sqrt(theta * theta + 1.0));
        const double c = 1.0 / sqrt(t * t + 1.0);
        const double s = t * c;
        for (size_t k = 0; k < n; k++) {  // a <- a J (columns p, r)
          const double akp = a[k * n + p], akr = a[k * n + r];
          a[k * n + p] = c * akp - s * akr;
          a[k * n + r] = s * akp + c * akr;
        }
        for (size_t k = 0; k < n; k++) {  // a <- J^T a (rows p, r)
          const double apk = a[p * n + k], ark = a[r * n + k];
          a[p * n + k] = c * apk - s * ark;
          a[r * n + k] = s * apk + c * ark;
        }
        for (size_t k = 0; k < n; k++) {  // q <- q J
          const double qkp = q[k * n + p], qkr = q[k * n + r];
          q[k * n + p] = c * qkp - s * qkr;
          q[k * n + r] = s * qkp + c * qkr;
        }
      }
  }
  for (size_t i = 0; i < n; i++) lambda[i] = a[i * n + i];
}

// The 1D matrices of one direction's block, for one variant: the element
// matrices K (dense) and M (diagonal) plus the neighbouring element's corner
// entry at each end shared with a neighbour (on a uniform mesh the neighbour's
// matrices are the same, and K[n-1][n-1] = K[0][0], M[n-1] = M[0]). Ends on
// the Dirichlet boundary are dropped from the eigenproblem.
//
// Solves K~ s = lambda M~ s on the remaining m nodes, normalized so that
// S^T M~ S = I: with B = M~^{-1/2} K~ M~^{-1/2} = Q Lambda Q^T,
// S = M~^{-1/2} Q. S is returned n x n with zero rows at dropped nodes and
// zero columns (and lambda = 0) for the n - m missing modes.
static void block_eigen_1d(const Matrix* K, const Matrix* M, const int variant,
                           Matrix* S, Matrix* ST, double* lambda) {
  const size_t n = K->n_rows;
  const int low_dirichlet = variant == SCHWARZ_LOW || variant == SCHWARZ_BOTH;
  const int high_dirichlet = variant == SCHWARZ_HIGH || variant == SCHWARZ_BOTH;
  const size_t first = low_dirichlet ? 1 : 0;
  const size_t last = high_dirichlet ? n - 2 : n - 1;  // inclusive
  // n >= 2, but with n == 2 and both ends Dirichlet nothing is left
  const size_t m = last + 1 > first ? last + 1 - first : 0;

  *S = create_matrix(n, n, 0);
  *ST = create_matrix(n, n, 0);
  for (size_t i = 0; i < n; i++) lambda[i] = 0.0;
  if (m == 0) return;

  // assembled 1D matrices on nodes first..last
  double* kt = malloc(n * n * sizeof(*kt));
  double* mt = malloc(n * sizeof(*mt));
  for (size_t i = 0; i < n * n; i++) kt[i] = K->data[i];
  for (size_t i = 0; i < n; i++) mt[i] = M->data[i];
  if (!low_dirichlet) {  // neighbour below shares node 0 (its node n-1)
    kt[0] += K->data[(n - 1) * n + (n - 1)];
    mt[0] += M->data[n - 1];
  }
  if (!high_dirichlet) {  // neighbour above shares node n-1 (its node 0)
    kt[(n - 1) * n + (n - 1)] += K->data[0];
    mt[n - 1] += M->data[0];
  }

  double* b = malloc(m * m * sizeof(*b));
  double* q = malloc(m * m * sizeof(*q));
  for (size_t i = 0; i < m; i++)
    for (size_t j = 0; j < m; j++) {
      const size_t gi = first + i, gj = first + j;
      b[i * m + j] = kt[gi * n + gj] / sqrt(mt[gi] * mt[gj]);
    }
  symmetric_eigen(m, b, lambda, q);

  for (size_t i = 0; i < m; i++) {
    const size_t gi = first + i;
    const double scale = 1.0 / sqrt(mt[gi]);
    for (size_t j = 0; j < m; j++) {
      S->data[gi * n + j] = scale * q[i * m + j];
      ST->data[j * n + gi] = S->data[gi * n + j];
    }
  }
  free(kt);
  free(mt);
  free(b);
  free(q);
}

// y = (Az (x) Ay (x) Ax) u for dense row-major n x n matrices, x fastest.
// u and y must not alias t.
static void tensor_apply(const size_t n, const double* restrict ax,
                         const double* restrict ay, const double* restrict az,
                         const double* restrict u, double* restrict y,
                         double* restrict t) {
  const size_t n2 = n * n, n3 = n2 * n;

  // x: y[i,j,k] = sum_p ax[i,p] u[p,j,k]
  for (size_t k = 0; k < n; k++)
    for (size_t j = 0; j < n; j++) {
      const double* restrict u_line = u + j * n + k * n2;
      double* restrict y_line = y + j * n + k * n2;
      for (size_t i = 0; i < n; i++) {
        double sum = 0.0;
        for (size_t p = 0; p < n; p++) sum += ax[i * n + p] * u_line[p];
        y_line[i] = sum;
      }
    }

  // y: t[i,j,k] = sum_p ay[j,p] y[i,p,k]
  for (size_t m = 0; m < n3; m++) t[m] = 0.0;
  for (size_t k = 0; k < n; k++)
    for (size_t j = 0; j < n; j++) {
      double* restrict t_line = t + j * n + k * n2;
      for (size_t p = 0; p < n; p++) {
        const double a = ay[j * n + p];
        const double* restrict y_line = y + p * n + k * n2;
        for (size_t i = 0; i < n; i++) t_line[i] += a * y_line[i];
      }
    }

  // z: y[i,j,k] = sum_p az[k,p] t[i,j,p]
  for (size_t m = 0; m < n3; m++) y[m] = 0.0;
  for (size_t k = 0; k < n; k++)
    for (size_t p = 0; p < n; p++) {
      const double a = az[k * n + p];
      const double* restrict t_plane = t + p * n2;
      double* restrict y_plane = y + k * n2;
      for (size_t m = 0; m < n2; m++) y_plane[m] += a * t_plane[m];
    }
}

// variant of an element whose index along one direction is ie of ex
static int element_variant(const size_t ie, const size_t ex) {
  const int low = ie == 0, high = ie == ex - 1;
  if (low && high) return SCHWARZ_BOTH;
  if (low) return SCHWARZ_LOW;
  if (high) return SCHWARZ_HIGH;
  return SCHWARZ_INTERIOR;
}

SchwarzPrecond create_schwarz(const Operator* op, const Mesh* mesh) {
  const size_t n = op->n;
  const size_t n3 = n * n * n;
  const Matrix* K[3] = {&op->Kx, &op->Ky, &op->Kz};
  const Matrix* M[3] = {&op->Mx, &op->My, &op->Mz};

  SchwarzPrecond pc;
  pc.op = op;
  pc.n = n;

  // 1D eigenpairs for every direction and variant
  double* lambda = malloc(3 * SCHWARZ_N_VARIANTS * n * sizeof(*lambda));
  for (int d = 0; d < 3; d++)
    for (int v = 0; v < SCHWARZ_N_VARIANTS; v++)
      block_eigen_1d(K[d], M[d], v, &pc.S[d][v], &pc.ST[d][v],
                     lambda + (d * SCHWARZ_N_VARIANTS + v) * n);

  // D = Lambda_x (+) Lambda_y (+) Lambda_z + I for every combination. K~ is
  // positive semidefinite, so every entry is >= 1. Entries of missing modes
  // are multiplied by zero columns of S, so their value does not matter.
  for (int vz = 0; vz < SCHWARZ_N_VARIANTS; vz++)
    for (int vy = 0; vy < SCHWARZ_N_VARIANTS; vy++)
      for (int vx = 0; vx < SCHWARZ_N_VARIANTS; vx++) {
        const double* lx = lambda + (0 * SCHWARZ_N_VARIANTS + vx) * n;
        const double* ly = lambda + (1 * SCHWARZ_N_VARIANTS + vy) * n;
        const double* lz = lambda + (2 * SCHWARZ_N_VARIANTS + vz) * n;
        const int combo =
            vx + SCHWARZ_N_VARIANTS * (vy + SCHWARZ_N_VARIANTS * vz);
        Vector* inv_D = &pc.inv_D[combo];
        *inv_D = create_vector(n3);
        for (size_t k = 0; k < n; k++)
          for (size_t j = 0; j < n; j++)
            for (size_t i = 0; i < n; i++)
              inv_D->data[FlatIndex(i, j, k, n)] =
                  1.0 / (lx[i] + ly[j] + lz[k] + 1.0);
      }
  free(lambda);

  // variant combination of each local element
  const size_t ex = mesh->nx - 1, ey = mesh->ny - 1, ez = mesh->nz - 1;
  pc.variant = malloc((op->n_elements + 1) * sizeof(*pc.variant));
  for (size_t le = 0; le < op->n_elements; le++) {
    const size_t e = op->element_ids[le];
    const size_t ie = e % ex, je = (e / ex) % ey, ke = e / (ex * ey);
    const int vx = element_variant(ie, ex);
    const int vy = element_variant(je, ey);
    const int vz = element_variant(ke, ez);
    pc.variant[le] = (unsigned char)(vx + SCHWARZ_N_VARIANTS *
                                              (vy + SCHWARZ_N_VARIANTS * vz));
  }

  pc.work1 = create_vector(n3);
  pc.work2 = create_vector(n3);
  return pc;
}

void schwarz_local_solve(SchwarzPrecond* pc, const size_t combo,
                              const double* f, double* u) {
  const size_t n = pc->n;
  const size_t n3 = n * n * n;
  const size_t vx = combo % SCHWARZ_N_VARIANTS;
  const size_t vy = (combo / SCHWARZ_N_VARIANTS) % SCHWARZ_N_VARIANTS;
  const size_t vz = combo / (SCHWARZ_N_VARIANTS * SCHWARZ_N_VARIANTS);
  double* w1 = pc->work1.data;
  double* w2 = pc->work2.data;
  const double* inv_D = pc->inv_D[combo].data;

  // w1 = S^T f
  tensor_apply(n, pc->ST[0][vx].data, pc->ST[1][vy].data, pc->ST[2][vz].data,
               f, w1, w2);
  // w1 = D^{-1} S^T f
  for (size_t m = 0; m < n3; m++) w1[m] *= inv_D[m];
  // u = S D^{-1} S^T f
  tensor_apply(n, pc->S[0][vx].data, pc->S[1][vy].data, pc->S[2][vz].data, w1,
               u, w2);
}

void apply_schwarz(Vector* z, const Vector* r, void* ctx) {
  SchwarzPrecond* pc = ctx;
  const Operator* op = pc->op;
  const size_t n3 = pc->n * pc->n * pc->n;

  // 1. independent block solves, one element at a time
  for (size_t e = 0; e < op->n_elements; e++)
    schwarz_local_solve(pc, pc->variant[e], r->data + e * n3,
                             z->data + e * n3);

  // 2. sum the overlapping block solutions at shared nodes, then average
  direct_stiffness_sum(z, op->gsh);
  for (size_t i = 0; i < z->size; i++)
    z->data[i] *= op->inv_mult.data[i] * op->mask.data[i];
}

void free_schwarz(SchwarzPrecond* pc) {
  for (int d = 0; d < 3; d++)
    for (int v = 0; v < SCHWARZ_N_VARIANTS; v++) {
      free_matrix(&pc->S[d][v]);
      free_matrix(&pc->ST[d][v]);
    }
  for (int c = 0; c < SCHWARZ_N_COMBOS; c++)
    free_vector(&pc->inv_D[c]);
  free(pc->variant);
  pc->variant = NULL;
  free_vector(&pc->work1);
  free_vector(&pc->work2);
  pc->op = NULL;
}
