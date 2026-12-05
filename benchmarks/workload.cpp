#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <new>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int stress_memory() {
    constexpr std::size_t chunk = 8 * 1024 * 1024;
    constexpr int attempts = 80;
    const auto page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) {
        return 2;
    }
    std::vector<std::unique_ptr<char[]>> allocations;
    try {
        for (int i = 0; i < attempts; ++i) {
            auto block = std::make_unique_for_overwrite<char[]>(chunk);
            volatile char* committed = block.get();
            for (std::size_t j = 0; j < chunk; j += static_cast<std::size_t>(page)) {
                committed[j] = 42;
            }
            allocations.push_back(std::move(block));
            std::cout << "allocated_bytes=" << allocations.size() * chunk << '\n' << std::flush;
        }
    } catch (const std::bad_alloc&) {
        std::cout << "allocation_failed\n";
        return 42;
    }
    return 0;
}

int stress_cpu() {
    using namespace std::chrono_literals;
    const auto finish = std::chrono::steady_clock::now() + 3s;
    std::vector<std::jthread> workers;
    std::vector<std::uint64_t> results(4);
    for (std::size_t i = 0; i < results.size(); ++i) {
        workers.emplace_back([&, i] {
            std::uint64_t value = i + 1;
            do {
                for (unsigned step = 0; step < 16384; ++step) {
                    value ^= value << 13;
                    value ^= value >> 7;
                    value ^= value << 17;
                }
            } while (std::chrono::steady_clock::now() < finish);
            results[i] = value;
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    for (auto result : results) {
        std::cout << result << '\n';
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (mode == "ready") {
        std::cout << "ready\n" << std::flush;
        return 0;
    }
    if (mode == "memory") {
        return stress_memory();
    }
    if (mode == "cpu") {
        return stress_cpu();
    }
    return 2;
}
