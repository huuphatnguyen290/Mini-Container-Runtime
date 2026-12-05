import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile


PATTERNS = {
    "read_only": ":",
    "small_configuration_change": "printf updated > /fixture/config",
    "moderate_application_writes": "/bin/busybox dd if=/fixture/base of=/fixture/data bs=1M count=2",
    "large_existing_file_change": "/bin/busybox dd if=/fixture/base of=/fixture/large bs=1M count=2 seek=1 conv=notrunc",
    "new_file": "printf created > /fixture/new",
    "file_deletion": "/bin/busybox rm /fixture/config",
}
CHECKSUM = """
for path in /fixture/base /fixture/config /fixture/large /fixture/data /fixture/new; do
    if [ -f "$path" ]; then
        /bin/busybox sha256sum "$path"
    else
        printf 'missing %s\n' "$path"
    fi
done"""


def measure(path):
    seen = set()
    logical = allocated = files = 0
    for entry in (path, *path.rglob("*")):
        info = entry.lstat()
        key = (info.st_dev, info.st_ino)
        if key not in seen:
            seen.add(key)
            allocated += info.st_blocks * 512
            if not entry.is_symlink() and entry.is_file():
                logical += info.st_size
                files += 1
    return {"logical_bytes": logical, "allocated_bytes": allocated, "files": files}


def run(runtime, containers):
    work = Path(runtime.work)
    base = work / "storage-fixture"
    (base / "bin").mkdir(parents=True)
    shutil.copy2("/usr/bin/busybox", base / "bin" / "busybox")
    (base / "fixture").mkdir()
    payload = bytes(range(256)) * 4096
    for name in ("base", "large"):
        with (base / "fixture" / name).open("wb") as binary:
            for _ in range(8):
                binary.write(payload)
    (base / "fixture" / "config").write_text("original\n")
    archive = work / "storage-fixture.tar"
    with tarfile.open(archive, "w") as package:
        for entry in sorted(base.iterdir()):
            package.add(entry, arcname=entry.name)

    results = {}
    for name, action in PATTERNS.items():
        case = work / name
        case.mkdir()
        baseline = case / "copies"
        baseline.mkdir()
        experiment = case / "runtime"
        runtime.environment["NANO_STATE_DIR"] = str(experiment)
        runtime.call("image", "import", str(archive), "--name", "filesystem")
        script = action + "\n" + CHECKSUM
        names = []
        try:
            for index in range(containers):
                root = baseline / f"copy-{index}"
                subprocess.run(["cp", "-a", "--reflink=never", "--sparse=never", str(base), str(root)],
                               check=True, timeout=30)
                comparison = subprocess.run(["chroot", str(root), "/bin/busybox", "sh", "-ec", script],
                                            capture_output=True, text=True, timeout=30)
                if comparison.returncode:
                    raise RuntimeError(f"baseline {name}/{index}: {comparison.stderr.strip()}")
                reference = comparison.stdout
                container = f"overlay-{index}"
                names.append(container)
                extra = ["--read-only"] if name == "read_only" else []
                actual = runtime.call("run", "--name", container, *extra, "filesystem",
                                      "/bin/busybox", "sh", "-ec", script).stdout
                if actual != reference:
                    raise RuntimeError((name, container, reference, actual))
            copies = measure(baseline)
            overlay = measure(experiment)
            stats = json.loads(runtime.call("system", "df", "--json").stdout)
            allocated = copies["allocated_bytes"]
            savings = 100 * (allocated - overlay["allocated_bytes"]) / allocated
            results[name] = {"containers": containers, "independent_copies": copies,
                             "overlay": overlay, "storage_components": stats,
                             "savings_percent": savings,
                             "visible_contents_verified": True}
        finally:
            for container in names:
                runtime.cleanup(container)
            shutil.rmtree(case)
    return {"containers_per_pattern": containers,
            "baseline": "independent copies, with reflinks and sparse copying disabled",
            "allocation": "stat st_blocks, including overlay base, upper, metadata and work directories",
            "patterns": results}
