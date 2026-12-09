// HW5 driver. Usage:
//
//   mpirun -np P ./hw5 [check] [-v]
//       Q2/Q3 correctness: solve one problem with SerialJacobi (rank 0),
//       MPIJacobi, MPIJacobiMatrixFree and MPIPCG (no and Jacobi
//       preconditioner), and compare iteration counts and solutions.
//       Q4: then compare PCG with the coarse-grid correction, for several Nc,
//       against Jacobi PCG on a second problem. -v prints every residual.
//
//   ./hw5 kappa [csv]                        (one rank)
//       Q1: iterations k for d digits (relative tolerance 10^-d) against the
//       condition number kappa, plus solver and discretization errors.
//       Writes csv (default results/kappa.csv).
//
//   mpirun -np P ./hw5 pcg-kappa [csv]
//       Q3: iterations k of Jacobi-preconditioned CG for d digits against
//       d sqrt(kappa), plus solver and discretization errors. Any P.
//       Writes csv (default results/kappa_pcg.csv).
//
//   mpirun -np P ./hw5 coarse-study [csv]
//       Q4: iterations and time to 1e-8 of PCG with the coarse-grid
//       correction for several N and Nc, against Jacobi PCG. Any P.
//       Writes csv (default results/coarse.csv).
//
//   mpirun -np P ./hw5 scaling [solver] N iters reps csv
//       Q2-Q4 timing: `solver` (jacobi, the default, cg, pcg, or coarse<Nc>
//       such as coarse32 for PCG with the coarse-grid correction) for exactly
//       `iters` iterations, best of `reps` runs. Rank 0 appends one row to
//       csv.

#include <math.h>
#include <mpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coarse.h"
#include "jacobi.h"
#include "matrix.h"
#include "mpi_jacobi.h"
#include "pcg.h"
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

  JacobiStats s_cg = {0}, s_pcg = {0};
  if (verbose && world_rank == 0) printf("--- MPIPCG, no preconditioner ---\n");
  const PrecondOptions none = {.type = kPrecondNone};
  const PrecondOptions jacobi = {.type = kPrecondJacobi};
  Vector x_cg = MPIPCG(N, L, boundary_flag, none, opts, &s_cg);
  if (verbose && world_rank == 0) printf("--- MPIPCG, Jacobi ---\n");
  Vector x_pcg = MPIPCG(N, L, boundary_flag, jacobi, opts, &s_pcg);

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
    printf("  %-20s %6d  %-12.4e %.4e\n", "MPIPCG (none)", s_cg.iterations,
           s_cg.residual_norm / s_cg.initial_residual,
           MaxAbsDiff(&x_serial, &x_cg));
    printf("  %-20s %6d  %-12.4e %.4e\n", "MPIPCG (jacobi)", s_pcg.iterations,
           s_pcg.residual_norm / s_pcg.initial_residual,
           MaxAbsDiff(&x_serial, &x_pcg));
    printf("  max |x_pcg - x_cg| = %.4e (D = (4/h^2) I, so these should agree)\n",
           MaxAbsDiff(&x_cg, &x_pcg));
    free_vector(&x_serial);
  }
  free_vector(&x_mpi);
  free_vector(&x_mf);
  free_vector(&x_cg);
  free_vector(&x_pcg);

  // Q4: the coarse-grid correction needs N % Nc == 0, so a second problem.
  // Nc = N makes J the identity and Ac = A, so M^{-1} A = I + D^{-1} A, with
  // eigenvalues in [1, 3) (those of D^{-1} A lie in (0, 2)): kappa < 3, and
  // the CG bound gives ln(2e8) / ln((sqrt(3)+1)/(sqrt(3)-1)) ~ 14.6
  // iterations for 1e-8, whatever N. (The correction is additive, not exact.)
  const size_t Nq = 32;
  const size_t Ncs[] = {2, 4, 8, 16, 32};
  Vector x_ref = MPIPCG(Nq, L, boundary_flag, jacobi, opts, &s_pcg);
  if (world_rank == 0) {
    printf("\nCoarse-grid correction: N = %zu, tol = %.1e, %d ranks\n", Nq,
           opts.tol, world_size);
    printf("  %-20s %6s  %-12s %s\n", "preconditioner", "iters",
           "||r||/||b||", "max |x - x_pcg|");
    printf("  %-20s %6d  %-12.4e %s\n", "jacobi", s_pcg.iterations,
           s_pcg.residual_norm / s_pcg.initial_residual, "-");
  }
  for (size_t c = 0; c < sizeof(Ncs) / sizeof(Ncs[0]); c++) {
    const PrecondOptions coarse = {.type = kPrecondCoarse,
                                   .coarse_N = Ncs[c]};
    JacobiStats s_c;
    Vector x_c = MPIPCG(Nq, L, boundary_flag, coarse, opts, &s_c);
    if (world_rank == 0) {
      char name[32];
      snprintf(name, sizeof(name), "coarse, Nc = %zu", Ncs[c]);
      printf("  %-20s %6d  %-12.4e %.4e\n", name, s_c.iterations,
             s_c.residual_norm / s_c.initial_residual,
             MaxAbsDiff(&x_ref, &x_c));
    }
    free_vector(&x_c);
  }
  free_vector(&x_ref);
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
// pcg-kappa (Q3): k against d * sqrt(kappa)
// ---------------------------------------------------------------------------
// CG's error in the A-norm shrinks at least by 2 ((sqrt(kappa) - 1) /
// (sqrt(kappa) + 1))^k, so d digits take k ~ (ln(10)/2) d sqrt(kappa)
// ~ 1.15 d sqrt(kappa) for large kappa (an upper bound, and the stopping test
// here is on the residual, not the A-norm error). D = (4/h^2) I, so the Jacobi
// preconditioner does not change kappa. Errors as in RunKappa, with x* from a
// 1e-12 PCG solve.
static int RunPCGKappa(const char* csv_path) {
  int world_rank;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);
  FILE* csv = NULL;
  if (world_rank == 0) {
    csv = fopen(csv_path, "w");
    if (csv == NULL)
      fprintf(stderr, "cannot open %s (does its directory exist?)\n",
              csv_path);
  }
  int ok = (world_rank != 0 || csv != NULL);
  MPI_Bcast(&ok, 1, MPI_INT, 0, MPI_COMM_WORLD);
  if (!ok) return 1;
  if (csv != NULL)
    fprintf(csv, "N,d,kappa,sqrt_kappa,k,ratio,solver_err,disc_err\n");

  const double L = 1.0;
  const int boundary_flag = 2;  // u_e = sin(2x) exp(-2y)
  const size_t Ns[] = {8, 16, 32, 64, 128, 256, 512, 1024};
  const int ds[] = {2, 4, 6, 8};

  for (size_t a = 0; a < sizeof(Ns) / sizeof(Ns[0]); a++) {
    const size_t N = Ns[a];
    const size_t M = N - 1;
    const double h = L / (double)N;
    const double kappa = 1.0 / pow(tan(kPi / (2.0 * N)), 2.0);

    // reference solution x* and its discretization error
    JacobiOptions tight = {.tol = 1e-12, .max_iters = 1000000, .gather = 1};
    const PrecondOptions jacobi = {.type = kPrecondJacobi};
    Vector x_star = MPIPCG(N, L, boundary_flag, jacobi, tight, NULL);
    double disc_err = 0.0;
    for (size_t i = 0; i < M; i++)
      for (size_t j = 0; j < M; j++) {
        const double u_e = EvaluateBoundary(h * (i + 1), h * (j + 1), 2);
        disc_err = fmax(disc_err, fabs(x_star.data[FlatIndex(M, i, j)] - u_e));
      }
    const double x_star_norm = sqrt(dot(&x_star, &x_star));

    for (size_t c = 0; c < sizeof(ds) / sizeof(ds[0]); c++) {
      const int d = ds[c];
      JacobiOptions opts = {
          .tol = pow(10.0, -d), .max_iters = 1000000, .gather = 1};
      JacobiStats stats;
      Vector x = MPIPCG(N, L, boundary_flag, jacobi, opts, &stats);

      double err_sqrd = 0.0;
      for (size_t i = 0; i < x.size; i++)
        err_sqrd += pow(x.data[i] - x_star.data[i], 2.0);
      const double solver_err = sqrt(err_sqrd) / x_star_norm;
      const double ratio = stats.iterations / (d * sqrt(kappa));

      if (world_rank == 0) {
        fprintf(csv, "%zu,%d,%.6e,%.6e,%d,%.6f,%.6e,%.6e\n", N, d, kappa,
                sqrt(kappa), stats.iterations, ratio, solver_err, disc_err);
        fflush(csv);
        printf(
            "N = %4zu  d = %d  sqrt(kappa) = %8.2f  k = %5d  "
            "k/(d sqrt(kappa)) = %.4f  solver_err = %.2e  disc_err = %.2e\n",
            N, d, sqrt(kappa), stats.iterations, ratio, solver_err, disc_err);
        fflush(stdout);
      }
      free_vector(&x);
    }
    free_vector(&x_star);
  }
  if (csv != NULL) fclose(csv);
  return 0;
}

// ---------------------------------------------------------------------------
// coarse-study (Q4): what the coarse-grid correction buys
// ---------------------------------------------------------------------------
// For each N, solve to a relative residual of 1e-8 with Jacobi PCG (Nc = 0 in
// the csv) and with the coarse-grid correction for Nc = 4, 8, ..., up to
// min(128, N/2). Records iterations, the time to solution, and the share of
// the coarse part, so both "fewer iterations" and "dearer iterations" show.
// Theory for this two-level method: kappa(M^{-1} A) = O((H/h)^2), so the
// iteration count should depend on H/h = N/Nc rather than on N.
static int RunCoarseStudy(const char* csv_path) {
  int world_rank, world_size;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);
  FILE* csv = NULL;
  if (world_rank == 0) {
    csv = fopen(csv_path, "w");
    if (csv == NULL)
      fprintf(stderr, "cannot open %s (does its directory exist?)\n",
              csv_path);
  }
  int ok = (world_rank != 0 || csv != NULL);
  MPI_Bcast(&ok, 1, MPI_INT, 0, MPI_COMM_WORLD);
  if (!ok) return 1;
  if (csv != NULL)
    fprintf(csv,
            "P,N,Nc,H_over_h,iters,t_setup,t_solve,t_per_iter,t_coarse,"
            "t_coarse_allreduce,coarse_frac,max_diff\n");

  const double L = 1.0;
  const int boundary_flag = 2;
  const size_t Ns[] = {64, 128, 256, 512, 1024};
  const size_t Ncs[] = {0, 4, 8, 16, 32, 64, 128};  // 0: Jacobi PCG
  const JacobiOptions opts = {.tol = 1e-8, .max_iters = 1000000, .gather = 1};

  for (size_t a = 0; a < sizeof(Ns) / sizeof(Ns[0]); a++) {
    const size_t N = Ns[a];
    Vector x_ref = {0};
    for (size_t c = 0; c < sizeof(Ncs) / sizeof(Ncs[0]); c++) {
      const size_t Nc = Ncs[c];
      if (Nc > N / 2) continue;
      const PrecondOptions precond = {
          .type = Nc == 0 ? kPrecondJacobi : kPrecondCoarse, .coarse_N = Nc};
      JacobiStats s;
      Vector x = MPIPCG(N, L, boundary_flag, precond, opts, &s);
      const double max_diff = Nc == 0 ? 0.0 : MaxAbsDiff(&x_ref, &x);
      if (Nc == 0)
        x_ref = x;
      else
        free_vector(&x);

      if (world_rank == 0) {
        const double h_ratio = Nc == 0 ? (double)N : (double)(N / Nc);
        const double per_iter = s.t_solve / s.iterations;
        fprintf(csv, "%d,%zu,%zu,%.0f,%d,%.6e,%.6e,%.6e,%.6e,%.6e,%.4f,%.3e\n",
                world_size, N, Nc, h_ratio, s.iterations, s.t_setup,
                s.t_solve, per_iter, s.t_coarse, s.t_coarse_allreduce,
                s.t_coarse / s.t_solve, max_diff);
        fflush(csv);
        printf(
            "N = %4zu  Nc = %3zu  H/h = %4.0f  iters = %5d  setup %.2e s  "
            "solve %.3e s  (%.1f us/iter, coarse %4.1f%%, its allreduce "
            "%4.1f%%)  max|x - x_pcg| %.1e\n",
            N, Nc, h_ratio, s.iterations, s.t_setup, s.t_solve, 1e6 * per_iter,
            100.0 * s.t_coarse / s.t_solve,
            100.0 * s.t_coarse_allreduce / s.t_solve, max_diff);
        fflush(stdout);
      }
    }
    free_vector(&x_ref);
  }
  if (csv != NULL) fclose(csv);
  return 0;
}

// ---------------------------------------------------------------------------
// scaling (Q2-Q4): fixed-iteration timings
// ---------------------------------------------------------------------------
// The iteration count to converge grows like N^2 (Jacobi) or N (CG), so
// timings use a fixed number of iterations: they then measure the cost per
// iteration, which is what parallel efficiency is about. Flops per point per
// iteration: Jacobi 4 for the update and 4 for the residual, so 8; CG, PCG and
// the coarse-grid correction see PCGFlopsPerIteration.
static int RunScaling(const char* solver, const size_t N, const int iters,
                      const int reps, const char* csv_path) {
  int world_rank, world_size;
  MPI_Comm_rank(MPI_COMM_WORLD, &world_rank);
  MPI_Comm_size(MPI_COMM_WORLD, &world_size);

  int use_pcg = 1;
  PrecondOptions precond = {.type = kPrecondNone};
  if (strcmp(solver, "jacobi") == 0) {
    use_pcg = 0;
  } else if (strcmp(solver, "cg") == 0) {
    precond.type = kPrecondNone;
  } else if (strcmp(solver, "pcg") == 0) {
    precond.type = kPrecondJacobi;
  } else if (strncmp(solver, "coarse", 6) == 0 && atol(solver + 6) > 0) {
    precond.type = kPrecondCoarse;
    precond.coarse_N = (size_t)atol(solver + 6);
  } else {
    if (world_rank == 0) fprintf(stderr, "unknown solver %s\n", solver);
    return 1;
  }
  const double flops_per_iter =
      use_pcg ? PCGFlopsPerIteration(N, precond)
              : 8.0 * (double)(N - 1) * (double)(N - 1);

  JacobiOptions opts = {.tol = 0.0, .max_iters = iters, .gather = 0};
  JacobiStats best = {0};
  for (int r = 0; r < reps; r++) {
    JacobiStats stats;
    Vector x = use_pcg ? MPIPCG(N, 1.0, 2, precond, opts, &stats)
                       : MPIJacobiMatrixFree(N, 1.0, 2, opts, &stats);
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
              "t_coarse,t_coarse_allreduce,gflops\n");
    const double n = (double)N * (double)N;  // n = N^2, as in the assignment
    const double gflops = flops_per_iter * iters / best.t_solve / 1e9;
    fprintf(csv, "%d,%zu,%.0f,%.6e,%d,%.6e,%.6e,%.6e,%.6e,%.6e,%.4f\n",
            world_size, N, n, n / world_size, iters, best.t_solve,
            best.t_exchange, best.t_allreduce, best.t_coarse,
            best.t_coarse_allreduce, gflops);
    fclose(csv);
    printf(
        "%-8s P = %3d  N = %5zu  iters = %6d  t = %.4e s  (exchange %.2e, "
        "allreduce %.2e, coarse %.2e)  %.3f GFLOPS\n",
        solver, world_size, N, iters, best.t_solve, best.t_exchange,
        best.t_allreduce, best.t_coarse, gflops);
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
  } else if (strcmp(mode, "coarse-study") == 0) {
    status = RunCoarseStudy(argc > 2 ? argv[2] : "results/coarse.csv");
  } else if (strcmp(mode, "pcg-kappa") == 0) {
    status = RunPCGKappa(argc > 2 ? argv[2] : "results/kappa_pcg.csv");
  } else if (strcmp(mode, "scaling") == 0 && (argc == 6 || argc == 7)) {
    const int a = argc - 4;  // index of N: 2 without a solver, 3 with one
    status = RunScaling(argc == 7 ? argv[2] : "jacobi", (size_t)atol(argv[a]),
                        atoi(argv[a + 1]), atoi(argv[a + 2]), argv[a + 3]);
  } else {
    if (world_rank == 0)
      fprintf(stderr,
              "usage: %s [check] [-v]\n"
              "       %s kappa [csv]\n"
              "       %s pcg-kappa [csv]\n"
              "       %s coarse-study [csv]\n"
              "       %s scaling [jacobi|cg|pcg|coarse<Nc>] N iters reps csv\n",
              argv[0], argv[0], argv[0], argv[0], argv[0]);
    status = 1;
  }

  MPI_Finalize();
  return status;
}
