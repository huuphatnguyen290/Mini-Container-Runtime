#include "nano/doctor.hpp"
#include "nano/image_cli.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>

int main(int argc, char** argv) {
    const std::string_view command = argc > 1 ? argv[1] : "--help";
    if (command == "--help" || command == "-h") {
        std::cout << "NanoRuntime\n\nUsage: nano COMMAND [OPTIONS]\n"
                     "  --help | --version\n"
                     "  doctor [--json]\n"
                     "  images [--json]\n"
                     "  image import ARCHIVE [LAYER ...] [--name NAME]\n"
                     "  image inspect NAME | tag SOURCE NAME | rm NAME\n"
                     "  system df [--json] | prune --force\n";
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
    std::cerr << "nano: unknown command '" << command << "'\nSee 'nano --help'.\n";
    return 2;
}
