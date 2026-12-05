#include "nano/supervisor.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "nano/isolation.hpp"

namespace nano {
namespace {

constexpr std::array forwarded{SIGTERM, SIGINT, SIGQUIT, SIGHUP, SIGUSR1, SIGUSR2};

void handle_init_signal(int) {}

class RotatingLog {
   public:
    explicit RotatingLog(fs::path path) : path_(std::move(path)) {
        if (!path_.empty()) {
            open();
        }
    }

    void append(std::string_view bytes) {
        std::string stamped;
        const auto stamp = clock_stamp();
        while (!bytes.empty()) {
            if (new_line_) {
                stamped += stamp + " ";
            }
            const auto newline = bytes.find('\n');
            const auto length = newline == bytes.npos ? bytes.size() : newline + 1;
            stamped += bytes.substr(0, length);
            bytes.remove_prefix(length);
            new_line_ = newline != std::string_view::npos;
        }
        constexpr std::uint64_t maximum = 1024 * 1024;
        if (size_ + stamped.size() > maximum) {
            file_.reset();
            fs::rename(path_, path_.string() + ".1");
            open();
        }
        write_all(file_.get(), stamped);
        size_ += stamped.size();
    }

   private:
    void open() {
        file_ = open_fd(path_, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
        struct stat metadata {};
        if (::fstat(file_.get(), &metadata) != 0) {
            system_error("stat container log");
        }
        size_ = static_cast<std::uint64_t>(metadata.st_size);
    }

    fs::path path_;
    Fd file_;
    std::uint64_t size_ = 0;
    bool new_line_ = true;
};

[[noreturn]] void run_application(Fd& errors, const std::vector<std::string>& command,
                                  const std::vector<std::string>& environment) {
    try {
        ::signal(SIGPIPE, SIG_DFL);
        for (const int signal : forwarded) {
            struct sigaction action {};
            action.sa_handler = SIG_DFL;
            ::sigemptyset(&action.sa_mask);
            if (::sigaction(signal, &action, nullptr) < 0) {
                system_error("reset workload signal handler");
            }
        }
        sigset_t empty;
        ::sigemptyset(&empty);
        if (::sigprocmask(SIG_SETMASK, &empty, nullptr) != 0) {
            system_error("unblock workload signals");
        }
        execute_workload(command, environment);
    } catch (const std::exception& error) {
        try {
            write_all(errors.get(), error.what());
        } catch (...) {
        }
    }
    ::_exit(127);
}

}  // namespace

Signals::Signals(bool namespace_init) {
    sigset_t mask;
    ::sigemptyset(&mask);
    for (int signal : forwarded) {
        ::sigaddset(&mask, signal);
        if (namespace_init) {
            struct sigaction action {};
            action.sa_handler = handle_init_signal;
            ::sigemptyset(&action.sa_mask);
            if (::sigaction(signal, &action, nullptr) == -1) {
                system_error("install namespace init signal handler");
            }
        }
    }
    ::sigaddset(&mask, SIGCHLD);
    if (!namespace_init) {
        ::sigaddset(&mask, SIGWINCH);
    }
    if (::sigprocmask(SIG_BLOCK, &mask, &old_) < 0) {
        system_error("block signals");
    }
    fd_ = Fd(::signalfd(-1, &mask, SFD_CLOEXEC));
    if (!fd_) {
        const int error = errno;
        ::sigprocmask(SIG_SETMASK, &old_, nullptr);
        system_error("create signal descriptor", error);
    }
}

Signals::~Signals() { ::sigprocmask(SIG_SETMASK, &old_, nullptr); }

void Signals::restore() const {
    if (::sigprocmask(SIG_SETMASK, &old_, nullptr) != 0) {
        system_error("restore signal mask");
    }
}

int Signals::receive() const {
    signalfd_siginfo event{};
    if (retry_read(fd_.get(), &event, sizeof(event)) != sizeof(event)) {
        system_error("read signal notification");
    }
    return static_cast<int>(event.ssi_signo);
}

int supervise_workload(Fd& errors, const std::vector<std::string>& command,
                       const std::vector<std::string>& environment) {
    if (::getpid() != 1) {
        throw std::runtime_error("container supervisor must run as PID 1 in its namespace");
    }
    Signals signals(true);
    restrict_workload();

    const auto workload = ::fork();
    if (workload < 0) {
        system_error("fork container workload");
    }
    if (workload == 0) {
        run_application(errors, command, environment);
    }
    errors.reset();

    while (true) {
        const int event = signals.receive();
        if (event != SIGCHLD) {
            // PID 1 can address only tasks in this PID namespace.
            ::kill(-1, event);
            continue;
        }
        while (true) {
            int status;
            const auto pid = ::waitpid(-1, &status, WNOHANG);
            if (pid == workload) {
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            if (pid <= 0) {
                if (pid == -1 && errno == EINTR) {
                    continue;
                }
                break;
            }
        }
    }
}

int supervise_exec(Fd& errors, const std::vector<std::string>& command,
                   const std::vector<std::string>& environment) {
    Signals signals(false);
    restrict_workload();
    const auto application = ::fork();
    if (application < 0) {
        system_error("fork exec workload");
    }
    if (application == 0) {
        run_application(errors, command, environment);
    }
    errors.reset();
    for (;;) {
        const int signal = signals.receive();
        if (signal == SIGCHLD) {
            int status;
            pid_t exited;
            do {
                exited = ::waitpid(application, &status, WNOHANG);
            } while (exited < 0 && errno == EINTR);
            if (exited == application) {
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            if (exited < 0) {
                system_error("wait for exec workload");
            }
        } else if (signal != SIGWINCH) {
            // The direct child still reserves its PID until waitpid reaps it.
            ::kill(application, signal);
        }
    }
}

void monitor_workload(const ProcessIdentity& identity, int output, const fs::path& log_file,
                      const Signals* signals) {
    auto pidfd = identity.open_live();
    RotatingLog log(output < 0 ? fs::path{} : log_file);
    pollfd descriptors[]{{pidfd.get(), POLLIN, 0},
                         {output, POLLIN, 0},
                         {signals ? signals->descriptor() : -1, POLLIN, 0}};
    while (descriptors[0].fd >= 0 || descriptors[1].fd >= 0) {
        const int events = ::poll(descriptors, 3, -1);
        if (events < 0) {
            if (errno == EINTR) {
                continue;
            }
            system_error("monitor container");
        }
        if (descriptors[2].revents & POLLIN) {
            const int signal = signals->receive();
            if (signal != SIGCHLD && signal != SIGWINCH && descriptors[0].fd >= 0) {
                signal_process(pidfd.get(), signal);
            }
        }
        if (descriptors[0].revents) {
            descriptors[0].fd = -1;
        }
        if (descriptors[1].revents) {
            std::array<char, 8192> buffer{};
            const auto size = retry_read(output, buffer.data(), buffer.size());
            if (size < 0) {
                system_error("read container output");
            }
            if (size == 0) {
                descriptors[1].fd = -1;
            } else {
                log.append({buffer.data(), static_cast<std::size_t>(size)});
            }
        }
    }
}

}  // namespace nano
