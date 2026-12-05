#pragma once

#include "nano/cgroups.hpp"
#include "nano/state.hpp"

namespace nano {

struct RunOptions {
    std::string image;
    std::string name;
    std::string hostname;
    std::string network = "none";
    fs::path cwd = "/";
    bool detached = false;
    bool terminal = false;
    bool read_only = false;
    Limits limits;
    std::vector<std::string> command;
    std::vector<std::string> environment;
};

class Containers {
   public:
    explicit Containers(StateStore store) : store_(std::move(store)) {}

    int run(const RunOptions& options);
    int start(std::string_view identifier, bool detached);
    nlohmann::json inspect(std::string_view identifier);
    std::vector<nlohmann::json> list(bool all);
    int execute(std::string_view identifier, const std::vector<std::string>& command,
                bool terminal);
    void stop(std::string_view identifier, unsigned seconds, bool force);
    void remove(std::string_view identifier);
    nlohmann::json stats(std::string_view identifier);
    void logs(std::string_view identifier, std::optional<unsigned> tail, bool follow);

   private:
    StateStore store_;
    int launch(nlohmann::json metadata, bool detached, DirectoryLock lock);
    int supervise(nlohmann::json metadata, bool detached, DirectoryLock lock, Fd& notify);
    void refresh(nlohmann::json& metadata);
};

}  // namespace nano
