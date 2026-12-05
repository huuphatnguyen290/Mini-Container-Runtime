#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <iostream>
#include <nlohmann/json.hpp>
#include <thread>

#include "nano/containers.hpp"

namespace nano {
namespace {

Fd open_log(const fs::path& path) {
    try {
        return open_fd(path, O_RDONLY | O_NOFOLLOW);
    } catch (const std::system_error& error) {
        if (error.code().value() != ENOENT) {
            throw;
        }
        return Fd{};
    }
}

ino_t inode(int fd) {
    struct stat metadata {};
    if (::fstat(fd, &metadata) < 0) {
        system_error("stat container output");
    }
    return metadata.st_ino;
}

void stream_log(int fd) {
    std::array<char, 8192> buffer{};
    for (;;) {
        const auto count = retry_read(fd, buffer.data(), buffer.size());
        if (count < 0) {
            system_error("read container output");
        }
        if (count == 0) {
            std::cout.flush();
            return;
        }
        std::cout.write(buffer.data(), count);
    }
}

std::string_view last_lines(std::string_view output, unsigned tail) {
    auto start = output.size();
    if (start != 0 && output.back() == '\n') {
        --start;
    }
    while (start > 0 && tail > 0) {
        const auto newline = output.rfind('\n', start - 1);
        if (newline == output.npos) {
            return output;
        }
        start = newline;
        --tail;
    }
    return tail == 0 ? output.substr(start + (start < output.size() ? 1 : 0)) : output;
}

}  // namespace

void Containers::logs(std::string_view identifier, std::optional<unsigned> tail, bool follow) {
    auto metadata = inspect(identifier);
    const auto id = metadata.at("id").get<std::string>();
    const auto directory = store_.container(id);
    const auto path = directory / "output.log";
    auto previous = open_log(directory / "output.log.1");
    auto current = open_log(path);
    std::string output;
    if (previous) {
        output += read_all(previous.get(), 2 * 1024 * 1024);
    }
    if (current && (!previous || inode(previous.get()) != inode(current.get()))) {
        output += read_all(current.get(), 2 * 1024 * 1024);
    } else if (previous) {
        current = std::move(previous);
    }
    if (!tail || *tail > 0) {
        std::cout << (tail ? last_lines(output, *tail) : std::string_view(output));
    }
    std::cout.flush();

    while (follow) {
        if (current) {
            stream_log(current.get());
        }
        auto next = open_log(path);
        if (next && (!current || inode(next.get()) != inode(current.get()))) {
            if (current) {
                stream_log(current.get());
            }
            stream_log(next.get());
            current = std::move(next);
        }
        metadata = inspect(id);
        const auto status = metadata.at("status");
        if (status == "stopped" || status == "failed" || status == "created") {
            if (current) {
                stream_log(current.get());
            }
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

}  // namespace nano
