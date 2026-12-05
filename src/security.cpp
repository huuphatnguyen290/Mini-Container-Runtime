#include <grp.h>
#include <linux/capability.h>
#include <linux/securebits.h>
#include <sched.h>
#include <seccomp.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <climits>
#include <memory>

#include "nano/isolation.hpp"
#include "nano/process.hpp"

namespace nano {
namespace {

void check_seccomp(int status, const char* operation) {
    if (status < 0) {
        system_error(operation, -status);
    }
}

void add_syscall_rule(scmp_filter_ctx filter, const char* name, std::uint32_t action) {
    const int number = seccomp_syscall_resolve_name(name);
    if (number != __NR_SCMP_ERROR) {
        check_seccomp(seccomp_rule_add(filter, action, number, 0), name);
    }
}

void filter_syscalls() {
    const std::unique_ptr<std::remove_pointer_t<scmp_filter_ctx>, decltype(&seccomp_release)>
        filter(seccomp_init(SCMP_ACT_ALLOW), seccomp_release);
    if (!filter) {
        system_error("initialize seccomp");
    }
    for (const char* syscall : {"mount",
                                "umount2",
                                "pivot_root",
                                "move_mount",
                                "open_tree",
                                "fsopen",
                                "fsconfig",
                                "fsmount",
                                "fspick",
                                "mount_setattr",
                                "setns",
                                "unshare",
                                "ptrace",
                                "process_vm_readv",
                                "process_vm_writev",
                                "pidfd_getfd",
                                "bpf",
                                "perf_event_open",
                                "userfaultfd",
                                "open_by_handle_at",
                                "keyctl",
                                "add_key",
                                "request_key",
                                "io_uring_setup",
                                "io_uring_enter",
                                "io_uring_register",
                                "reboot",
                                "kexec_load",
                                "kexec_file_load",
                                "init_module",
                                "finit_module",
                                "delete_module",
                                "swapon",
                                "swapoff"}) {
        add_syscall_rule(filter.get(), syscall, SCMP_ACT_ERRNO(EPERM));
    }
    add_syscall_rule(filter.get(), "clone3", SCMP_ACT_ERRNO(ENOSYS));
    // The two supported architectures use flags as the first clone argument.
    for (unsigned long flag : {CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS, CLONE_NEWIPC,
                               CLONE_NEWUSER, CLONE_NEWPID, CLONE_NEWNET}) {
        check_seccomp(seccomp_rule_add(filter.get(), SCMP_ACT_ERRNO(EPERM), SCMP_SYS(clone), 1,
                                       SCMP_A0(SCMP_CMP_MASKED_EQ, flag, flag)),
                      "filter namespace clone flags");
    }
    for (int domain : {AF_PACKET, AF_VSOCK, AF_BLUETOOTH, AF_XDP}) {
        check_seccomp(seccomp_rule_add(filter.get(), SCMP_ACT_ERRNO(EPERM), SCMP_SYS(socket), 1,
                                       SCMP_A0(SCMP_CMP_EQ, static_cast<scmp_datum_t>(domain))),
                      "filter socket domain");
    }
    for (unsigned long request : {TIOCSTI, TIOCLINUX}) {
        check_seccomp(seccomp_rule_add(filter.get(), SCMP_ACT_ERRNO(EPERM), SCMP_SYS(ioctl), 1,
                                       SCMP_A1(SCMP_CMP_EQ, request)),
                      "filter terminal input injection");
    }
    check_seccomp(seccomp_load(filter.get()), "load seccomp profile");
}

}  // namespace

void close_inherited_fds(int startup_fd) {
    auto close_range = [](unsigned first, unsigned last) {
        if (first <= last && ::syscall(SYS_close_range, first, last, 0) != 0) {
            system_error("close inherited descriptors");
        }
    };
    if (startup_fd > 2) {
        close_range(3, static_cast<unsigned>(startup_fd - 1));
        close_range(static_cast<unsigned>(startup_fd) + 1, UINT_MAX);
    } else {
        close_range(3, UINT_MAX);
    }
}

bool has_container_capabilities() {
    if (::geteuid() != 0) {
        return false;
    }
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct capabilities[2]{};
    if (::syscall(SYS_capget, &header, capabilities) != 0) {
        system_error("read effective capabilities");
    }
    for (unsigned cap :
         {CAP_SYS_ADMIN, CAP_NET_ADMIN, CAP_SYS_CHROOT, CAP_SETPCAP, CAP_MKNOD, CAP_SETGID}) {
        if ((capabilities[cap / 32].effective & (1U << (cap % 32))) == 0) {
            return false;
        }
    }
    return true;
}

void restrict_workload() {
    if (::setgroups(0, nullptr) != 0) {
        system_error("clear supplementary groups");
    }
    for (int capability = 0; ::prctl(PR_CAPBSET_READ, capability, 0L, 0L, 0L) >= 0; ++capability) {
        if (::prctl(PR_CAPBSET_DROP, capability, 0L, 0L, 0L) != 0) {
            system_error("drop capability from bounding set");
        }
    }
    constexpr unsigned security = SECBIT_NOROOT | SECBIT_NOROOT_LOCKED | SECBIT_NO_SETUID_FIXUP |
                                  SECBIT_NO_SETUID_FIXUP_LOCKED;
    if (::prctl(PR_SET_SECUREBITS, security, 0L, 0L, 0L) != 0 ||
        ::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0 ||
        ::prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0 ||
        ::prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) != 0) {
        system_error("restrict workload privileges");
    }
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct capabilities[2]{};
    if (::syscall(SYS_capset, &header, capabilities) != 0) {
        system_error("clear process capabilities");
    }
    filter_syscalls();
}

void execute_workload(const std::vector<std::string>& command,
                      const std::vector<std::string>& environment, int startup_fd) {
    if (command.empty() || command.front().empty()) {
        throw std::invalid_argument("container requires a command");
    }
    std::vector<char*> argv;
    for (const auto& argument : command) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    for (const auto& variable : environment) {
        envp.push_back(const_cast<char*>(variable.c_str()));
    }
    envp.push_back(nullptr);

    mark_exec_attempt(startup_fd);
    if (command.front().find('/') != std::string::npos) {
        ::execve(argv.front(), argv.data(), envp.data());
        system_error("execute " + command.front());
    }
    // Search inside the new root using a fixed path. Never use the host environment.
    bool denied = false;
    for (const auto* path :
         {"/usr/local/sbin/", "/usr/local/bin/", "/usr/sbin/", "/usr/bin/", "/sbin/", "/bin/"}) {
        const auto executable = path + command.front();
        ::execve(executable.c_str(), argv.data(), envp.data());
        if (errno != ENOENT && errno != ENOTDIR && errno != EACCES) {
            system_error("execute " + executable);
        }
        denied = denied || errno == EACCES;
    }
    system_error("execute " + command.front(), denied ? EACCES : ENOENT);
}

}  // namespace nano
