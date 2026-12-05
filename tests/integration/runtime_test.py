import io
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import sys
import tarfile
import tempfile
import time


def run(*args, code=0):
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=30)
    assert result.returncode == code, result
    return result.stdout


def inspect(container):
    return json.loads(run("inspect", container))


def wait_log(container, expected):
    for _ in range(100):
        if expected in run("logs", container):
            return
        time.sleep(0.05)
    raise AssertionError((container, inspect(container), run("logs", container)))


def wait_stopped(container):
    for _ in range(100):
        result = inspect(container)
        if result["status"] == "stopped":
            return result
        assert result["status"] != "failed", result
        time.sleep(0.05)
    raise AssertionError((container, inspect(container)))


def add_bytes(archive, name, text):
    entry = tarfile.TarInfo(name)
    entry.mode = 0o644
    entry.size = len(text)
    archive.addfile(entry, io.BytesIO(text))


with tempfile.TemporaryDirectory(prefix="nano-integration-", dir="/var/tmp") as temporary:
    temp = Path(temporary)
    os.environ["NANO_STATE_DIR"] = str(temp / "state")
    doctor = subprocess.run([sys.argv[1], "doctor"], check=False)
    if doctor.returncode != 0:
        sys.exit(77)

    base = temp / "base.tar"
    top = temp / "top.tar"
    with tarfile.open(base, "w") as archive:
        archive.add(sys.argv[2], arcname="probe")
        archive.add("/usr/bin/busybox", arcname="bin/busybox")
        add_bytes(archive, "shared", b"base")
        add_bytes(archive, "delete-me", b"present")
    with tarfile.open(top, "w") as archive:
        add_bytes(archive, "shared", b"top")

    run("image", "import", str(base), str(top), "--name", "test")
    names = ["identity", "copy", "peer", "one", "two", "limits", "bad", "terminal", "bridge-server", "bridge-client", "orphan"]
    try:
        identity = run("run", "--name", "identity", "--hostname", "nano-isolated", "test", "/probe", "identity")
        assert identity.strip() == "2 nano nano-isolated", identity
        assert socket.gethostname() != "nano-isolated"

        interrupted = inspect("identity")
        state_path = Path(os.environ["NANO_STATE_DIR"]) / "containers" / interrupted["id"] / "config.json"
        interrupted.update(status="starting", init=None, supervisor=None, cgroup_owned=True)
        group_path = Path(interrupted["cgroup_path"])
        group_path.mkdir()
        state_path.write_text(json.dumps(interrupted))
        assert inspect("identity")["status"] == "failed"
        assert not group_path.exists()
        assert run("start", "--attach", "identity").strip() == "2 nano nano-isolated"
        assert inspect("identity")["cgroup_path"] != str(group_path)
        terminal = run("run", "-it", "--name", "terminal", "test", "/bin/busybox",
                       "sh", "-c", "test -t 0 && test -t 1 && echo terminal-ready")
        assert terminal.strip() == "terminal-ready", terminal

        assert run("run", "--name", "copy", "test", "/bin/busybox", "sh", "-c",
                   "echo changed > /shared; /bin/busybox rm -f /delete-me; /bin/busybox cat /shared").strip() == "changed"
        assert run("run", "--name", "peer", "test", "/bin/busybox", "sh", "-c",
                   "/bin/busybox cat /shared; /bin/busybox cat /delete-me") == "toppresent"
        # The command is unchanged on restart, including the previous upper layer.
        assert run("start", "--attach", "copy").strip() == "changed"

        for name in ("one", "two"):
            run("run", "-d", "--name", name, "test", "/probe", "listen")
            wait_log(name, "listening")
        executed = run("exec", "-it", "one", "/bin/busybox", "sh", "-c",
                       "test -t 0 && echo $HOSTNAME; /bin/busybox hostname; /bin/busybox cat /shared")
        assert executed.strip().split()[-2:] == ["one", "top"], executed
        first = inspect("one")["namespaces"]
        second = inspect("two")["namespaces"]
        assert all(first[key] != second[key] for key in ("pid", "mnt", "net", "uts", "ipc"))
        run("rm", "one", code=1)
        run("run", "-d", "--name", "one", "test", "/probe", "listen", code=1)
        assert inspect("one")["status"] == "running"

        run("stop", "--time", "2", "one")
        assert wait_stopped("one")["exit_code"] == 0
        assert "terminated gracefully" in run("logs", "one")
        execution = subprocess.Popen(
            [sys.argv[1], "exec", "two", "/bin/busybox", "sh", "-c",
             "echo exec-running; exec /bin/busybox sleep 30"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, start_new_session=True,
        )
        try:
            assert select.select([execution.stdout], [], [], 10)[0], "exec workload did not start"
            assert execution.stdout.readline().strip() == "exec-running"
            os.killpg(execution.pid, signal.SIGSTOP)
            run("kill", "two")
            assert wait_stopped("two")["exit_code"] == 137
            assert not Path(inspect("two")["cgroup_path"]).exists()
        finally:
            if execution.poll() is None:
                try:
                    os.killpg(execution.pid, signal.SIGCONT)
                except ProcessLookupError:
                    pass
            try:
                execution.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                execution.kill()
                execution.communicate()

        run("run", "-d", "--network", "bridge", "--name", "bridge-server", "test",
            "/probe", "bridge-listen")
        wait_log("bridge-server", "listening")
        server = inspect("bridge-server")
        host_veth = Path("/sys/class/net") / ("nv" + server["id"][:12])
        assert (host_veth / "ifalias").read_text().strip() == "nano-runtime:" + server["id"]
        run("run", "--network", "bridge", "--name", "bridge-client", "test",
            "/probe", "connect", server["ipv4"].split("/")[0])
        assert inspect("bridge-client")["ipv4"] != server["ipv4"]
        live = json.loads(run("stats", "--json", "bridge-server"))
        assert live["uptime_seconds"] >= 0, live
        assert live["network"]["eth0"]["rx_packets"] > 0, live
        assert "anon" in live["memory_stat"], live
        bridge = json.loads((Path(os.environ["NANO_STATE_DIR"]) / "bridge.json").read_text())
        bridge_name = "nb" + bridge["id"][:12]
        subprocess.run(["ip", "link", "set", "dev", bridge_name, "alias", ""], check=True, timeout=5)
        run("stop", "--time", "2", "bridge-server")
        assert not (Path("/sys/class/net") / bridge_name).exists()

        run("run", "--name", "limits", "--cpus", "0.5", "--memory", "32MiB",
            "--pids-limit", "6", "test", "/probe", "pids")
        metrics = json.loads(run("stats", "--json", "limits"))
        assert metrics["pids_events"]["max"] > 0, metrics
        assert metrics["memory_max"] == 33554432 and metrics["cpu_max"] == "50000 100000", metrics
        assert not Path(inspect("limits")["cgroup_path"]).exists()

        run("run", "-d", "--name", "orphan", "test", "/probe", "listen")
        wait_log("orphan", "listening")
        supervised = inspect("orphan")
        host_supervisor = supervised["supervisor"]
        pidfd = os.pidfd_open(host_supervisor["pid"])
        try:
            with Path(f"/proc/{host_supervisor['pid']}/stat").open() as stat:
                observed_start = stat.read().rsplit(")", 1)[1].split()[19]
            assert observed_start == host_supervisor["start_time"]
            signal.pidfd_send_signal(pidfd, signal.SIGKILL)
        finally:
            os.close(pidfd)
        for _ in range(100):
            recovered = inspect("orphan")
            if recovered["status"] == "orphaned":
                break
            time.sleep(0.05)
        assert recovered["status"] == "orphaned", recovered
        issues = json.loads(run("system", "check", "--json", code=1))
        assert {"kind": "orphaned-init", "container": supervised["id"]} in issues
        run("stop", "--time", "2", "orphan")
        assert inspect("orphan")["status"] == "failed"
        assert not Path(supervised["cgroup_path"]).exists()

        run("run", "--name", "bad", "test", "/missing", code=125)
        failed = inspect("bad")
        assert failed["status"] == "failed" and "execute /missing" in failed["error"], failed
        assert not Path(failed["cgroup_path"]).exists()
    finally:
        for name in names:
            subprocess.run([sys.argv[1], "kill", name], capture_output=True, timeout=20)
            subprocess.run([sys.argv[1], "rm", name], capture_output=True, timeout=20)
