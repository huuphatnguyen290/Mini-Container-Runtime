#include "nano/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace nano {
namespace {

struct Launch {
    ChildMain main;
    Fd parent_gate;
    Fd child_gate;
    Fd read_errors;
    Fd write_errors;
};

int child_entry(void* data) {
    auto& launch = *static_cast<Launch*>(data);
    launch.parent_gate.reset();
    launch.read_errors.reset();
    char command = 0;
    if (retry_read(launch.child_gate.get(), &command, 1) != 1 || command != 'S') {
        return 125;
    }
    launch.child_gate.reset();
    // Keep the error channel open until the callback succeeds or replaces the process.
    auto errors = std::move(launch.write_errors);
    try {
        return launch.main(errors);
    } catch (const std::exception& error) {
        try {
            write_all(errors.get(), error.what());
        } catch (...) {
        }
        return 125;
    }
}

std::string process_start_time(pid_t pid) {
    auto line = read_text(fs::path("/proc") / std::to_string(pid) / "stat");
    const auto end_of_name = line.rfind(')');
    if (end_of_name == std::string::npos) {
        throw std::runtime_error("invalid /proc process stat");
    }
    std::istringstream fields(line.substr(end_of_name + 1));
    std::string value;
    for (int field = 3; field <= 22; ++field) {
        if (!(fields >> value)) {
            throw std::runtime_error("truncated /proc process stat");
        }
    }
    return value;
}

}  // namespace

Child::Child(pid_t pid, Fd gate, Fd errors)
    : pid_(pid), gate_(std::move(gate)), errors_(std::move(errors)) {}

Child::Child(Child&& other) noexcept
    : Child(std::exchange(other.pid_, -1), std::move(other.gate_), std::move(other.errors_)) {}

Child::~Child() {
    if (pid_ > 0) {
        gate_.reset();
        // An unreaped direct child reserves its PID, including after it exits.
        ::kill(pid_, SIGKILL);
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

Child Child::spawn(int namespace_flags, ChildMain main) {
    int sockets[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0) {
        system_error("socketpair");
    }
    Launch launch{std::move(main), Fd(sockets[0]), Fd(sockets[1]), Fd{}, Fd{}};
    int errors[2];
    if (::pipe2(errors, O_CLOEXEC) < 0) {
        system_error("pipe2");
    }
    launch.read_errors = Fd(errors[0]);
    launch.write_errors = Fd(errors[1]);

    std::vector<std::max_align_t> stack((1024 * 1024) / sizeof(std::max_align_t));
    const auto pid =
        ::clone(child_entry, stack.data() + stack.size(), namespace_flags | SIGCHLD, &launch);
    if (pid < 0) {
        system_error("clone");
    }
    return Child(pid, std::move(launch.parent_gate), std::move(launch.read_errors));
}

void Child::start() {
    ssize_t size;
    do {
        size = ::send(gate_.get(), "S", 1, MSG_NOSIGNAL);
    } while (size < 0 && errno == EINTR);
    if (size != 1) {
        system_error("release child", size == 0 ? EPIPE : errno);
    }
    gate_.reset();
}

void Child::await_exec(bool require_exec_attempt) {
    const auto result = read_all(errors_.get());
    errors_.reset();
    std::string_view message(result);
    const bool attempted = !message.empty() && message.front() == '\0';
    if (attempted) {
        message.remove_prefix(1);
    }
    if (!message.empty()) {
        throw std::runtime_error("container startup: " + std::string(message));
    }
    if (require_exec_attempt && !attempted) {
        throw std::runtime_error("container process exited before attempting exec");
    }
}

void mark_exec_attempt(int startup_fd) { write_all(startup_fd, std::string_view("\0", 1)); }

int Child::wait() {
    const int code = wait_exit(pid_);
    pid_ = -1;
    return code;
}

ProcessIdentity ProcessIdentity::capture(pid_t pid) {
    if (pid <= 0) {
        throw std::invalid_argument("invalid process ID");
    }
    return {pid, read_text("/proc/sys/kernel/random/boot_id"), process_start_time(pid)};
}

Fd ProcessIdentity::open_live() const {
    if (pid <= 0 || read_text("/proc/sys/kernel/random/boot_id") != boot_id) {
        return Fd{};
    }
    Fd fd(static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)));
    if (!fd) {
        if (errno == ESRCH) {
            return Fd{};
        }
        system_error("pidfd_open");
    }
    try {
        if (process_start_time(pid) != start_time) {
            return Fd{};
        }
    } catch (const std::system_error& error) {
        if (error.code().value() == ENOENT || error.code().value() == ESRCH) {
            return Fd{};
        }
        throw;
    }
    pollfd ready{fd.get(), POLLIN, 0};
    int status;
    do {
        status = ::poll(&ready, 1, 0);
    } while (status < 0 && errno == EINTR);
    if (status < 0) {
        system_error("poll pidfd");
    }
    return status == 0 ? std::move(fd) : Fd{};
}

bool signal_process(int pidfd, int signal) {
    if (::syscall(SYS_pidfd_send_signal, pidfd, signal, nullptr, 0) == 0) {
        return true;
    }
    if (errno == ESRCH) {
        return false;
    }
    system_error("pidfd_send_signal");
}

int wait_exit(pid_t pid) {
    int status;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            system_error("waitpid");
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

}  // namespace nano
