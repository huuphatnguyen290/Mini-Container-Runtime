#include "nano/recovery.hpp"

#include <nlohmann/json.hpp>
#include <set>

#include "nano/cgroups.hpp"
#include "nano/process.hpp"

namespace nano {
namespace {

using nlohmann::json;

bool id_text(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

bool creation_path(std::string_view name) {
    constexpr std::string_view prefix = ".create-";
    return name.starts_with(prefix) && id_text(name.substr(prefix.size()));
}

std::vector<fs::path> abandoned_staging(const StateStore& store) {
    std::vector<fs::path> entries;
    for (const auto& stage : fs::directory_iterator(store.root() / "staging")) {
        if (id_text(stage.path().filename().string())) {
            entries.push_back(stage.path());
        }
    }
    for (const auto& stage : fs::directory_iterator(store.root() / "containers")) {
        if (creation_path(stage.path().filename().string())) {
            entries.push_back(stage.path());
        }
    }
    return entries;
}

bool verified_process(const json& value) {
    if (value.is_null()) {
        return false;
    }
    const ProcessIdentity expected{value.at("pid").get<pid_t>(),
                                   value.at("boot_id").get<std::string>(),
                                   value.at("start_time").get<std::string>()};
    return static_cast<bool>(expected.open_live());
}

}  // namespace

json check_storage(const StateStore& store) {
    json issues = json::array();
    for (const auto& stage : abandoned_staging(store)) {
        issues.push_back({{"kind", "abandoned-staging"}, {"path", stage.string()}});
    }
    std::set<std::string> cgroups;
    for (const auto& entry : fs::directory_iterator(store.root() / "containers")) {
        const auto id = entry.path().filename().string();
        if (!id_text(id)) {
            continue;
        }
        try {
            const auto data = load_json(store.container(id) / "config.json");
            if (data.at("id") != id) {
                throw std::runtime_error("container ID differs from its directory");
            }
            const auto status = data.at("status").get<std::string>();
            for (const auto& layer : data.at("layers")) {
                const auto path = store.layer(layer.at("digest").get<std::string>());
                if (fs::symlink_status(path).type() != fs::file_type::directory) {
                    issues.push_back(
                        {{"kind", "missing-layer"}, {"container", id}, {"path", path.string()}});
                }
            }
            if (status == "running" || status == "starting" || status == "stopping" ||
                status == "orphaned") {
                if (!verified_process(data.at("supervisor"))) {
                    const bool live = verified_process(data.at("init"));
                    issues.push_back(
                        {{"kind", live ? "orphaned-init" : "stale-state"}, {"container", id}});
                }
            }
            if (data.value("cgroup_owned", false)) {
                const auto group =
                    Cgroup(data.at("cgroup_parent").get<std::string>(), data.value("cgroup_id", id))
                        .path();
                cgroups.insert(group.string());
                if ((status == "failed" || status == "stopped") && fs::exists(group)) {
                    issues.push_back(
                        {{"kind", "retained-cgroup"}, {"container", id}, {"path", group.string()}});
                }
            }
        } catch (const std::exception& error) {
            issues.push_back({{"kind", "unreadable-container"},
                              {"path", entry.path().string()},
                              {"error", error.what()}});
        }
    }
    const auto parent = environment("NANO_CGROUP_PARENT");
    if (!parent.empty() && fs::is_directory(parent)) {
        for (const auto& possible : fs::directory_iterator(fs::canonical(parent))) {
            const auto name = possible.path().filename().string();
            if (name.starts_with("nano-") && id_text(std::string_view(name).substr(5)) &&
                !cgroups.contains(possible.path().string())) {
                issues.push_back(
                    {{"kind", "untracked-cgroup"}, {"path", possible.path().string()}});
            }
        }
    }
    return issues;
}

std::uint64_t remove_abandoned_staging(const StateStore& store) {
    std::uint64_t reclaimed = 0;
    for (const auto& path : abandoned_staging(store)) {
        reclaimed += allocated_bytes(path);
        fs::remove_all(path);
    }
    return reclaimed;
}

}  // namespace nano
