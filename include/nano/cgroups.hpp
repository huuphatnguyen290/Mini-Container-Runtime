#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>

#include "nano/common.hpp"

namespace nano {

struct Limits {
    std::uint64_t memory = 512ULL * 1024 * 1024;
    std::optional<std::uint64_t> memory_high;
    std::uint64_t swap = 0;
    std::uint64_t cpu_quota = 100000;
    unsigned cpu_weight = 100;
    unsigned pids = 128;
};

std::uint64_t parse_bytes(std::string_view input);
std::uint64_t parse_cpu_quota(std::string_view input);
unsigned parse_number(std::string_view input, unsigned minimum, unsigned maximum);
void to_json(nlohmann::json& value, const Limits& limits);
void from_json(const nlohmann::json& value, Limits& limits);

class Cgroup {
   public:
    Cgroup(const fs::path& parent, std::string_view id);
    static fs::path configured_parent();
    const fs::path& path() const noexcept { return path_; }

    void create(const Limits& limits) const;
    void attach(pid_t pid) const;
    nlohmann::json stats() const;
    bool kill() const;
    void remove() const;

   private:
    fs::path path_;
    void write(const char* file, std::string_view value) const;
};

}  // namespace nano
