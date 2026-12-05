from concurrent.futures import ThreadPoolExecutor
import math
from pathlib import Path
import selectors
import statistics
import subprocess
import time


def measured_start(command, environment=None):
    start = time.monotonic_ns()
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          env=environment) as process:
        try:
            with selectors.DefaultSelector() as ready:
                ready.register(process.stdout, selectors.EVENT_READ)
                if not ready.select(timeout=15):
                    raise TimeoutError(f"application readiness timed out: {command}")
                line = process.stdout.readline()
            milliseconds = (time.monotonic_ns() - start) / 1_000_000
            _, diagnostics = process.communicate(timeout=15)
            if line != b"ready\n" or process.returncode != 0:
                raise RuntimeError((command, process.returncode, diagnostics.decode(errors="replace")))
            return milliseconds
        finally:
            if process.poll() is None:
                process.kill()


def summary(samples):
    ordered = sorted(samples)

    def percentile(value):
        return ordered[math.ceil(len(ordered) * value) - 1]

    return {"runs": len(samples), "min_ms": ordered[0], "mean_ms": statistics.mean(samples),
            "median_ms": statistics.median(samples), "p95_ms": percentile(0.95),
            "p99_ms": percentile(0.99), "max_ms": ordered[-1], "samples_ms": samples}


def run(runtime, count):
    native = summary([measured_start([runtime.workload, "ready"]) for _ in range(count)])
    root = Path(runtime.work) / "baseline"
    root.mkdir()
    (root / "workload").write_bytes(Path(runtime.workload).read_bytes())
    (root / "workload").chmod(0o755)
    minimal = summary([measured_start(["unshare", "--pid", "--fork", "--mount", "--net",
                                      "--root", str(root), "/workload", "ready"])
                       for _ in range(count)])

    def configured(name):
        try:
            return measured_start(runtime.command("run", "--name", name, "--memory", "512MiB",
                                                  "--cpus", "1", "fixture", "/workload", "ready"),
                                  runtime.environment)
        finally:
            runtime.cleanup(name)

    full = summary([configured(f"startup-{index}") for index in range(count)])
    concurrency = {}
    for workers in (1, 5, 10, 20, 50):
        with ThreadPoolExecutor(max_workers=workers) as pool:
            start = time.monotonic_ns()
            results = list(pool.map(configured, (f"concurrent-{i}" for i in range(workers))))
            elapsed = (time.monotonic_ns() - start) / 1_000_000_000
        concurrency[str(workers)] = {**summary(results), "throughput_per_second": workers / elapsed}
    return {"native": native, "minimal_namespaces": minimal, "full": full, "concurrency": concurrency,
            "readiness": "first stdout line after application exec",
            "cache": "prepared image, repeated runs without flushing host caches",
            "concurrency_throughput": "includes container cleanup"}
