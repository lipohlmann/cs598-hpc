// HW5 driver. Usage:
//
//   mpirun -np P ./hw5 [check] [-v]
//       Q2 correctness: solve one problem with SerialJacobi (rank 0), MPIJacobi
//       and MPIJacobiMatrixFree, and compare iteration counts and solutions.
//       -v prints every residual.
//
//   ./hw5 kappa [csv]                        (one rank)
//       Q1: iterations k for d digits (relative tolerance 10^-d) against the
//       condition number kappa, plus solver and discretization errors.
//       Writes csv (default results/kappa.csv).
//
//   mpirun -np P ./hw5 scaling N iters reps csv
//       Q2 timing: MPIJacobiMatrixFree for exactly `iters` iterations, best of
//       `reps` runs. Rank 0 appends one row to csv.

#include <math.h>
#include <mpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jacobi.h"
#include "matrix.h"
#include "mpi_jacobi.h"
#include "poisson.h"
#include "serial_jacobi.h"
#include "vector.h"

static const double kPi = 3.14159265358979323846;

// max_i |a_i - b_i|
static double MaxAbsDiff(const Vector* a, const Vector* b) {
  double max_diff = 0.0;
  for (size_t i = 0; i < a->size; i++)
    max_diff = fmax(max_diff, fabs(a->data[i] - b->data[i]));
  return max_diff;
}

// ---------------------------------------------------------------------------
// check: all three solvers on one problem
// ---------------------------------------------------------------------------
static int RunCheck(const int verbose) {
  int world_rank, world_size;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  // -------------------------------------------------------------------------
  // user-set stuff here! ----------------------------------------------------
  // -------------------------------------------------------------------------
  const size_t N = 11;
  const double L = 1.0;
  const int boundary_flag = 2;
  JacobiOptions opts = {
      .tol = 1e-8, .max_iters = 100000, .verbose = verbose, .gather = 1};
  // -------------------------------------------------------------------------

  // serial reference solve: rank 0 only, otherwise every rank prints it
  Vector x_serial = {0};
  JacobiStats s_serial = {0}, s_mpi = {0}, s_mf = {0};
  if (world_rank == 0) {
    if (verbose) printf("--- SerialJacobi ---\n");
    Matrix A = CreatePoissonMatrix(N, L);
    Vector b = CreateBoundaryVector(N, L, boundary_flag);
    x_serial = SerialJacobi(&A, &b, opts, &s_serial);
    free_matrix(&A);
    free_vector(&b);
  }

  if (verbose && world_rank == 0) printf("--- MPIJacobi ---\n");
  Vector x_mpi = MPIJacobi(N, L, boundary_flag, opts, &s_mpi);

  if (verbose && world_rank == 0) printf("--- MPIJacobiMatrixFree ---\n");
  Vector x_mf = MPIJacobiMatrixFree(N, L, boundary_flag, opts, &s_mf);

  if (world_rank == 0) {
    printf("N = %zu, boundary %d, tol = %.1e (relative), %d ranks\n", N,
           boundary_flag, opts.tol, world_size);
    printf("  %-20s %6s  %-12s %s\n", "solver", "iters", "||r||/||b||",
           "max |x - x_serial|");
    printf("  %-20s %6d  %-12.4e %s\n", "SerialJacobi", s_serial.iterations,
           s_serial.residual_norm / s_serial.initial_residual, "-");
    printf("  %-20s %6d  %-12.4e %.4e\n", "MPIJacobi", s_mpi.iterations,
           s_mpi.residual_norm / s_mpi.initial_residual,
           MaxAbsDiff(&x_serial, &x_mpi));
    printf("  %-20s %6d  %-12.4e %.4e\n", "MPIJacobiMatrixFree",
           s_mf.iterations, s_mf.residual_norm / s_mf.initial_residual,
           MaxAbsDiff(&x_serial, &x_mf));
    free_vector(&x_serial);
  }
  free_vector(&x_mpi);
  free_vector(&x_mf);
  return 0;
}

// ---------------------------------------------------------------------------
// kappa (Q1): k against d * kappa
// ---------------------------------------------------------------------------
// Eigenvalues of A are (4/h^2)(sin^2(p pi/(2N)) + sin^2(q pi/(2N))), p, q =
// 1..N-1, so kappa = lambda_max / lambda_min = cot^2(pi/(2N)) ~ 4 N^2 / pi^2.
// Jacobi's error shrinks by rho = cos(pi/N) per iteration, so d digits take
// k ~ d ln(10) / (1 - rho) ~ (ln(10)/2) d kappa ~ 1.15 d kappa.
//
// Accuracy is measured two ways, against x* (the exact solution of A x = b,
// approximated by a tight 1e-12 solve):
//   solver_err = ||x_k - x*||_2 / ||x*||_2      (the iterative solver)
//   disc_err   = max |x* - u_e|                 (the finite differences,
//   O(h^2))
static int RunKappa(const char* csv_path) {
  int world_size;
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);
  if (world_size != 1) {
    fprintf(stderr, "kappa mode runs on one rank\n");
    return 1;
  }
  FILE* csv = fopen(csv_path, "w");
  if (csv == NULL) {
    fprintf(stderr, "cannot open %s (does its directory exist?)\n", csv_path);
    return 1;
  }
  fprintf(csv, "N,d,kappa,k,ratio,solver,solver_err,disc_err\n");

  const double L = 1.0;
  const int boundary_flag = 2;  // u_e = sin(2x) exp(-2y)
  const size_t Ns[] = {8, 16, 32, 64, 128, 256};
  const size_t dense_max_N = 64;  // dense A is (N-1)^4 doubles: 126 MB at 64
  const int ds[] = {2, 4, 6, 8};

  for (size_t a = 0; a < sizeof(Ns) / sizeof(Ns[0]); a++) {
    const size_t N = Ns[a];
    const size_t M = N - 1;
    const double h = L / (double)N;
    const double kappa = 1.0 / pow(tan(kPi / (2.0 * N)), 2.0);
    const int use_dense = N <= dense_max_N;

    // reference solution x* and its discretization error
    JacobiOptions tight = {.tol = 1e-12, .max_iters = 10000000, .gather = 1};
    Vector x_star = MPIJacobiMatrixFree(N, L, boundary_flag, tight, NULL);
    double disc_err = 0.0;
    for (size_t i = 0; i < M; i++)
      for (size_t j = 0; j < M; j++) {
        const double u_e = EvaluateBoundary(h * (i + 1), h * (j + 1), 2);
        disc_err = fmax(disc_err, fabs(x_star.data[FlatIndex(M, i, j)] - u_e));
      }
    const double x_star_norm = sqrt(dot(&x_star, &x_star));

    Matrix A = {0};
    Vector b = {0};
    if (use_dense) {
      A = CreatePoissonMatrix(N, L);
      b = CreateBoundaryVector(N, L, boundary_flag);
    }

    for (size_t c = 0; c < sizeof(ds) / sizeof(ds[0]); c++) {
      const int d = ds[c];
      JacobiOptions opts = {
          .tol = pow(10.0, -d), .max_iters = 10000000, .gather = 1};
      JacobiStats stats;
      Vector x = use_dense
                     ? SerialJacobi(&A, &b, opts, &stats)
                     : MPIJacobiMatrixFree(N, L, boundary_flag, opts, &stats);

      double err_sqrd = 0.0;
      for (size_t i = 0; i < x.size; i++)
        err_sqrd += pow(x.data[i] - x_star.data[i], 2.0);
      const double solver_err = sqrt(err_sqrd) / x_star_norm;
      const double ratio = stats.iterations / (d * kappa);

      fprintf(csv, "%zu,%d,%.6e,%d,%.6f,%s,%.6e,%.6e\n", N, d, kappa,
              stats.iterations, ratio, use_dense ? "dense" : "matrix-free",
              solver_err, disc_err);
      fflush(csv);
      printf(
          "N = %4zu  d = %d  kappa = %10.2f  k = %7d  k/(d kappa) = %.4f  "
          "solver_err = %.2e  disc_err = %.2e\n",
          N, d, kappa, stats.iterations, ratio, solver_err, disc_err);
      fflush(stdout);
      free_vector(&x);
    }
    free_vector(&x_star);
    if (use_dense) {
      free_matrix(&A);
      free_vector(&b);
    }
  }
  fclose(csv);
  return 0;
}

// ---------------------------------------------------------------------------
// scaling (Q2): fixed-iteration timings of MPIJacobiMatrixFree
// ---------------------------------------------------------------------------
// The iteration count to converge grows like N^2, so timings use a fixed
// number of iterations: they then measure the cost per iteration, which is
// what parallel efficiency is about. Flops: 4 per point for the update and 4
// for the residual, so 8 (N-1)^2 per iteration.
static int RunScaling(const size_t N, const int iters, const int reps,
                      const char* csv_path) {
  int world_rank, world_size;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  JacobiOptions opts = {.tol = 0.0, .max_iters = iters, .gather = 0};
  JacobiStats best = {0};
  for (int r = 0; r < reps; r++) {
    JacobiStats stats;
    Vector x = MPIJacobiMatrixFree(N, 1.0, 2, opts, &stats);
    free_vector(&x);
    if (r == 0 || stats.t_solve < best.t_solve) best = stats;
  }

  if (world_rank == 0) {
    FILE* csv = fopen(csv_path, "a");
    if (csv == NULL) {
      fprintf(stderr, "cannot open %s\n", csv_path);
      return 1;
    }
    if (ftell(csv) == 0)
      fprintf(csv,
              "P,N,n,n_per_P,iters,t_solve,t_exchange,t_allreduce,"
              "gflops\n");
    const double n = (double)N * (double)N;  // n = N^2, as in the assignment
    const double flops = 8.0 * (double)(N - 1) * (double)(N - 1) * iters;
    const double gflops = flops / best.t_solve / 1e9;
    fprintf(csv, "%d,%zu,%.0f,%.6e,%d,%.6e,%.6e,%.6e,%.4f\n", world_size, N, n,
            n / world_size, iters, best.t_solve, best.t_exchange,
            best.t_allreduce, gflops);
    fclose(csv);
    printf(
        "P = %3d  N = %5zu  iters = %6d  t = %.4e s  (exchange %.2e, "
        "allreduce %.2e)  %.3f GFLOPS\n",
        world_size, N, iters, best.t_solve, best.t_exchange, best.t_allreduce,
        gflops);
  }
  return 0;
}

int main(int argc, char* argv[]) {
  MPI_Init(&argc, &argv);
  int world_rank;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);

  const char* mode = argc > 1 ? argv[1] : "check";
  int status = 0;
  if (strcmp(mode, "check") == 0 || strcmp(mode, "-v") == 0) {
    const int verbose = (argc > 1 && strcmp(argv[argc - 1], "-v") == 0);
    status = RunCheck(verbose);
  } else if (strcmp(mode, "kappa") == 0) {
    status = RunKappa(argc > 2 ? argv[2] : "results/kappa.csv");
  } else if (strcmp(mode, "scaling") == 0 && argc == 6) {
    status = RunScaling((size_t)atol(argv[2]), atoi(argv[3]), atoi(argv[4]),
                        argv[5]);
  } else {
    if (world_rank == 0)
      fprintf(stderr,
              "usage: %s [check] [-v]\n"
              "       %s kappa [csv]\n"
              "       %s scaling N iters reps csv\n",
              argv[0], argv[0], argv[0]);
    status = 1;
  }

  MPI_Finalize();
  return status;
}
