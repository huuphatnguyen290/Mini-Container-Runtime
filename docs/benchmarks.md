# Reproducing the benchmarks

Build the optimized binary and the bounded static workload on an Ubuntu 24.04 VM with BusyBox and strace installed. Use local storage for `/var/tmp` and a delegated service for the benchmark. The commands do not flush the host's filesystem caches.

```sh
cmake --preset release -DNANO_BENCHMARKS=ON
cmake --build --preset release
repo=$(pwd)
sudo systemd-run --wait --pipe --collect --unit=nano-verification-benchmark \
  --property=Delegate=yes --property=RuntimeMaxSec=600 \
  /bin/bash "$repo/scripts/with-delegated-cgroup.sh" \
  /bin/bash "$repo/benchmarks/run.sh" "$repo/build/release" "$repo/build/results"
```

The suite writes independent JSON reports with the Git commit, kernel, machine, storage, compiler, build flags, and per-run results. Each workload can also be run separately using `python3 benchmarks/nano-bench.py startup|memory|cpu|filesystem|profile --nano PATH --workload PATH --output FILE` from the delegated service.

| Benchmark | Workload and measurement |
| --- | --- |
| Startup | 100 runs each for a native process, a namespace-only baseline with a prepared root, and a full NanoRuntime container. Monotonic elapsed time includes CLI launch through the first application readiness line. Image import and cleanup are outside individual latency samples. The concurrent suite runs batches of 1, 5, 10, 20, and 50. |
| Memory | 50 trials touch pages in 8 MiB increments up to 640 MiB, under a 512 MiB memory limit and zero swap. Reports include peak memory, cgroup OOM counters, exit status, and cleanup. |
| CPU | Four runnable worker threads run for three seconds per quota, with CPU usage and throttling read from cgroups v2. |
| Filesystem | Twenty copied roots and twenty OverlayFS containers per pattern perform the same write operations. The baseline disables reflinks and sparse copying. The report totals allocated blocks for each tree and compares visible contents through checksums. |

The profiling pass runs ten additional startup workloads under `strace -f -c`. It records syscall totals and per-run reports. Tracing adds overhead, so its timings are separate from the startup acceptance samples. In the hosted run, `wait4` and `clone` accounted for the most traced syscall time, followed by mapping and opening files. The traced startup and exit sequence recorded 120 `fsync` calls across ten containers.

In the hosted run linked from the README, effective CPU capacities were 0.250, 0.511, 1.020, and 2.023 cores for requested quotas of 0.25, 0.5, 1, and 2. The 60% storage target was met for five of the six measured write patterns. The large existing-file modification pattern saved 50.42%.
