#!/usr/bin/env bash
# Pin the calling task to one core, dealing the ranks of a node round-robin
# over the L3 cache domains, then exec the command. On the EPYC 7713 nodes an
# L3 domain is one CCD: 8 cores sharing a 32 MiB L3 and one link to the
# memory controllers, 8 CCDs per socket. Local rank r goes to L3 domain
# r % (number of domains), alternating between the sockets (rank 0 on socket
# 0, rank 1 on socket 1, rank 2 on the next CCD of socket 0, ...), so every
# rank gets as much L3 and memory bandwidth as the rank count allows and the
# two sockets stay balanced. The ranks of a node fill the second core of every
# domain only after the first core of every domain is taken.
#
# The topology comes from /sys (OS cpu numbers), so it does not depend on how
# a node numbers its cores. Launch with `srun --cpu-bind=none` so every task
# sees all the cores of the node, and give the node exclusively (--exclusive)
# so no other job shares the caches.
#
#   usage: pin_l3.sh COMMAND [ARGS...]
#   pin_l3.sh with no command prints the core order and exits.
set -euo pipefail

local_id=${SLURM_LOCALID:-${OMPI_COMM_WORLD_LOCAL_RANK:-0}}

# cores this task may run on, one hardware thread per core
allowed=$(taskset -cp $$)
allowed=${allowed##*: }
lines=""
IFS=, read -r -a ranges <<<"$allowed"
for range in "${ranges[@]}"; do
  lo=${range%-*} hi=${range#*-}
  for ((c = lo; c <= hi; c++)); do
    d=/sys/devices/system/cpu/cpu$c
    siblings=$(<"$d/topology/thread_siblings_list")
    [[ "${siblings%%[,-]*}" == "$c" ]] || continue
    lines+="$(<"$d/topology/physical_package_id") $(<"$d/cache/index3/id") $c"$'\n'
  done
done

# order the cores by (index within their L3, index of the L3 within its
# socket, socket): fields are socket, L3 id, cpu
mapfile -t order < <(
  printf '%s' "$lines" | sort -k1,1n -k2,2n -k3,3n |
    awk '{ l3 = $1 " " $2
           if (!(l3 in pos)) pos[l3] = n_l3[$1]++
           print n_core[l3]++, pos[l3], $1, $3 }' |
    sort -k1,1n -k2,2n -k3,3n | awk '{ print $4 }')

if [[ $# -eq 0 ]]; then
  echo "${order[*]}"
  exit 0
fi
if ((local_id >= ${#order[@]})); then
  echo "pin_l3.sh: local rank $local_id but only ${#order[@]} cores" \
    "available on $(hostname); launch with --cpu-bind=none" >&2
  exit 1
fi

# one line per node, so the log records the placement
if ((local_id == 0)); then
  n_l3=$(printf '%s' "$lines" | awk '{ print $1, $2 }' | sort -u | wc -l)
  echo "pin_l3.sh: $(hostname): ${#order[@]} cores in $n_l3 L3 domains;" \
    "local ranks 0, 1, ... go to cpus ${order[*]:0:16} ..." >&2
fi

exec taskset -c "${order[$local_id]}" "$@"
