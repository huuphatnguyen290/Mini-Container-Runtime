#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <stdexcept>

#include "nano/isolation.hpp"

namespace nano {
namespace {

void mount_fs(const char* source, const fs::path& target, const char* type, unsigned long flags,
              const char* options = nullptr) {
    if (::mount(source, target.c_str(), type, flags, options) != 0) {
        system_error("mount " + target.string());
    }
}

void mountpoint(const fs::path& path) {
    if (::mkdir(path.c_str(), 0755) == -1 && errno != EEXIST) {
        system_error("create mount point " + path.string());
    }
    if (fs::symlink_status(path).type() != fs::file_type::directory) {
        throw std::runtime_error("mount point must be a real directory: " + path.string());
    }
}

void device(const fs::path& path, unsigned major, unsigned minor) {
    if (::mknod(path.c_str(), S_IFCHR | 0666, makedev(major, minor)) != 0 ||
        ::chmod(path.c_str(), 0666) != 0) {
        system_error("create private container device " + path.string());
    }
}

}  // namespace

void mount_container_root(const fs::path& container, const std::vector<fs::path>& layers,
                          const fs::path& workdir, bool read_only) {
    if (layers.empty()) {
        throw std::invalid_argument("no root filesystem layers");
    }
    mount_fs(nullptr, "/", nullptr, MS_PRIVATE | MS_REC);
    const auto merged = container / "merged";
    std::string options = "lowerdir=";
    for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer) {
        if (fs::symlink_status(*layer).type() != fs::file_type::directory) {
            throw std::runtime_error("missing or invalid image layer " + layer->string());
        }
        if (layer != layers.rbegin()) {
            options += ':';
        }
        options += layer->string();
    }
    options += ",upperdir=" + (container / "upper").string();
    options += ",workdir=" + (container / "work").string();
    options += ",index=off,metacopy=off";
    mount_fs("overlay", merged, "overlay", MS_NOSUID | MS_NODEV, options.c_str());

    // Stacking the old root at the new root avoids an image-controlled put_old path.
    if (::chdir(merged.c_str()) < 0 || ::syscall(SYS_pivot_root, ".", ".") < 0 ||
        ::umount2(".", MNT_DETACH) < 0 || ::chdir("/") < 0) {
        system_error("pivot to container root");
    }
    mountpoint("/proc");
    mountpoint("/dev");
    mountpoint("/tmp");
    mount_fs("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_RDONLY);
    mount_fs("tmpfs", "/dev", "tmpfs", MS_NOSUID | MS_NOEXEC, "mode=0755,size=1m");
    device("/dev/null", 1, 3);
    device("/dev/zero", 1, 5);
    device("/dev/full", 1, 7);
    device("/dev/random", 1, 8);
    device("/dev/urandom", 1, 9);
    device("/dev/tty", 5, 0);
    mountpoint("/dev/pts");
    mount_fs("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC,
             "newinstance,ptmxmode=0666,mode=0620,gid=5");
    fs::create_symlink("pts/ptmx", "/dev/ptmx");
    fs::create_symlink("/proc/self/fd", "/dev/fd");
    fs::create_symlink("/proc/self/fd/0", "/dev/stdin");
    fs::create_symlink("/proc/self/fd/1", "/dev/stdout");
    fs::create_symlink("/proc/self/fd/2", "/dev/stderr");
    mount_fs("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777,size=64m");
    if (read_only) {
        mount_fs(nullptr, "/", nullptr, MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV);
    }
    if (::chdir(workdir.c_str()) < 0) {
        system_error("set working directory " + workdir.string());
    }
}

}  // namespace nano
