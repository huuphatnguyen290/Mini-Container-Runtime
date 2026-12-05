import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="nano-lifecycle-") as temporary:
    os.environ["NANO_STATE_DIR"] = str(Path(temporary) / "state")
    os.environ["NANO_CGROUP_PARENT"] = "/sys/fs/cgroup"

    def run(*args):
        return subprocess.run([sys.argv[1], *args], capture_output=True, text=True)

    for flags in [
        ("--memory", "0"), ("--cpus", "nan"), ("--pids-limit", "1"),
        ("--network", "host"), ("--name", "../unsafe"), ("--unknown",),
    ]:
        result = run("run", *flags, "base", "echo")
        assert result.returncode == 2, result
    result = run("run", "image", "/bin/sh")
    assert result.returncode == 1, result
    assert "cgroup" in result.stderr or "root" in result.stderr, result
    listed = run("ps", "-a", "--json")
    assert listed.returncode == 0 and listed.stdout.strip() == "[]", listed
    missing = run("kill", "missing")
    assert missing.returncode == 1 and "not found" in missing.stderr, missing
