#include "nano/common.hpp"

#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <ctime>
#include <stdexcept>

namespace nano {

Fd::~Fd() { reset(); }

Fd& Fd::operator=(Fd&& other) noexcept {
    if (this != &other) {
        reset();
        value_ = other.release();
    }
    return *this;
}

void Fd::reset() noexcept {
    if (*this) {
        // Linux releases the descriptor even if close reports EINTR.
        ::close(release());
    }
}

Fd open_fd(const fs::path& path, int flags, unsigned mode) {
    int fd;
    do {
        fd = ::open(path.c_str(), flags | O_CLOEXEC, mode);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        system_error("open " + path.string());
    }
    return Fd(fd);
}

void write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto count = ::write(fd, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            system_error("write", count == 0 ? EIO : errno);
        }
        bytes.remove_prefix(static_cast<std::size_t>(count));
    }
}

ssize_t retry_read(int fd, void* buffer, std::size_t size) {
    ssize_t count;
    do {
        count = ::read(fd, buffer, size);
    } while (count < 0 && errno == EINTR);
    return count;
}

std::string read_all(int fd, std::size_t maximum) {
    std::string result;
    std::array<char, 4096> buffer{};
    while (true) {
        const auto count = retry_read(fd, buffer.data(), buffer.size());
        if (count < 0) {
            system_error("read");
        }
        if (count == 0) {
            return result;
        }
        const auto length = static_cast<std::size_t>(count);
        if (length > maximum - result.size()) {
            throw std::runtime_error("file exceeds the permitted size");
        }
        result.append(buffer.data(), length);
    }
}

std::string read_text(const fs::path& path) {
    return read_all(open_fd(path, O_RDONLY | O_NOFOLLOW).get());
}

std::string random_id() {
    std::array<unsigned char, 16> bytes{};
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = ::getrandom(bytes.data() + offset, bytes.size() - offset, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            system_error("getrandom", count == 0 ? EIO : errno);
        }
        offset += static_cast<std::size_t>(count);
    }
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 0x0f];
    }
    return result;
}

bool valid_name(std::string_view name) {
    constexpr std::string_view alnum =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    return !name.empty() && name.size() <= 64 && alnum.find(name.front()) != alnum.npos &&
           name.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == name.npos;
}

void require_name(std::string_view name) {
    if (!valid_name(name)) {
        throw std::invalid_argument("invalid name: " + std::string(name));
    }
}

std::string clock_stamp() {
    const auto now = std::time(nullptr);
    std::tm utc{};
    if (!::gmtime_r(&now, &utc)) {
        system_error("gmtime_r");
    }
    std::array<char, 32> result{};
    std::strftime(result.data(), result.size(), "%FT%TZ", &utc);
    return result.data();
}

std::uint64_t boot_time_ns() {
    timespec time{};
    if (::clock_gettime(CLOCK_BOOTTIME, &time) != 0) {
        system_error("read boot clock");
    }
    return static_cast<std::uint64_t>(time.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(time.tv_nsec);
}

std::string environment(const char* key, std::string fallback) {
    const char* value = std::getenv(key);
    return value && *value ? value : std::move(fallback);
}

}  // namespace nano
