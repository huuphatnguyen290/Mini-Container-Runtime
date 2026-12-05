#!/usr/bin/env bash
set -euo pipefail
readonly directory=$(cd "$(dirname "$0")" && pwd)
readonly build=$(realpath "${1:?supply a release build directory}")
readonly results=$(realpath -m "${2:?supply a results directory}")
for benchmark in startup memory cpu filesystem profile; do
  echo "Running $benchmark benchmark"
  python3 "$directory/nano-bench.py" "$benchmark" \
    --nano "$build/nano" --workload "$build/nano_bench_workload" \
    --output "$results/$benchmark.json"
done
