import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def run(*args, success=True):
    command = subprocess.run([sys.argv[1], *args], capture_output=True, text=True)
    assert (command.returncode == 0) == success, command
    return command.stdout


def make_tar(path, entries):
    with tarfile.open(path, "w") as archive:
        for name, kind, content in entries:
            entry = tarfile.TarInfo(name)
            if kind == tarfile.REGTYPE:
                entry.size = len(content)
                archive.addfile(entry, io.BytesIO(content))
            else:
                entry.type = kind
                entry.linkname = content
                archive.addfile(entry)


with tempfile.TemporaryDirectory(prefix="nano-images-") as temporary:
    directory = Path(temporary)
    state = directory / "state"
    os.environ["NANO_STATE_DIR"] = str(state)
    base = directory / "base.tar"
    make_tar(base, [("etc/example", tarfile.REGTYPE, b"hello"),
                    ("etc/link", tarfile.SYMTYPE, "/etc/example"),
                    ("etc/hard", tarfile.LNKTYPE, "etc/example")])
    digest = hashlib.sha256(base.read_bytes()).hexdigest()
    run("image", "import", str(base))
    layer = state / "layers" / digest
    assert (layer / "etc" / "example").read_bytes() == b"hello"
    assert (layer / "etc" / "hard").stat().st_ino == (layer / "etc" / "example").stat().st_ino
    assert (layer / "etc" / "link").readlink() == Path("/etc/example")
    assert json.loads(run("image", "inspect", "base"))["layers"][0]["digest"] == digest
    run("image", "tag", "base", "stable")
    run("image", "import", str(base), "--name", "duplicate")
    assert list((state / "layers").iterdir()) == [layer]
    assert len(json.loads(run("images", "--json"))) == 3
    assert json.loads(run("system", "df", "--json"))["layer_bytes"] > 0
    run("image", "verify", "base")
    (layer / "etc" / "example").write_bytes(b"tampered")
    run("image", "verify", "base", success=False)
    run("image", "import", str(base), "--name", "corrupt-copy", success=False)
    (layer / "etc" / "example").write_bytes(b"hello")
    run("image", "verify", "stable")

    unsafe = directory / "bad.tar"
    for entries in [
        [("../escape", tarfile.REGTYPE, b"x")],
        [(str(directory / "escape"), tarfile.REGTYPE, b"x")],
        [("redirect", tarfile.SYMTYPE, str(directory)),
         ("redirect/escape", tarfile.REGTYPE, b"x")],
        [("hard", tarfile.LNKTYPE, "../escape")],
        [("special", tarfile.FIFOTYPE, "")],
    ]:
        make_tar(unsafe, entries)
        run("image", "import", str(unsafe), success=False)
        assert not (directory / "escape").exists()
        assert not (state / "images" / "bad.json").exists()

    run("image", "rm", "base")
    run("system", "prune", "--force")
    assert layer.exists()
    run("image", "rm", "duplicate")
    run("image", "rm", "stable")
    run("system", "prune", success=False)
    assert layer.exists()
    run("system", "prune", "--force")
    assert not layer.exists()

    staging = state / "staging" / ("f" * 32)
    staging.mkdir()
    unknown = state / "staging" / "unrelated"
    unknown.mkdir()
    issues = json.loads(run("system", "check", "--json", success=False))
    assert [report["kind"] for report in issues] == ["abandoned-staging"]
    run("system", "prune", "--force")
    assert not staging.exists() and unknown.exists()
    assert json.loads(run("system", "check", "--json")) == []
