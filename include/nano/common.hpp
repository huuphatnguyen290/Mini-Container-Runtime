#pragma once

#include <cerrno>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace nano {

namespace fs = std::filesystem;

[[noreturn]] inline void system_error(const std::string& operation, int error = errno) {
    throw std::system_error(error, std::generic_category(), operation);
}

class Fd {
   public:
    explicit Fd(int value = -1) noexcept : value_(value) {}
    ~Fd();
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(other.release()) {}
    Fd& operator=(Fd&& other) noexcept;
    int get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ >= 0; }
    int release() noexcept { return std::exchange(value_, -1); }
    void reset() noexcept;

   private:
    int value_;
};

Fd open_fd(const fs::path& path, int flags, unsigned mode = 0);
void write_all(int fd, std::string_view bytes);
std::string read_all(int fd, std::size_t maximum = 1024 * 1024);
std::string read_text(const fs::path& path);
ssize_t retry_read(int fd, void* buffer, std::size_t size);
std::string random_id();
bool valid_name(std::string_view name);
void require_name(std::string_view name);
std::string clock_stamp();
std::uint64_t boot_time_ns();
std::string environment(const char* key, std::string fallback = {});

}  // namespace nano
