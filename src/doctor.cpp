#include "nano/doctor.hpp"

#include <linux/capability.h>
#include <linux/magic.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>

#include "nano/common.hpp"
#include "nano/process.hpp"

namespace nano {
namespace {

int probe_namespace(int flag) {
    auto child = Child::spawn(0, [flag](Fd&) { return ::unshare(flag) == 0 ? 0 : errno; });
    child.start();
    return child.wait();
}

std::string status_word(int error) {
    return error == 0 ? "Available" : std::generic_category().message(error);
}

bool has_word(const fs::path& file, std::string_view word) {
    std::ifstream stream(file);
    for (std::string token; stream >> token;) {
        if (token == word) {
            return true;
        }
    }
    return false;
}

unsigned long long effective_capabilities() {
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (line.starts_with("CapEff:")) {
            unsigned long long bits = 0;
            std::istringstream(line.substr(7)) >> std::hex >> bits;
            return bits;
        }
    }
    return 0;
}

}  // namespace

int doctor(bool json) {
    ::utsname kernel{};
    if (::uname(&kernel) < 0) {
        system_error("uname");
    }
    nlohmann::ordered_json checks;
    checks["Linux kernel"] = kernel.release;
    bool namespaces = true;
    for (const auto& [name, flag] :
         std::array<std::pair<const char*, int>, 5>{{{"PID namespaces", CLONE_NEWPID},
                                                     {"Mount namespaces", CLONE_NEWNS},
                                                     {"Network namespaces", CLONE_NEWNET},
                                                     {"UTS namespaces", CLONE_NEWUTS},
                                                     {"IPC namespaces", CLONE_NEWIPC}}}) {
        const int result = probe_namespace(flag);
        checks[name] = status_word(result);
        namespaces = namespaces && result == 0;
    }
    checks["User namespaces"] = status_word(probe_namespace(CLONE_NEWUSER));

    const auto parent = fs::path(environment("NANO_CGROUP_PARENT", "/sys/fs/cgroup"));
    struct statfs cgroup_fs {};
    const bool unified =
        ::statfs(parent.c_str(), &cgroup_fs) == 0 && cgroup_fs.f_type == CGROUP2_SUPER_MAGIC;
    checks["cgroups v2"] = unified ? "Available" : "Unavailable";
    const bool cpu = unified && has_word(parent / "cgroup.subtree_control", "cpu");
    const bool memory = unified && has_word(parent / "cgroup.subtree_control", "memory");
    const bool pids = unified && has_word(parent / "cgroup.subtree_control", "pids");
    checks["CPU controller enabled"] = cpu;
    checks["Memory controller enabled"] = memory;
    checks["PIDs controller enabled"] = pids;
    const bool delegated = !environment("NANO_CGROUP_PARENT").empty() && unified &&
                           ::access(parent.c_str(), W_OK | X_OK) == 0 &&
                           ::access((parent / "cgroup.procs").c_str(), W_OK) == 0;
    checks["Cgroup access"] = delegated ? "Write access detected" : "Delegated parent required";

    const auto capabilities = effective_capabilities();
    constexpr unsigned long long required = (1ULL << CAP_SYS_ADMIN) | (1ULL << CAP_NET_ADMIN) |
                                            (1ULL << CAP_SETPCAP) | (1ULL << CAP_MKNOD);
    const bool privileged = ::geteuid() == 0 && (capabilities & required) == required;
    checks["Required capabilities"] = privileged ? "Available" : "Unavailable";
    const bool overlay = has_word("/proc/filesystems", "overlay");
    checks["OverlayFS"] = overlay ? "Registered in kernel" : "Not registered";
    const bool seccomp = ::prctl(PR_GET_SECCOMP, 0L, 0L, 0L, 0L) >= 0;
    checks["Seccomp"] = seccomp ? "Available" : "Unavailable";
    Fd network(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    checks["IPv4 sockets"] = static_cast<bool>(network);

    const auto state = fs::absolute(environment("NANO_STATE_DIR", "/var/lib/nano-runtime"));
    auto probe = state;
    while (!fs::exists(probe) && probe != probe.root_path()) {
        probe = probe.parent_path();
    }
    struct statvfs space {};
    struct statfs storage_fs {};
    const bool size_known = ::statvfs(probe.c_str(), &space) == 0;
    const bool storage_known = ::statfs(probe.c_str(), &storage_fs) == 0;
    const bool suitable = storage_known && storage_fs.f_type != NFS_SUPER_MAGIC &&
                          storage_fs.f_type != MSDOS_SUPER_MAGIC;
    checks["Storage probe"] = probe.string();
    checks["Storage filesystem"] =
        suitable ? "Requires OverlayFS mount verification" : "Unavailable or incompatible";
    checks["Disk bytes available"] = size_known
                                         ? nlohmann::json(1ULL * space.f_bavail * space.f_frsize)
                                         : nlohmann::json(nullptr);
    checks["Rootless execution"] = "Unimplemented";

    const bool ready = namespaces && unified && cpu && memory && pids && delegated && privileged &&
                       overlay && seccomp && network && suitable && size_known &&
                       space.f_bavail != 0;
    const char* summary = ready ? "Preflight checks passed" : "Requirements missing";
    if (json) {
        checks["Environment status"] = summary;
        std::cout << checks.dump(2) << '\n';
    } else {
        std::cout << "NanoRuntime environment check\n\n";
        for (const auto& [key, value] : checks.items()) {
            std::cout << std::left << std::setw(28) << key
                      << (value.is_string() ? value.get<std::string>() : value.dump()) << '\n';
        }
        std::cout << "\nEnvironment status: " << summary << '\n';
    }
    return ready ? 0 : 1;
}

}  // namespace nano
