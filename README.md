# NanoRuntime

NanoRuntime is a small Linux container runtime written in C++20. It uses Linux namespaces, cgroups v2, and OverlayFS directly to isolate processes, enforce resource limits, and share image layers. The `nano` CLI manages local images and foreground or detached workloads.

## Build

Use Ubuntu 24.04 or a recent Linux distribution with cgroups v2, OverlayFS, seccomp, and the required namespace capabilities. The project uses GCC or Clang, CMake, and Ninja. The integration and benchmark workflows exercise x86-64 Ubuntu. On Windows and macOS, build and run in a dedicated Linux VM. WSL2 can work when its distribution, filesystem, and cgroup delegation pass the runtime checks.

```sh
sudo apt-get update
sudo apt-get install build-essential cmake ninja-build pkg-config libarchive-dev \
  libssl-dev libseccomp-dev nlohmann-json3-dev libgtest-dev python3 iproute2 busybox-static
cmake --preset release
cmake --build --preset release
ctest --preset release
build/release/nano --version
```

The binary works directly from the build tree. Use `cmake --install build/release --prefix "$HOME/.local"` for a local installation. The executable name also belongs to GNU nano on many systems, so the examples use the build path.

## Quick start

Run the example in a dedicated Linux VM. The transient service provides a delegated cgroup and puts the invoking shell in a leaf so NanoRuntime can create sibling cgroups with the CPU, memory, and PID controllers enabled. Keep the service shell open while detached containers are running.

```sh
sudo systemd-run --wait --pty --collect --unit=nano-verification-demo \
  --property=Delegate=yes --working-directory="$PWD" \
  /bin/bash "$PWD/scripts/with-delegated-cgroup.sh" /bin/bash
```

In the delegated shell, prepare a small root filesystem from Ubuntu's static BusyBox package or supply a local rootfs tarball such as Alpine.

```sh
export NANO_STATE_DIR=/var/lib/nano-runtime
build/release/nano doctor

rootfs=$(mktemp -d)
mkdir "$rootfs/bin"
cp /usr/bin/busybox "$rootfs/bin/busybox"
ln -s busybox "$rootfs/bin/sh"
tar -cf "$rootfs/demo.tar" -C "$rootfs" ./bin
build/release/nano image import "$rootfs/demo.tar" --name demo

build/release/nano run -it demo /bin/sh
build/release/nano run -d --name worker --memory 512MiB --cpus 0.5 \
  --pids-limit 32 demo /bin/busybox sleep 3600
build/release/nano ps
build/release/nano stats --no-stream worker
build/release/nano exec -it worker /bin/sh
build/release/nano inspect worker
build/release/nano logs --tail 20 worker
build/release/nano stop --time 10 worker
build/release/nano rm worker
```

The state directory must be owned by the runtime user with mode `0700`. Use a dedicated, writable `NANO_CGROUP_PARENT` below the cgroup v2 root. The runtime applies limits before releasing the application. Memory defaults to 512 MiB, swap to zero, CPU quota to one core's capacity, and PID capacity to 128 tasks. `MiB` uses binary units and 512 MiB equals 536,870,912 bytes. CPU percentage counts one fully busy core as 100% and requires two samples, so the first snapshot has no percentage.

## Images, storage, and networking

Import one archive or supply archives in base-to-top order with `nano image import base.tar application.tar --name app`. Images are local tar or gzip-compressed tar archives. The store shares layers with identical SHA-256 archive digests. Use `nano image verify NAME` to check stored paths, permissions, and contents against the import manifest. `nano images`, `nano image inspect`, `nano image tag`, and `nano image rm` manage image names. Each container keeps a reference to its layers and retains a private writable OverlayFS upper directory across restarts.

Use `nano ps -a` to see completed containers and `nano start --attach NAME` to restart in the foreground. `nano system df` reports allocated filesystem blocks. `nano system check` reports missing layers, stale metadata, and untracked cgroups. `nano system prune --force` reclaims unreferenced layers and abandoned staging directories.

By default, every container gets a fresh network namespace with loopback enabled. With `--network bridge` and `iproute2` available, containers using the same state directory join a runtime-managed bridge using addresses from `10.88.0.0/24`. The bridge carries traffic between those containers without configuring host routes, forwarding, or NAT.

## Isolation and security

A host supervisor creates the namespaces and places the blocked init process in its cgroup before startup. The init process mounts the image layers, switches root with `pivot_root`, detaches the previous root, and mounts private proc and device filesystems. It forwards signals and reaps children. Before executing the workload, it closes inherited descriptors, drops Linux capabilities, sets `no_new_privs`, and applies a seccomp filter. Detached output is timestamped and rotated at 1 MiB, with one prior file retained.

NanoRuntime is experimental and intended for trusted workloads inside a dedicated Linux environment. Rootless operation, OCI registry pulls, external networking, and port publishing are outside the current runtime. Images can contain symbolic links for use after pivot, while import rejects symlink traversal, unsafe hard links, special device entries, and absolute or parent-traversing archive paths. `inspect` shows the names of configured environment variables. The owner-only state directory retains their values for restart.

## Testing and benchmarks

GitHub Actions builds Debug, Release, and ASan/UBSan variants, checks formatting, and runs Clang static analysis. The privileged suite exercises the runtime in a delegated Ubuntu VM. To reproduce it, configure with `cmake --preset release -DNANO_INTEGRATION_TESTS=ON`, rebuild, and run `ctest --test-dir build/release -L integration -V` from the delegated service.

The hosted release benchmark recorded a 13.57 ms median startup across 100 prepared-image runs, with p95 of 65.49 ms and p99 of 153.34 ms. The kernel OOM-killed the bounded workload in all 50 trials at 512 MiB with zero swap. Across 20 containers per pattern, allocated storage savings ranged from 50.42% for changes to a large existing file to 94.80% for read-only workloads. Large existing-file writes trigger OverlayFS copy-up, which increases upper-layer usage. See the [benchmark reproduction commands](docs/benchmarks.md) and [raw run artifacts](https://github.com/huuphatnguyen290/Mini-Container-Runtime/actions/runs/47481359304).

## License

[MIT](LICENSE)
