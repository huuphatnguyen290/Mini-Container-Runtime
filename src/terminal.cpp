#include "nano/terminal.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <cstdlib>

namespace nano {
namespace {

class RawInput {
   public:
    RawInput() {
        if (::isatty(STDIN_FILENO)) {
            if (::tcgetattr(STDIN_FILENO, &original_) < 0) {
                system_error("get local terminal mode");
            }
            auto raw = original_;
            ::cfmakeraw(&raw);
            if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) < 0) {
                system_error("set local terminal to raw mode");
            }
            active_ = true;
        }
    }

    ~RawInput() {
        if (active_) {
            ::tcsetattr(STDIN_FILENO, TCSANOW, &original_);
        }
    }

   private:
    termios original_{};
    bool active_ = false;
};

}  // namespace

Terminal::Terminal() : master_(::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK)) {
    if (!master_ || ::grantpt(master_.get()) < 0 || ::unlockpt(master_.get()) < 0) {
        system_error("allocate container pseudoterminal");
    }
    std::array<char, 128> path{};
    if (const int error = ::ptsname_r(master_.get(), path.data(), path.size()); error != 0) {
        system_error("find container pseudoterminal", error);
    }
    slave_ = open_fd(path.data(), O_RDWR | O_NOCTTY | O_NOFOLLOW);
    resize();
}

void Terminal::attach() {
    master_.reset();
    if (::setsid() < 0 || ::ioctl(slave_.get(), TIOCSCTTY, 0) < 0) {
        system_error("set container controlling terminal");
    }
    for (int fd = 0; fd <= 2; ++fd) {
        if (::dup2(slave_.get(), fd) < 0) {
            system_error("attach container standard streams to pseudoterminal");
        }
    }
    slave_.reset();
}

void Terminal::resize() const {
    winsize window{};
    if (::ioctl(STDIN_FILENO, TIOCGWINSZ, &window) == 0) {
        if (::ioctl(master_.get(), TIOCSWINSZ, &window) < 0 && errno != EIO) {
            system_error("resize container terminal");
        }
    }
}

void Terminal::relay(const ProcessIdentity& process, const Signals& signals) {
    RawInput raw;
    auto pidfd = process.open_live();
    std::array<char, 8192> output{};
    std::array<char, 4096> input{};
    std::string_view pending;
    bool input_open = true;

    while (true) {
        const auto master_events = static_cast<short>(POLLIN | (pending.empty() ? 0 : POLLOUT));
        pollfd descriptors[]{{master_.get(), master_events, 0},
                             {input_open && pending.empty() ? STDIN_FILENO : -1, POLLIN, 0},
                             {signals.descriptor(), POLLIN, 0},
                             {pidfd.get(), POLLIN, 0}};
        if (::poll(descriptors, 4, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            system_error("poll container terminal");
        }
        if (descriptors[2].revents & POLLIN) {
            const int signal = signals.receive();
            if (signal == SIGWINCH) {
                resize();
            } else if (signal != SIGCHLD && pidfd) {
                signal_process(pidfd.get(), signal);
            }
        }
        if (descriptors[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            const auto size = retry_read(master_.get(), output.data(), output.size());
            if (size == 0 || (size < 0 && errno == EIO)) {
                return;
            }
            if (size > 0) {
                write_all(STDOUT_FILENO, {output.data(), static_cast<std::size_t>(size)});
            } else if (errno != EAGAIN) {
                system_error("read container terminal");
            }
        } else if (descriptors[3].revents) {
            return;
        }
        if (descriptors[1].revents & (POLLIN | POLLHUP)) {
            const auto size = retry_read(STDIN_FILENO, input.data(), input.size());
            if (size < 0) {
                system_error("read local terminal");
            }
            if (size == 0) {
                input_open = false;
                input[0] = '\x04';
                pending = {input.data(), 1};
            } else {
                pending = {input.data(), static_cast<std::size_t>(size)};
            }
        }
        if (!pending.empty() && (descriptors[0].revents & POLLOUT)) {
            const auto size = ::write(master_.get(), pending.data(), pending.size());
            if (size > 0) {
                pending.remove_prefix(static_cast<std::size_t>(size));
            } else if (size < 0 && errno != EAGAIN && errno != EINTR && errno != EIO) {
                system_error("write container terminal");
            }
        }
    }
}

}  // namespace nano
