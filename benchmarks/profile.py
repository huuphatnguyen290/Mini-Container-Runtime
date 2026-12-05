from collections import defaultdict
from pathlib import Path
import subprocess


def run(runtime, count):
    if not 1 <= count <= 20:
        raise ValueError("profile run count must be between 1 and 20")
    work = Path(runtime.work)
    totals = defaultdict(lambda: {"seconds": 0.0, "calls": 0, "errors": 0})
    traces = []
    for index in range(count):
        name = f"traced-{index}"
        report = work / f"profile-{index}.txt"
        command = runtime.command("run", "--name", name, "fixture", "/workload", "ready")
        try:
            subprocess.run(["strace", "-f", "-c", "-o", str(report), "--", *command],
                           check=True, text=True, capture_output=True, env=runtime.environment,
                           timeout=30)
        finally:
            runtime.cleanup(name)
        text = report.read_text()
        traces.append(text)
        for row in text.splitlines():
            fields = row.split()
            if len(fields) not in (5, 6) or not fields[0][0].isdigit() or fields[-1] == "total":
                continue
            statistics = totals[fields[-1]]
            statistics["seconds"] += float(fields[1])
            statistics["calls"] += int(fields[3])
            if len(fields) == 6:
                statistics["errors"] += int(fields[4])
    ordered = sorted(totals.items(), key=lambda item: item[1]["seconds"], reverse=True)
    return {
        "runs": count,
        "scope": "strace -f -c over configured container startup, workload, and exit",
        "syscalls": dict(ordered),
        "sample_summaries": traces,
    }
