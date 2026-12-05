#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include "nano/container_cli.hpp"
#include "nano/doctor.hpp"
#include "nano/image_cli.hpp"

int main(int argc, char** argv) {
    std::signal(SIGCHLD, SIG_DFL);
    std::signal(SIGPIPE, SIG_IGN);
    for (int fd = 0; fd <= 2; ++fd) {
        if (::fcntl(fd, F_GETFD) == -1 && errno == EBADF && ::open("/dev/null", O_RDWR) != fd) {
            return 125;
        }
    }
    const std::string_view command = argc > 1 ? argv[1] : "--help";
    if (command == "--help" || command == "-h") {
        std::cout << "NanoRuntime\n\nUsage: nano COMMAND [OPTIONS]\n"
                     "  --help | --version\n"
                     "  doctor [--json]\n"
                     "  images [--json]\n"
                     "  image import ARCHIVE [LAYER ...] [--name NAME]\n"
                     "  image inspect NAME | verify NAME | tag SOURCE NAME | rm NAME\n"
                     "  run [OPTIONS] IMAGE [COMMAND [ARG ...]]\n"
                     "      -d, -it, --name, --hostname, --env, --workdir, --read-only\n"
                     "      --network none|bridge\n"
                     "      --memory, --memory-high, --swap, --cpus, --cpu-weight, --pids-limit\n"
                     "  ps [-a] [--json]\n"
                     "  inspect | start [-a] | stop [--time SECONDS] | kill | rm CONTAINER\n"
                     "  exec [-it] CONTAINER COMMAND [ARG ...]\n"
                     "  logs [-f] [--tail LINES] CONTAINER\n"
                     "  stats [--no-stream] [--json] [CONTAINER]\n"
                     "  system df|check [--json] | prune --force\n";
        return 0;
    }
    if (command == "--version" || command == "-V") {
        std::cout << "NanoRuntime " << NANO_VERSION << '\n';
        return 0;
    }
    if (command == "doctor" &&
        (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--json"))) {
        try {
            return nano::doctor(argc == 3);
        } catch (const std::exception& error) {
            std::cerr << "nano: " << error.what() << '\n';
            return 1;
        }
    }
    if (command == "images" || command == "image" || command == "system") {
        try {
            return nano::image_command({argv + 1, static_cast<std::size_t>(argc - 1)});
        } catch (const std::invalid_argument& error) {
            std::cerr << "nano: " << error.what() << '\n';
            return 2;
        } catch (const std::exception& error) {
            std::cerr << "nano: " << error.what() << '\n';
            return 1;
        }
    }
    if (command == "run" || command == "ps" || command == "start" || command == "inspect" ||
        command == "stop" || command == "kill" || command == "rm" || command == "stats" ||
        command == "logs" || command == "exec") {
        try {
            return nano::container_command({argv + 1, static_cast<std::size_t>(argc - 1)});
        } catch (const std::invalid_argument& error) {
            std::cerr << "nano: " << error.what() << '\n';
            return 2;
        } catch (const std::exception& error) {
            std::cerr << "nano: " << error.what() << '\n';
            return 1;
        }
    }
    std::cerr << "nano: unknown command '" << command << "'\nSee 'nano --help'.\n";
    return 2;
}
