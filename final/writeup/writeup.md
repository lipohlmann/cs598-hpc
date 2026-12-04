---
title: "Final Writeup: Parallel Matrix-Free Spectral Elements for a 3D Advection-Diffusion Problem"
authors:
  - name: Liam Pohlmann
    affiliation: 1
  - name: Alex Shaffer
    affiliation: 1
affiliations:
  - name: University of Illinois at Urbana-Champaign, United States
    index: 1
date: Fall 2026
header-includes:
  - \usepackage{amsmath}
  - \usepackage{amssymb}
  - \usepackage{physics}
  - \usepackage{geometry}
  - \usepackage{hyperref}
  - \usepackage[noabbrev,capitalize]{cleveref}
---

For the final project, we extended our midterm matrix-free spectral element solver from an elliptic problem to a 3D advection-diffusion problem on the unit cube $\Omega=[0,1]^3$:

\begin{equation}\label{eq:pde}
-\nabla^2 u + \mathbf{c}\cdot\nabla u + u = f \ \text{ in } \Omega, \qquad u = 0 \ \text{ on } \partial\Omega,
\end{equation}

with velocity $\mathbf{c}=(1,1,1)$.
We kept the manufactured solution from the midterm,

$$
u(x,y,z) = \sin(4\pi x)\sin(2\pi y)\sin(3\pi z),
$$

which vanishes on all faces of the cube.
The advective term adds $\mathbf{c}\cdot\nabla u$ to the forcing function, which becomes

$$
f(x,y,z) = \left(29\pi^2 + 4\pi\cot(4\pi x)+2\pi\cot(2\pi y)+3\pi\cot(3\pi z) + 1\right)u(x,y,z).
$$

Multiplying \cref{eq:pde} by a test function $v$, integrating over the domain, and integrating both the diffusion and advection terms by parts gives the surface integrals $\oint v\nabla u\cdot\hat{n}\,dS$ and $\oint uv\,\mathbf{c}\cdot\hat{n}\,dS$, which vanish because $u=v=0$ on $\partial\Omega$.
The weak form is then

$$
\int_\Omega \nabla u\cdot\nabla v \,dV - \int_\Omega u\,\mathbf{c}\cdot\nabla v \,dV + \int_\Omega u\,v \,dV = \int_\Omega f\,v \,dV .
$$

As in the midterm, we partition the domain into $N_x\times N_y\times N_z$ non-overlapping hexahedral elements, and map each element to the reference cube $[-1,1]^3$ with an affine transformation.
On each element, the solution is a tensor product of degree-$N$ Lagrange interpolants whose nodes are the Gauss-Lobatto-Legendre (GLL) points:

$$
u^e(r,s,t) = \sum_{k=0}^{N}\sum_{j=0}^{N}\sum_{i=0}^{N}u^e_{ijk}\,\ell_i(r)\ell_j(s)\ell_k(t),
$$

and the test function is expanded in the same basis (a Galerkin method).
The GLL points also serve as the quadrature rule for every integral.
In Kronecker product notation, the element-local system is

$$
\begin{aligned}
\mathbf{v}^T_e\Big[\,&\hat{M}_z\otimes \hat{M}_y\otimes \hat{K}_x+\hat{M}_z\otimes \hat{K}_y\otimes \hat{M}_x+\hat{K}_z\otimes \hat{M}_y\otimes \hat{M}_x \\
+\,&\hat{M}_z\otimes \hat{M}_y\otimes \hat{C}_x+\hat{M}_z\otimes \hat{C}_y\otimes \hat{M}_x+\hat{C}_z\otimes \hat{M}_y\otimes \hat{M}_x
+\hat{M}_z\otimes\hat{M}_y\otimes\hat{M}_x\Big]\mathbf{u}_e
=\\ 
&=\mathbf{v}^T_e\left(\hat{M}_z\otimes\hat{M}_y\otimes\hat{M}_x\right)\mathbf{f}_e,
\end{aligned}
$$

where $\hat K$, $\hat C$, and $\hat M$ are the 1D stiffness, convection, and mass matrices.
Under GLL quadrature, $\hat M$ is diagonal, $\hat K$ is dense but symmetric positive definite, and the new $\hat C$ is dense and nonsymmetric.
The global operator is still $A = Q^T A_L Q$, with $Q$ the scatter and $Q^T$ the gather, and Dirichlet nodes are handled by masking.
Applying each Kronecker product as a sequence of 1D contractions (sum-factorization) keeps the per-element cost at $O(N^4)$ instead of $O(N^6)$.

Parallelization is unchanged from the midterm: Recursive Coordinate Bisection (RCB) balances the elements across ranks, and [gslib](https://github.com/nek5000/gslib) handles the gather-scatter of shared nodes.
For the final studies, we ran on AMD EPYC 7713 nodes, which have two sockets of eight CCDs each, every CCD sharing a 32 MiB L3 cache.
Ranks were spread across up to three nodes and dealt round-robin over the L3 domains, so that each rank got as much cache and memory bandwidth as the rank count allowed.

The advective term breaks the symmetry of the system, so CG no longer applies.
We replaced it with an unrestarted GMRES solver, which uses Arnoldi with modified Gram-Schmidt to build an orthonormal Krylov basis and Givens rotations to solve the small least-squares problem.
Like CG, GMRES only needs the *action* of $A$, and the Givens rotations give the residual norm at every iteration without forming the solution.
The price is that iteration $j$ needs $j+2$ global reductions, so $m$ iterations cost $O(nm^2)$ local work, $m(m+3)/2$ `Allreduce` calls, and storage for $m$ basis vectors.
Inner products weight each shared node by its inverse multiplicity so that it is counted once.

To reduce the iteration count, we added right preconditioning, solving $AM^{-1}\mathbf{y}=\mathbf{b}$ and then $\mathbf{x}=M^{-1}\mathbf{y}$, which keeps the stopping test on the true residual.
The Jacobi preconditioner uses the assembled diagonal of $A$, applied as a pointwise multiplication with no communication.
The additive Schwarz preconditioner uses one overlapping block per element, $A_e=R_eAR_e^T$ (without convection).
Because $A_e$ is a sum of Kronecker products, fast diagonalization inverts it exactly in $O((N+1)^4)$.
The local solutions are summed with $QQ^T$ and averaged by the inverse multiplicity, so each apply costs one gather-scatter, the same as $A$.
We did not include a coarse space.

Our implementation still achieves exponential (spectral) convergence in a $p$-type study on $4^3$ elements, with the $L_2$ error falling from $4.7\times10^{-2}$ at 3 GLL points to $5\times10^{-11}$ at 12, where it levels off at the solver tolerance.
In an $h$-type study with polynomial degree $p=2$ and $p=4$, the $L_2$ error at the GLL nodes converged at fourth and sixth order, i.e. $O(h^{p+2})$.
In the preconditioner comparison (32 ranks, relative tolerance $10^{-10}$), Jacobi removed only 10-14% of the iterations, for a speedup of about $1.25\times$.
Additive Schwarz cut the iteration count by $2.9$-$4.4\times$ but the time to solution by $7$-$14\times$, since the orthogonalization cost of unrestarted GMRES grows with the square of the iteration count.
Without a coarse space, however, the iterations still doubled each time the element size was halved, from 55 to 392 with Schwarz and from 188 to 1439 without a preconditioner.

The scaling studies were run at a fixed 200 GMRES iterations so that every run does the same work.
On a strong-scaling study (43986977 d.o.f.s), the per-iteration efficiency stayed above 96% up to 32 ranks and was 84% at 64, before falling to 54% at 128 and 28% at 256, where the speedup levelled off at about $71\times$ ($78\times$ with Schwarz).
All three preconditioners scaled nearly identically, with Schwarz adding about 16% to the cost of an iteration.
In a weak-scaling study (704969 d.o.f.s per rank), efficiency stayed above 92% through 32 ranks and was 78% at 64, then dropped to 39% and 14% at 128 and 256 ranks.
Unlike the midterm, the Kronecker products were not the expensive part: they took under 10% of the solve time and stayed flat at about 2.8 s per run in the weak-scaling study.
Most of the time (60-90%) went to the rest of GMRES, the local dot products and vector updates of the Gram-Schmidt orthogonalization over up to 200 basis vectors, while `Allreduce` grew to 24-34 s at the highest rank counts.
The loss of efficiency begins once the ranks outnumber the 48 L3 domains of the three nodes, which is consistent with the memory-bound orthogonalization competing for shared cache and memory bandwidth.
At scale, the solver is therefore limited by the orthogonalization and global reductions of GMRES rather than by the tensor-product kernels of the spectral element method.
