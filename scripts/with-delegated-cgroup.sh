#!/usr/bin/env bash
set -euo pipefail

# Run only inside a service explicitly delegated to NanoRuntime by systemd.
readonly relative=$(sed -n 's/^0:://p' /proc/self/cgroup)
case "$relative" in
  /system.slice/nano-verification-*.service) ;;
  *) echo "Run this script inside a dedicated nano-verification-* systemd service." >&2; exit 77 ;;
esac
readonly parent="/sys/fs/cgroup$relative"
mkdir "$parent/supervisor"
echo "$$" > "$parent/supervisor/cgroup.procs"
echo '+cpu +memory +pids' > "$parent/cgroup.subtree_control"
export NANO_CGROUP_PARENT="$parent"
exec "$@"
