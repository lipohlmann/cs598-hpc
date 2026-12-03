#!/bin/bash
# Q2 efficiency study for MPIJacobiMatrixFree: for each N, time a fixed number
# of iterations on 1 rank and on P ranks (8 per node), so that
#   efficiency(N) = T_1(N) / (P * T_P(N))   against   n/P,  n = N^2.
#
#   ./scaling.sh                    submit ONE job on the campus cluster
#   DRYRUN=1 ./scaling.sh           print that batch script, submit nothing
#   LOCAL=1 ./scaling.sh            run the same sweep right here
#
# Settings (environment): NS, P, PER_NODE, REPS, TIME, CSV. For example
#   LOCAL=1 NS="32 64 128" CSV=results/scaling_local.csv ./scaling.sh
#
# Rows are appended to $CSV (columns: see RunScaling in src/main.c). The job
# log goes to scaling-<jobid>.log. Afterwards, compute the efficiencies with
#   python3 efficiency.py $CSV results/efficiency.csv

set -e
cd "$(dirname "$0")"

NS=${NS:-32 64 128 256 512 1024 2048 4096}
P=${P:-16}
PER_NODE=${PER_NODE:-8}
REPS=${REPS:-3}
TIME=${TIME:-01:00:00}
CSV=${CSV:-results/scaling.csv}

# Fixed iteration count per N: about 2^31 point updates, so even small N run
# long enough to time, clamped to [200, 100000].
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
mkdir -p build "$(dirname "$CSV")"
cp hw5 "build/hw5.$$"
mv "build/hw5.$$" build/hw5_scaling

cmds=""
for n in $NS; do
    it=$(iters_for "$n")
    cmds+="mpirun -np 1 --bind-to core build/hw5_scaling scaling $n $it $REPS $CSV || echo \"FAILED: P=1 N=$n\""$'\n'
    if [ -n "$LOCAL" ]; then
        map="--bind-to core"
    else
        map="--map-by ppr:$PER_NODE:node --bind-to core"
    fi
    cmds+="mpirun -np $P $map build/hw5_scaling scaling $n $it $REPS $CSV || echo \"FAILED: P=$P N=$n\""$'\n'
done

[ -s "$CSV" ] && echo "note: $CSV already has data; new rows will be appended"

if [ -n "$LOCAL" ]; then
    echo "running locally: N in {$NS}, P = 1 and $P -> $CSV"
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
    echo "submitting: N in {$NS}, P = 1 and $P ($PER_NODE per node) on $nodes nodes -> $CSV"
    echo "$script" | sbatch
fi
