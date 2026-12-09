#!/bin/bash
# Q2-Q4 efficiency study: for each solver and N, time a fixed number of
# iterations on 1 rank and on P ranks (8 per node), so that
#   efficiency(N) = T_1(N) / (P * T_P(N))   against   n/P,  n = N^2.
#
#   ./scaling.sh                    submit ONE job on the campus cluster
#   DRYRUN=1 ./scaling.sh           print that batch script, submit nothing
#   LOCAL=1 ./scaling.sh            run the same sweep right here
#
# Settings (environment): SOLVERS, NS, P, PER_NODE, REPS, TIME, CSV_DIR.
# SOLVERS is any of jacobi, cg, pcg, coarse<Nc> (e.g. coarse32: PCG with the
# coarse-grid correction on an Nc x Nc coarse grid; every N in NS must be a
# multiple of Nc) -- see `hw5 scaling`; default "pcg". For example
#   LOCAL=1 SOLVERS="jacobi pcg" NS="32 64 128" CSV_DIR=results/local ./scaling.sh
#
# Rows are appended to $CSV_DIR/scaling_<solver>.csv, one file per solver
# (columns: see RunScaling in src/main.c). The Q2 Jacobi data predates this
# naming and is results/scaling.csv. The job log goes to scaling-<jobid>.log.
# Afterwards, compute the efficiencies per solver with, e.g.,
#   python3 efficiency.py results/scaling_pcg.csv results/efficiency_pcg.csv

set -e
cd "$(dirname "$0")"

SOLVERS=${SOLVERS:-pcg}
NS=${NS:-32 64 128 256 512 1024 2048 4096}
P=${P:-16}
PER_NODE=${PER_NODE:-8}
REPS=${REPS:-3}
TIME=${TIME:-01:00:00}
CSV_DIR=${CSV_DIR:-results}

# Fixed iteration count per N: about 2^31 point updates, so even small N run
# long enough to time, clamped to [200, 100000]. The same count for every
# solver (a CG iteration costs about 3x a Jacobi one, so CG runs take ~3x as
# long).
iters_for() {
    local it=$((2147483648 / ($1 * $1)))
    [ "$it" -lt 200 ] && it=200
    [ "$it" -gt 100000 ] && it=100000
    echo "$it"
}

# the cluster's MPI comes from Lmod; elsewhere just use the mpicc on PATH
if [ -z "$LOCAL" ]; then
    if ! type module >/dev/null 2>&1 && [ -f /usr/share/lmod/lmod/init/bash ]; then
        source /usr/share/lmod/lmod/init/bash
    fi
    if type module >/dev/null 2>&1; then module load openmpi; fi
fi

# Build, then copy the binary, so that rebuilding while the job waits in the
# queue cannot change what it runs.
make code
mkdir -p build "$CSV_DIR"
cp hw5 "build/hw5.$$"
mv "build/hw5.$$" build/hw5_scaling

if [ -n "$LOCAL" ]; then
    map="--bind-to core"
else
    map="--map-by ppr:$PER_NODE:node --bind-to core"
fi

cmds=""
for solver in $SOLVERS; do
    csv="$CSV_DIR/scaling_$solver.csv"
    [ -s "$csv" ] && echo "note: $csv already has data; new rows will be appended"
    for n in $NS; do
        it=$(iters_for "$n")
        cmds+="mpirun -np 1 --bind-to core build/hw5_scaling scaling $solver $n $it $REPS $csv || echo \"FAILED: $solver P=1 N=$n\""$'\n'
        cmds+="mpirun -np $P $map build/hw5_scaling scaling $solver $n $it $REPS $csv || echo \"FAILED: $solver P=$P N=$n\""$'\n'
    done
done

if [ -n "$LOCAL" ]; then
    echo "running locally: {$SOLVERS}, N in {$NS}, P = 1 and $P -> $CSV_DIR"
    bash -c "$cmds"
    exit 0
fi

nodes=$(((P + PER_NODE - 1) / PER_NODE))
script=$(cat <<SCRIPT
#!/bin/bash
#SBATCH --account=26fa-cs598pa-eng
#SBATCH --partition=eng-instruction
#SBATCH --time=$TIME
#SBATCH --nodes=$nodes
#SBATCH --ntasks-per-node=$PER_NODE
#SBATCH --cpus-per-task=1
#SBATCH --exclusive
#SBATCH --job-name=scaling
#SBATCH --output=scaling-%j.log

module load openmpi
export OMPI_MCA_ras_base_verbose=0     # module sets 10, which floods the log
export OMP_NUM_THREADS=1

echo "nodes: \$SLURM_JOB_NODELIST"
$cmds
SCRIPT
)

if [ -n "$DRYRUN" ]; then
    echo "$script"
else
    echo "submitting: {$SOLVERS}, N in {$NS}, P = 1 and $P ($PER_NODE per node) on $nodes nodes -> $CSV_DIR"
    echo "$script" | sbatch
fi
