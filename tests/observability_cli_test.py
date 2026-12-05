import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="nano-observation-") as temporary:
    state = Path(temporary) / "state"
    os.environ["NANO_STATE_DIR"] = str(state)

    def run(*args):
        result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True)
        assert result.returncode == 0, result
        return result.stdout

    assert json.loads(run("stats", "--json")) == []
    identifier = "0" * 32
    container = state / "containers" / identifier
    container.mkdir()
    stats = {"cpu": {"usage_usec": 5000, "nr_throttled": 2},
             "memory_current": 262144, "memory_max": 536870912, "pids_current": 0}
    config = {"id": identifier, "name": "sample", "status": "stopped",
              "filesystem": {"upper": str(container / "upper")}, "final_stats": stats}
    (container / "config.json").write_text(json.dumps(config))
    (container / "output.log.1").write_text("first\nsecond\n")
    (container / "output.log").write_text("third\nfourth\n")
    assert run("logs", "--tail", "1", "sample") == "fourth\n"
    assert run("logs", "--tail", "3", "sample") == "second\nthird\nfourth\n"
    assert run("logs", "--tail", "0", "sample") == ""
    assert run("logs", "--follow", "sample") == "first\nsecond\nthird\nfourth\n"
    observed = json.loads(run("stats", "--json", "sample"))
    assert observed["cpu"] == stats["cpu"]
    assert observed["memory_max"] == 536870912
    assert observed["cpu_percent"] is None
