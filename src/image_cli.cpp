#include "nano/image_cli.hpp"

#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "nano/images.hpp"
#include "nano/recovery.hpp"

namespace nano {

int image_command(std::span<char*> arguments) {
    const std::string_view command = arguments.front();
    arguments = arguments.subspan(1);
    if (command == "images" &&
        (arguments.empty() ||
         (arguments.size() == 1 && arguments.front() == std::string_view("--json")))) {
        const auto store = StateStore::configured();
        auto lock = store.lock();
        const auto images = store.images();
        if (!arguments.empty()) {
            std::cout << nlohmann::json(images).dump(2) << '\n';
        } else {
            std::cout << "NAME\tIMAGE ID\tLAYERS\n";
            for (const auto& image : images) {
                std::cout << image.at("name").get<std::string>() << '\t'
                          << image.at("id").get<std::string>().substr(0, 19) << '\t'
                          << image.at("layers").size() << '\n';
            }
        }
        return 0;
    }

    if (arguments.empty()) {
        throw std::invalid_argument("supply a subcommand; see nano --help");
    }
    const std::string_view subcommand = arguments.front();
    arguments = arguments.subspan(1);
    const auto store = StateStore::configured();
    auto lock = store.lock();
    if (command == "system") {
        if (subcommand == "df" && arguments.empty()) {
            const auto usage = storage_usage(store);
            for (const auto& [field, value] : usage.items()) {
                std::cout << field << '\t' << value << '\n';
            }
            return 0;
        }
        if (subcommand == "df" && arguments.size() == 1 &&
            arguments.front() == std::string_view("--json")) {
            std::cout << storage_usage(store).dump(2) << '\n';
            return 0;
        }
        if (subcommand == "check" &&
            (arguments.empty() ||
             (arguments.size() == 1 && arguments.front() == std::string_view("--json")))) {
            const auto issues = check_storage(store);
            if (arguments.empty()) {
                std::cout << issues.size() << " issue(s)\n";
                for (const auto& issue : issues) {
                    std::cout << issue.dump() << '\n';
                }
            } else {
                std::cout << issues.dump(2) << '\n';
            }
            return issues.empty() ? 0 : 1;
        }
        if (subcommand == "prune" && arguments.size() == 1 &&
            arguments.front() == std::string_view("--force")) {
            std::cout << "Reclaimed layer bytes: " << collect_layers(store, true) << '\n'
                      << "Reclaimed staging bytes: " << remove_abandoned_staging(store) << '\n';
            return 0;
        }
        throw std::invalid_argument(
            "usage: nano system df|check [--json] | nano system prune --force");
    }

    if (subcommand == "import" && !arguments.empty()) {
        std::string name;
        std::vector<fs::path> archives;
        for (std::size_t i = 0; i < arguments.size(); ++i) {
            const std::string_view argument = arguments[i];
            if (argument == "--name" || argument == "-n") {
                if (!name.empty() || ++i == arguments.size() || *arguments[i] == '\0') {
                    throw std::invalid_argument("supply one name after --name");
                }
                name = arguments[i];
            } else if (argument.starts_with('-')) {
                throw std::invalid_argument("unknown import option: " + std::string(argument));
            } else {
                archives.emplace_back(argument);
            }
        }
        if (archives.empty()) {
            throw std::invalid_argument("supply a tar archive to import");
        }
        if (name.empty()) {
            name = archives.front().stem().string();
            if (name.ends_with(".tar")) {
                name.resize(name.size() - 4);
            }
        }
        const auto image = import_image(store, name, archives);
        std::cout << image.at("id").get<std::string>() << '\n';
        return 0;
    }
    if (subcommand == "inspect" && arguments.size() == 1) {
        std::cout << load_json(store.image(arguments.front())).dump(2) << '\n';
        return 0;
    }
    if (subcommand == "verify" && arguments.size() == 1) {
        verify_image(store, arguments.front());
        std::cout << "Verified " << arguments.front() << '\n';
        return 0;
    }
    if (subcommand == "tag" && arguments.size() == 2) {
        tag_image(store, arguments[0], arguments[1]);
        return 0;
    }
    if (subcommand == "rm" && arguments.size() == 1) {
        if (!fs::remove(store.image(arguments.front()))) {
            throw std::runtime_error("image not found: " + std::string(arguments.front()));
        }
        return 0;
    }
    throw std::invalid_argument("usage: nano image import|inspect|verify|tag|rm; see nano --help");
}

}  // namespace nano
