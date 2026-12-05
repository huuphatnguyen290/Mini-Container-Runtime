#include "nano/observability.hpp"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>

namespace nano {
namespace {

using nlohmann::json;
using namespace std::chrono_literals;

int display_logs(Containers& runtime, std::span<char*> args) {
    std::string_view name;
    std::optional<unsigned> tail;
    bool follow = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg == "-f" || arg == "--follow") {
            follow = true;
        } else if (arg == "--tail" && i + 1 < args.size()) {
            tail = parse_number(args[++i], 0, 1000000);
        } else if (name.empty() && !arg.starts_with('-')) {
            name = arg;
        } else {
            throw std::invalid_argument("usage: nano logs [-f] [--tail LINES] CONTAINER");
        }
    }
    require_name(name);
    runtime.logs(name, tail, follow);
    return 0;
}

struct Sample {
    std::uint64_t cpu_us;
    std::chrono::steady_clock::time_point time;
};

json sample(Containers& runtime, const json& container, std::map<std::string, Sample>& history) {
    const auto id = container.at("id").get<std::string>();
    auto metrics = runtime.stats(id);
    const auto cpu_us = metrics.at("cpu").at("usage_usec").get<std::uint64_t>();
    const auto now = std::chrono::steady_clock::now();
    metrics["cpu_percent"] = nullptr;
    if (const auto earlier = history.find(id);
        earlier != history.end() && cpu_us >= earlier->second.cpu_us) {
        const auto elapsed =
            std::chrono::duration<double, std::micro>(now - earlier->second.time).count();
        if (elapsed > 0.0) {
            metrics["cpu_percent"] =
                100.0 * static_cast<double>(cpu_us - earlier->second.cpu_us) / elapsed;
        }
    }
    history.insert_or_assign(id, Sample{cpu_us, now});
    metrics["id"] = id;
    metrics["name"] = container.at("name");
    metrics["status"] = container.at("status");
    metrics["upper_allocated_bytes"] =
        allocated_bytes(container.at("filesystem").at("upper").get<std::string>());
    if (container.contains("started_at")) {
        metrics["started_at"] = container.at("started_at");
    }
    return metrics;
}

void print_row(const json& metrics) {
    std::cout << metrics.at("name").get<std::string>() << '\t';
    if (metrics.at("cpu_percent").is_null()) {
        std::cout << '-';
    } else {
        std::cout << std::fixed << std::setprecision(1) << metrics.at("cpu_percent").get<double>();
    }
    std::cout << '\t' << metrics.at("memory_current") << " / " << metrics.at("memory_max") << '\t'
              << metrics.at("pids_current") << '\t' << metrics.at("cpu").value("nr_throttled", 0ULL)
              << '\n';
}

int display_stats(Containers& runtime, std::span<char*> args) {
    std::string_view name;
    bool json_output = false;
    bool stream = true;
    for (const std::string_view arg : args) {
        if (arg == "--json") {
            json_output = true;
            stream = false;
        } else if (arg == "--no-stream") {
            stream = false;
        } else if (name.empty() && !arg.starts_with('-')) {
            name = arg;
        } else {
            throw std::invalid_argument("usage: nano stats [--no-stream] [--json] [CONTAINER]");
        }
    }
    std::map<std::string, Sample> history;
    while (true) {
        const auto containers =
            name.empty() ? runtime.list(false) : std::vector{runtime.inspect(name)};
        auto rows = json::array();
        if (!json_output) {
            std::cout << "CONTAINER\tCPU %\tMEMORY BYTES\tPIDS\tTHROTTLED PERIODS\n";
        }
        for (const auto& container : containers) {
            auto metrics = sample(runtime, container, history);
            if (json_output) {
                rows.push_back(std::move(metrics));
            } else {
                print_row(metrics);
            }
        }
        if (json_output) {
            std::cout << (name.empty() ? rows : rows.front()).dump(2) << '\n';
        }
        std::cout.flush();
        if (!stream || containers.empty() ||
            (!name.empty() && (containers.front().at("status") == "failed" ||
                               containers.front().at("status") == "stopped"))) {
            return 0;
        }
        std::this_thread::sleep_for(1s);
    }
}

}  // namespace

int observation_command(Containers& runtime, std::string_view command, std::span<char*> arguments) {
    return command == "logs" ? display_logs(runtime, arguments) : display_stats(runtime, arguments);
}

}  // namespace nano
