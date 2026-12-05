#include "nano/cgroups.hpp"

#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#include <charconv>
#include <chrono>
#include <limits>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace nano {
namespace {

std::uint64_t parse_unsigned(std::string_view text) {
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        throw std::invalid_argument("expected an unsigned integer: " + std::string(text));
    }
    return value;
}

std::string read_value(const fs::path& path) {
    auto data = read_text(path);
    if (!data.empty() && data.back() == '\n') {
        data.pop_back();
    }
    return data;
}

nlohmann::json read_counters(const fs::path& path) {
    std::istringstream input(read_text(path));
    nlohmann::json counters = nlohmann::json::object();
    std::string key;
    std::uint64_t value;
    while (input >> key >> value) {
        counters[key] = value;
    }
    return counters;
}

}  // namespace

std::uint64_t parse_bytes(std::string_view input) {
    const auto boundary = input.find_first_not_of("0123456789");
    const auto amount = parse_unsigned(input.substr(0, boundary));
    const auto unit = boundary == input.npos ? std::string_view{} : input.substr(boundary);
    std::uint64_t scale = 1;
    if (unit == "KiB") {
        scale = 1024;
    } else if (unit == "MiB") {
        scale = 1024 * 1024;
    } else if (unit == "GiB") {
        scale = 1024ULL * 1024 * 1024;
    } else if (!unit.empty() && unit != "B") {
        throw std::invalid_argument("expected a byte count or a KiB, MiB, or GiB suffix");
    }
    if (amount > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) / scale) {
        throw std::invalid_argument("memory size is too large");
    }
    return amount * scale;
}

std::uint64_t parse_cpu_quota(std::string_view input) {
    const auto point = input.find('.');
    const auto whole = parse_unsigned(input.substr(0, point));
    if (whole > 1024) {
        throw std::invalid_argument("CPU quota must be between 0.01 and 1024");
    }
    auto quota = whole * 100000;
    if (point != input.npos) {
        const auto fraction = input.substr(point + 1);
        if (fraction.empty() || fraction.size() > 5) {
            throw std::invalid_argument("CPU quota accepts up to five decimal places");
        }
        auto units = parse_unsigned(fraction);
        for (auto digits = fraction.size(); digits < 5; ++digits) {
            units *= 10;
        }
        quota += units;
    }
    if (quota < 1000 || quota > 102400000) {
        throw std::invalid_argument("CPU quota must be between 0.01 and 1024");
    }
    return quota;
}

unsigned parse_number(std::string_view input, unsigned minimum, unsigned maximum) {
    const auto number = parse_unsigned(input);
    if (number < minimum || number > maximum) {
        throw std::invalid_argument("number must be between " + std::to_string(minimum) + " and " +
                                    std::to_string(maximum));
    }
    return static_cast<unsigned>(number);
}

void to_json(nlohmann::json& value, const Limits& limits) {
    value = {{"memory", limits.memory},
             {"swap", limits.swap},
             {"cpu_quota", limits.cpu_quota},
             {"cpu_weight", limits.cpu_weight},
             {"pids", limits.pids}};
    if (limits.memory_high) {
        value["memory_high"] = *limits.memory_high;
    }
}

void from_json(const nlohmann::json& value, Limits& limits) {
    limits = Limits{};
    value.at("memory").get_to(limits.memory);
    value.at("swap").get_to(limits.swap);
    value.at("cpu_quota").get_to(limits.cpu_quota);
    value.at("cpu_weight").get_to(limits.cpu_weight);
    value.at("pids").get_to(limits.pids);
    if (value.contains("memory_high")) {
        limits.memory_high = value.at("memory_high").get<std::uint64_t>();
    }
}

fs::path Cgroup::configured_parent() {
    const auto value = environment("NANO_CGROUP_PARENT");
    if (value.empty() || !fs::path(value).is_absolute()) {
        throw std::runtime_error("set NANO_CGROUP_PARENT to an absolute delegated cgroup v2 path");
    }
    const auto parent = fs::canonical(value);
    if (parent == "/sys/fs/cgroup") {
        throw std::runtime_error("configure a dedicated delegated cgroup below /sys/fs/cgroup");
    }
    return parent;
}

Cgroup::Cgroup(const fs::path& parent, std::string_view id) {
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos) {
        throw std::invalid_argument("invalid container ID for cgroup");
    }
    if (!parent.is_absolute()) {
        throw std::invalid_argument("cgroup parent must be absolute");
    }
    path_ = parent / ("nano-" + std::string(id));
}

void Cgroup::write(const char* file, std::string_view value) const {
    auto descriptor = open_fd(path_ / file, O_WRONLY | O_NOFOLLOW);
    write_all(descriptor.get(), value);
}

void Cgroup::create(const Limits& limits) const {
    const auto parent = path_.parent_path();
    struct statfs filesystem {};
    if (::statfs(parent.c_str(), &filesystem) < 0) {
        system_error("stat cgroup parent " + parent.string());
    }
    if (filesystem.f_type != CGROUP2_SUPER_MAGIC) {
        throw std::runtime_error("the delegated parent is outside a cgroup v2 filesystem");
    }
    if (::mkdir(path_.c_str(), 0755) < 0) {
        system_error("create cgroup " + path_.string());
    }
    try {
        write("memory.max", std::to_string(limits.memory));
        if (limits.memory_high) {
            write("memory.high", std::to_string(*limits.memory_high));
        }
        write("memory.swap.max", std::to_string(limits.swap));
        write("cpu.max", std::to_string(limits.cpu_quota) + " 100000");
        write("cpu.weight", std::to_string(limits.cpu_weight));
        write("pids.max", std::to_string(limits.pids));
    } catch (...) {
        ::rmdir(path_.c_str());
        throw;
    }
}

void Cgroup::attach(pid_t pid) const {
    if (pid <= 0) {
        throw std::invalid_argument("invalid PID for cgroup attachment");
    }
    write("cgroup.procs", std::to_string(pid));
}

nlohmann::json Cgroup::stats() const {
    nlohmann::json result{
        {"cpu_max", read_value(path_ / "cpu.max")},
        {"cpu", read_counters(path_ / "cpu.stat")},
        {"memory_max", parse_unsigned(read_value(path_ / "memory.max"))},
        {"memory_current", parse_unsigned(read_value(path_ / "memory.current"))},
        {"swap_max", parse_unsigned(read_value(path_ / "memory.swap.max"))},
        {"memory_events", read_counters(path_ / "memory.events")},
        {"memory_stat", read_counters(path_ / "memory.stat")},
        {"memory_high", read_value(path_ / "memory.high")},
        {"pids_current", parse_unsigned(read_value(path_ / "pids.current"))},
        {"pids_max", parse_unsigned(read_value(path_ / "pids.max"))},
        {"pids_events", read_counters(path_ / "pids.events")},
    };
    if (fs::exists(path_ / "memory.peak")) {
        result["memory_peak"] = parse_unsigned(read_value(path_ / "memory.peak"));
    }
    return result;
}

bool Cgroup::kill() const {
    try {
        write("cgroup.kill", "1");
        return true;
    } catch (const std::system_error& error) {
        if (error.code().value() == ENOENT || error.code().value() == ENODEV) {
            return false;
        }
        throw;
    }
}

void Cgroup::remove() const {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (::rmdir(path_.c_str()) < 0) {
        if (errno == ENOENT) {
            return;
        }
        if (errno != EBUSY || std::chrono::steady_clock::now() >= deadline) {
            system_error("remove cgroup " + path_.string());
        }
        std::this_thread::sleep_for(20ms);
    }
}

}  // namespace nano
