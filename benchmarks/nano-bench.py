import argparse
import datetime
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tarfile
import tempfile

import profile
import resources
import startup
import storage


class Harness:
    def __init__(self, cli, workload, work):
        self.cli = cli
        self.workload = workload
        self.work = work
        self.environment = dict(os.environ, NANO_STATE_DIR=str(Path(work) / "runtime"))

    def command(self, *command):
        return [self.cli, *command]

    def call(self, *command, check=True):
        return subprocess.run(self.command(*command), env=self.environment, check=check,
                              capture_output=True, text=True, timeout=30)

    def cleanup(self, name):
        result = self.call("rm", name, check=False)
        if result.returncode:
            self.call("kill", name, check=False)
            result = self.call("rm", name, check=False)
        if result.returncode and "not found" not in result.stderr:
            raise RuntimeError(result.stderr)

    def fixture(self):
        archive = str(Path(self.work) / "fixture.tar")
        with tarfile.open(archive, "w") as package:
            package.add(self.workload, arcname="workload")
        self.call("image", "import", archive, "--name", "fixture")


def output(command):
    return subprocess.run(command, capture_output=True, text=True, check=True).stdout.strip()


def host_information(binary):
    source = Path(__file__).resolve().parents[1]
    compiler = output(["c++", "--version"]).splitlines()[0]
    cache = Path(binary).parent / "CMakeCache.txt"
    settings = {}
    if cache.exists():
        for line in cache.read_text().splitlines():
            if line.startswith(("CMAKE_BUILD_TYPE:", "CMAKE_CXX_COMPILER:",
                                "CMAKE_CXX_FLAGS:", "CMAKE_CXX_FLAGS_RELEASE:")):
                field, _, value = line.partition("=")
                settings[field.split(":")[0]] = value
    return {
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "git_commit": output(["git", "-c", f"safe.directory={source}", "-C", str(source), "rev-parse", "HEAD"]),
        "kernel": platform.release(),
        "architecture": platform.machine(),
        "cpu": next((line.partition(":")[2].strip() for line in Path("/proc/cpuinfo").read_text().splitlines()
                     if line.startswith("model name")), platform.processor()),
        "cpu_count": os.cpu_count(),
        "total_memory": Path("/proc/meminfo").read_text().splitlines()[0],
        "storage": output(["findmnt", "-n", "-T", "/var/tmp", "-o", "SOURCE,FSTYPE,OPTIONS"]),
        "compiler": compiler,
        "build": settings,
        "cgroup_parent": os.environ.get("NANO_CGROUP_PARENT"),
    }


def main():
    parser = argparse.ArgumentParser(description="Run NanoRuntime benchmarks in a dedicated Linux VM")
    parser.add_argument("benchmark", choices=["startup", "memory", "cpu", "filesystem", "profile"])
    parser.add_argument("--nano", required=True, type=lambda path: str(Path(path).resolve()))
    parser.add_argument("--workload", required=True, type=lambda path: str(Path(path).resolve()))
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--runs", type=int)
    parser.add_argument("--containers", type=int, default=20)
    args = parser.parse_args()
    defaults = {"memory": 50, "profile": 10}
    runs = args.runs if args.runs is not None else defaults.get(args.benchmark, 100)
    if not 1 <= runs <= 1000:
        parser.error("--runs must be between 1 and 1000")
    if not 1 <= args.containers <= 50:
        parser.error("--containers must be between 1 and 50")
    if not os.environ.get("NANO_CGROUP_PARENT"):
        parser.error("a delegated NANO_CGROUP_PARENT is required")
    subprocess.run([args.nano, "doctor"], check=True, timeout=15, stdout=sys.stderr)
    with tempfile.TemporaryDirectory(prefix="nano-bench-", dir="/var/tmp") as work:
        runtime = Harness(args.nano, args.workload, work)
        if args.benchmark != "filesystem":
            runtime.fixture()
        if args.benchmark == "startup":
            result = startup.run(runtime, runs)
            concise = {k: v for k, v in result["full"].items() if k != "samples_ms"}
        elif args.benchmark == "memory":
            result = resources.memory(runtime, runs)
            concise = {k: v for k, v in result.items() if k != "trials"}
        elif args.benchmark == "cpu":
            concise = result = resources.cpu(runtime)
        elif args.benchmark == "profile":
            result = profile.run(runtime, runs)
            concise = dict(list(result["syscalls"].items())[:8])
        else:
            result = storage.run(runtime, args.containers)
            concise = {pattern: row["savings_percent"] for pattern, row in result["patterns"].items()}
        report = {"benchmark": args.benchmark, "host": host_information(args.nano), "results": result}
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(concise, indent=2))
        if args.benchmark == "memory" and result["verified"] != len(result["trials"]):
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
