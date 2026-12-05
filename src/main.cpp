#include "nano/doctor.hpp"

#include <exception>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    const std::string_view command = argc > 1 ? argv[1] : "--help";
    if (command == "--help" || command == "-h") {
        std::cout << "NanoRuntime\n\nUsage: nano [--help | --version | doctor [--json]]\n";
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
    std::cerr << "nano: unknown command '" << command << "'\nSee 'nano --help'.\n";
    return 2;
}
