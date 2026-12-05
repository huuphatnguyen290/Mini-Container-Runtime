#include "nano/container_cli.hpp"

#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "nano/containers.hpp"
#include "nano/observability.hpp"

namespace nano {
namespace {

using nlohmann::json;

RunOptions run_options(std::span<char*> arguments) {
    RunOptions result;
    bool flags = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string_view argument = arguments[i];
        auto value = [&] {
            if (++i == arguments.size()) {
                throw std::invalid_argument("missing value for " + std::string(argument));
            }
            return std::string(arguments[i]);
        };
        if (!flags || !argument.starts_with('-')) {
            result.image = argument;
            for (auto command : arguments.subspan(i + 1)) {
                result.command.emplace_back(command);
            }
            break;
        }
        if (argument == "--") {
            flags = false;
        } else if (argument == "--detach" || argument == "-d") {
            result.detached = true;
        } else if (argument == "--tty" || argument == "-t" || argument == "-it" ||
                   argument == "-ti") {
            result.terminal = true;
        } else if (argument == "--interactive" || argument == "-i") {
            // Foreground workloads already inherit stdin.
        } else if (argument == "--name" || argument == "-n") {
            result.name = value();
            require_name(result.name);
        } else if (argument == "--hostname") {
            result.hostname = value();
            require_name(result.hostname);
        } else if (argument == "--workdir" || argument == "-w") {
            result.cwd = value();
        } else if (argument == "--env" || argument == "-e") {
            result.environment.push_back(value());
        } else if (argument == "--read-only") {
            result.read_only = true;
        } else if (argument == "--network") {
            result.network = value();
            if (result.network != "none" && result.network != "bridge") {
                throw std::invalid_argument("supported network modes: none and bridge");
            }
        } else if (argument == "--memory" || argument == "-m") {
            result.limits.memory = parse_bytes(value());
            if (result.limits.memory == 0) {
                throw std::invalid_argument("--memory must be greater than zero");
            }
        } else if (argument == "--memory-high") {
            result.limits.memory_high = parse_bytes(value());
        } else if (argument == "--swap") {
            result.limits.swap = parse_bytes(value());
        } else if (argument == "--cpus") {
            result.limits.cpu_quota = parse_cpu_quota(value());
        } else if (argument == "--cpu-weight") {
            result.limits.cpu_weight = parse_number(value(), 1, 10000);
        } else if (argument == "--pids-limit") {
            result.limits.pids = parse_number(value(), 2, 1048576);
        } else {
            throw std::invalid_argument("unknown run option: " + std::string(argument));
        }
    }
    require_name(result.image);
    if (result.detached && result.terminal) {
        throw std::invalid_argument("--tty requires a foreground run");
    }
    return result;
}

int print_containers(Containers& runtime, std::span<char*> arguments) {
    bool all = false;
    bool json_output = false;
    for (const std::string_view argument : arguments) {
        if (argument == "-a" || argument == "--all") {
            all = true;
        } else if (argument == "--json") {
            json_output = true;
        } else {
            throw std::invalid_argument("usage: nano ps [-a] [--json]");
        }
    }
    auto containers = runtime.list(all);
    if (json_output) {
        for (auto& container : containers) {
            container.erase("environment");
        }
        std::cout << json(containers).dump(2) << '\n';
    } else {
        std::cout << "CONTAINER ID\tIMAGE\tCOMMAND\tSTATUS\tNAME\n";
        for (const auto& container : containers) {
            std::cout << container.at("id").get<std::string>().substr(0, 12) << '\t'
                      << container.at("image").get<std::string>() << '\t'
                      << container.at("command").at(0).get<std::string>() << '\t'
                      << container.at("status").get<std::string>() << '\t'
                      << container.at("name").get<std::string>() << '\n';
        }
    }
    return 0;
}

}  // namespace

int container_command(std::span<char*> arguments) {
    const std::string_view command = arguments.front();
    arguments = arguments.subspan(1);
    if (command == "run") {
        const auto options = run_options(arguments);
        Containers runtime(StateStore::configured());
        return runtime.run(options);
    }
    Containers runtime(StateStore::configured());
    if (command == "logs" || command == "stats") {
        return observation_command(runtime, command, arguments);
    }
    if (command == "exec") {
        bool terminal = false;
        if (!arguments.empty() && (arguments.front() == std::string_view("-it") ||
                                   arguments.front() == std::string_view("-t") ||
                                   arguments.front() == std::string_view("--tty"))) {
            terminal = true;
            arguments = arguments.subspan(1);
        }
        if (arguments.size() < 2) {
            throw std::invalid_argument("usage: nano exec [-it] CONTAINER COMMAND [ARG ...]");
        }
        std::vector<std::string> workload;
        for (const auto argument : arguments.subspan(1)) {
            workload.emplace_back(argument);
        }
        return runtime.execute(arguments[0], workload, terminal);
    }
    if (command == "ps") {
        return print_containers(runtime, arguments);
    }
    if (command == "start" && arguments.size() == 2 &&
        (arguments[0] == std::string_view("-a") || arguments[0] == std::string_view("--attach"))) {
        return runtime.start(arguments[1], false);
    }
    if (command == "stop" && arguments.size() == 3 &&
        (arguments[0] == std::string_view("-t") || arguments[0] == std::string_view("--time"))) {
        runtime.stop(arguments[2], parse_number(arguments[1], 0, 3600), false);
        return 0;
    }
    if (arguments.size() != 1) {
        throw std::invalid_argument("supply one container name or ID; see nano --help");
    }
    const auto name = arguments.front();
    if (command == "start") {
        return runtime.start(name, true);
    }
    if (command == "inspect") {
        std::cout << runtime.inspect(name).dump(2) << '\n';
    } else if (command == "stop" || command == "kill") {
        runtime.stop(name, 10, command == "kill");
    } else if (command == "rm") {
        runtime.remove(name);
    }
    return 0;
}

}  // namespace nano
