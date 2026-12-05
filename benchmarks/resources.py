import json
from pathlib import Path
import statistics
import time


def available_memory():
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith("MemAvailable:"):
            return int(line.split()[1]) * 1024
    raise RuntimeError("MemAvailable is missing")


def memory(runtime, count):
    rows = []
    for index in range(count):
        name = f"memory-{index}"
        started = time.monotonic()
        before = available_memory()
        try:
            process = runtime.call("run", "--name", name, "--memory", "512MiB", "--swap", "0",
                                   "--pids-limit", "32", "fixture", "/workload", "memory", check=False)
            metrics = json.loads(runtime.call("stats", "--json", name).stdout)
            container = json.loads(runtime.call("inspect", name).stdout)
        finally:
            runtime.cleanup(name)
        if Path(container["cgroup_path"]).exists():
            raise RuntimeError(f"cgroup remained after trial {index}")
        rows.append({
            "trial": index + 1,
            "exit_code": process.returncode,
            "memory_max": metrics["memory_max"],
            "swap_max": metrics["swap_max"],
            "peak_bytes": metrics.get("memory_peak"),
            "current_bytes_after_wait": metrics["memory_current"],
            "oom_events": metrics["memory_events"]["oom"],
            "oom_kills": metrics["memory_events"]["oom_kill"],
            "workload_progress": process.stdout.splitlines(),
            "workload_stderr": process.stderr,
            "host_available_bytes_before": before,
            "host_available_bytes_after": available_memory(),
            "elapsed_seconds": time.monotonic() - started,
            "cleanup_complete": True,
        })
    def enforcement(row):
        return row["memory_max"] == 512 * 1024 * 1024 and row["swap_max"] == 0 and (
            row["exit_code"] == 137 and row["oom_kills"] > 0 or
            row["exit_code"] == 42 and "allocation_failed" in row["workload_progress"]
        )

    peaks = [row["peak_bytes"] for row in rows if row["peak_bytes"] is not None]
    return {"runs": len(rows), "verified": sum(enforcement(row) for row in rows),
            "oom_killed": sum(row["oom_kills"] > 0 for row in rows),
            "peak_bytes_min": min(peaks, default=None), "peak_bytes_max": max(peaks, default=None),
            "elapsed_median_seconds": statistics.median(row["elapsed_seconds"] for row in rows),
            "trials": rows}


def cpu(runtime):
    rows = []
    for quota in ("0.25", "0.5", "1.0", "2.0"):
        name = "cpu-" + quota.replace(".", "-")
        started = time.monotonic()
        try:
            runtime.call("run", "--name", name, "--cpus", quota, "fixture", "/workload", "cpu")
            wall = time.monotonic() - started
            metrics = json.loads(runtime.call("stats", "--json", name).stdout)
        finally:
            runtime.cleanup(name)
        cpu_stats = metrics["cpu"]
        rows.append({
            "requested_cpus": float(quota),
            "cpu_max": metrics["cpu_max"],
            "cpu_usage_usec": cpu_stats["usage_usec"],
            "throttled_usec": cpu_stats["throttled_usec"],
            "throttled_periods": cpu_stats["nr_throttled"],
            "wall_seconds": wall,
            "effective_cpus": cpu_stats["usage_usec"] / (wall * 1_000_000),
        })
    return {"workload": "four workers for three seconds", "trials": rows}
