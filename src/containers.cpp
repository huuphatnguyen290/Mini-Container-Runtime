#include "nano/containers.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "nano/isolation.hpp"
#include "nano/network.hpp"
#include "nano/supervisor.hpp"
#include "nano/terminal.hpp"

namespace nano {
namespace {

using nlohmann::json;
using namespace std::chrono_literals;

json process_value(const ProcessIdentity& identity) {
    return {
        {"pid", identity.pid}, {"boot_id", identity.boot_id}, {"start_time", identity.start_time}};
}

ProcessIdentity get_identity(const json& value) {
    if (value.is_null()) {
        return {};
    }
    return {value.at("pid").get<pid_t>(), value.at("boot_id").get<std::string>(),
            value.at("start_time").get<std::string>()};
}

bool active(const json& metadata) {
    const auto& status = metadata.at("status");
    return status == "starting" || status == "running" || status == "stopping" ||
           status == "orphaned";
}

Cgroup cgroup_for(const json& metadata) {
    return Cgroup(metadata.at("cgroup_parent").get<std::string>(),
                  metadata.value("cgroup_id", metadata.at("id").get<std::string>()));
}

std::pair<Fd, Fd> output_pipe() {
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) < 0) {
        system_error("create output pipe");
    }
    return {Fd(fds[0]), Fd(fds[1])};
}

void validate_standard_fds() {
    for (int fd = 0; fd <= 2; ++fd) {
        struct stat metadata {};
        if (::fstat(fd, &metadata) < 0) {
            system_error("inspect standard descriptor");
        }
        if (S_ISDIR(metadata.st_mode)) {
            throw std::invalid_argument(
                "a directory cannot be used as a container standard stream");
        }
    }
}

void duplicate_stdio(int fd, int target) {
    if (::dup2(fd, target) < 0) {
        system_error("redirect standard descriptor");
    }
}

void notify_parent(Fd& channel, const std::string& result) noexcept {
    if (channel) {
        const auto text = std::string_view(result).substr(0, 4096);
        while (::send(channel.get(), text.data(), text.size(), MSG_NOSIGNAL) < 0 &&
               errno == EINTR) {
        }
        channel.reset();
    }
}

json network_stats(const ProcessIdentity& identity) {
    const auto live = identity.open_live();
    json interfaces = json::object();
    if (!live) {
        return interfaces;
    }
    const auto path = fs::path("/proc") / std::to_string(identity.pid) / "net" / "dev";
    std::string data;
    try {
        data = read_text(path);
    } catch (const std::system_error& error) {
        if (error.code().value() == ENOENT || error.code().value() == ESRCH) {
            return interfaces;
        }
        throw;
    }
    pollfd present{live.get(), POLLIN, 0};
    if (::poll(&present, 1, 0) != 0) {
        return interfaces;
    }
    std::istringstream lines(data);
    for (std::string line; std::getline(lines, line);) {
        const auto separator = line.find(':');
        if (separator == std::string::npos) {
            continue;
        }
        std::string interface;
        std::istringstream(line.substr(0, separator)) >> interface;
        std::array<std::uint64_t, 16> fields{};
        std::istringstream values(line.substr(separator + 1));
        bool complete = true;
        for (auto& field : fields) {
            if (!(values >> field)) {
                complete = false;
                break;
            }
        }
        if (complete) {
            interfaces[interface] = {{"rx_bytes", fields[0]},
                                     {"rx_packets", fields[1]},
                                     {"tx_bytes", fields[8]},
                                     {"tx_packets", fields[9]}};
        }
    }
    return interfaces;
}

std::string namespace_label(pid_t pid, const char* type) {
    return fs::read_symlink(fs::path("/proc") / std::to_string(pid) / "ns" / type).string();
}

bool wait_pidfd(int fd, int milliseconds) {
    pollfd descriptor{fd, POLLIN, 0};
    auto result = ::poll(&descriptor, 1, milliseconds);
    while (result < 0 && errno == EINTR) {
        result = ::poll(&descriptor, 1, milliseconds);
    }
    if (result < 0) {
        system_error("wait for stopped container");
    }
    return result != 0;
}

std::vector<std::string> container_environment(const RunOptions& options) {
    std::vector<std::string> values{
        "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root",
        "LANG=C"};
    for (const auto& entry : options.environment) {
        const auto equal = entry.find('=');
        const auto name = std::string_view(entry).substr(0, equal);
        if (equal == std::string::npos || name.empty() ||
            name.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != name.npos ||
            (name.front() >= '0' && name.front() <= '9')) {
            throw std::invalid_argument("environment option must use NAME=VALUE");
        }
        auto existing = std::ranges::find_if(values, [&](const std::string& value) {
            return value.starts_with(name) && value.size() > name.size() &&
                   value[name.size()] == '=';
        });
        if (existing == values.end()) {
            values.push_back(entry);
        } else {
            *existing = entry;
        }
    }
    return values;
}

}  // namespace

int Containers::run(const RunOptions& options) {
    if (!has_container_capabilities()) {
        throw std::runtime_error(
            "container execution requires root with namespace and mount capabilities; see nano "
            "doctor");
    }
    if (!options.cwd.is_absolute()) {
        throw std::invalid_argument("container working directory must be absolute");
    }
    if (options.limits.memory_high && *options.limits.memory_high > options.limits.memory) {
        throw std::invalid_argument("memory.high must not exceed memory.max");
    }
    auto environment = container_environment(options);
    const auto parent = Cgroup::configured_parent();
    auto lock = store_.lock();
    const auto image = load_json(store_.image(options.image));
    const auto id = random_id();
    const auto name = options.name.empty() ? "nano-" + id.substr(0, 12) : options.name;
    require_name(name);
    for (const auto& container : store_.containers()) {
        if (container.at("name") == name || container.at("id") == name) {
            throw std::runtime_error("container name already in use: " + name);
        }
    }
    const auto hostname = options.hostname.empty() ? name : options.hostname;
    if (hostname.size() > 63) {
        throw std::invalid_argument("hostname is limited to 63 characters");
    }
    require_name(hostname);
    auto command = options.command;
    if (command.empty()) {
        command = image.at("config").at("entrypoint").get<std::vector<std::string>>();
    }
    if (command.empty() || command.front().empty()) {
        throw std::invalid_argument("container requires a command");
    }

    const auto container = store_.container(id);
    const auto temporary = container.parent_path() / (".create-" + id);
    const Cgroup group(parent, id);
    json metadata{{"id", id},
                  {"name", name},
                  {"image", options.image},
                  {"image_id", image.at("id")},
                  {"layers", image.at("layers")},
                  {"command", command},
                  {"environment", environment},
                  {"hostname", hostname},
                  {"cwd", options.cwd.string()},
                  {"read_only", options.read_only},
                  {"terminal", options.terminal},
                  {"network", options.network},
                  {"limits", options.limits},
                  {"created_at", clock_stamp()},
                  {"status", "created"},
                  {"cgroup_parent", parent.string()},
                  {"cgroup_path", group.path().string()},
                  {"cgroup_owned", false},
                  {"filesystem",
                   {{"upper", (container / "upper").string()},
                    {"work", (container / "work").string()},
                    {"merged", (container / "merged").string()}}},
                  {"init", nullptr},
                  {"supervisor", nullptr},
                  {"exit_code", nullptr}};
    if (options.network == "bridge") {
        metadata["ipv4"] = reserve_bridge_address(store_);
    }
    if (::mkdir(temporary.c_str(), 0700) != 0) {
        system_error("create container state");
    }
    try {
        for (auto child : {"upper", "work", "merged"}) {
            fs::create_directory(temporary / child);
        }
        atomic_json(temporary / "config.json", metadata);
        fs::rename(temporary, container);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(temporary, ignored);
        throw;
    }
    return launch(std::move(metadata), options.detached, std::move(lock));
}

int Containers::start(std::string_view identifier, bool detached) {
    if (!has_container_capabilities()) {
        throw std::runtime_error(
            "container execution requires root with namespace and mount capabilities; see nano "
            "doctor");
    }
    auto lock = store_.lock();
    auto metadata = store_.lookup(identifier);
    refresh(metadata);
    if (active(metadata)) {
        throw std::runtime_error("container is already active");
    }
    return launch(std::move(metadata), detached, std::move(lock));
}

int Containers::launch(json metadata, bool detached, DirectoryLock lock) {
    if (!detached) {
        Fd notification;
        return supervise(std::move(metadata), false, std::move(lock), notification);
    }

    int endpoints[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, endpoints) < 0) {
        system_error("create supervisor startup socket");
    }
    Fd receive(endpoints[0]);
    Fd send(endpoints[1]);
    const auto child = ::fork();
    if (child < 0) {
        system_error("fork detached supervisor");
    }
    if (child == 0) {
        receive.reset();
        try {
            if (::setsid() < 0) {
                system_error("detach container supervisor");
            }
            auto empty = open_fd("/dev/null", O_RDWR);
            for (int fd = 0; fd <= 2; ++fd) {
                duplicate_stdio(empty.get(), fd);
            }
            const int code = supervise(std::move(metadata), true, std::move(lock), send);
            ::_exit(code);
        } catch (const std::exception& error) {
            notify_parent(send, error.what());
            ::_exit(125);
        }
    }
    send.reset();
    lock.close_in_child();
    std::array<char, 4096> response{};
    const auto size = retry_read(receive.get(), response.data(), response.size());
    if (size == 2 && std::string_view(response.data(), 2) == "OK") {
        std::cout << metadata.at("id").get<std::string>() << '\n';
        return 0;
    }
    if (size < 0) {
        system_error("read supervisor startup status");
    }
    wait_exit(child);
    throw std::runtime_error(size == 0
                                 ? "detached supervisor exited during startup"
                                 : std::string(response.data(), static_cast<std::size_t>(size)));
}

int Containers::supervise(json metadata, bool detached, DirectoryLock lock, Fd& notify) {
    const auto id = metadata.at("id").get<std::string>();
    const auto directory = store_.container(id);
    auto group = cgroup_for(metadata);
    const auto limits = metadata.at("limits").get<Limits>();
    const auto command = metadata.at("command").get<std::vector<std::string>>();
    const auto env = metadata.at("environment").get<std::vector<std::string>>();
    const auto hostname = metadata.at("hostname").get<std::string>();
    const auto cwd = fs::path(metadata.at("cwd").get<std::string>());
    const bool read_only = metadata.at("read_only").get<bool>();
    const bool use_terminal = !detached && metadata.value("terminal", false);
    std::vector<fs::path> layers;
    for (const auto& layer : metadata.at("layers")) {
        layers.push_back(store_.layer(layer.at("digest").get<std::string>()));
    }

    std::optional<BridgeNetwork> bridge;
    const auto address = metadata.value("ipv4", "");
    bool owns_group = metadata.at("cgroup_owned").get<bool>();
    bool locked = true;
    int exit = 125;
    try {
        if (owns_group) {
            group.remove();
            owns_group = false;
            metadata["cgroup_owned"] = false;
        }
        const auto allocation = random_id();
        group = Cgroup(group.path().parent_path(), allocation);
        if (fs::exists(group.path())) {
            throw std::runtime_error("generated cgroup already exists");
        }
        metadata["cgroup_id"] = allocation;
        metadata["cgroup_path"] = group.path().string();
        metadata["cgroup_owned"] = true;
        metadata["supervisor"] = process_value(ProcessIdentity::capture(::getpid()));
        metadata["init"] = nullptr;
        metadata["exit_code"] = nullptr;
        metadata["status"] = "starting";
        for (const char* previous : {"started_at", "exited_at", "final_stats", "error",
                                     "metrics_error", "cleanup_error", "namespaces"}) {
            metadata.erase(previous);
        }
        metadata.erase("started_boottime_ns");
        metadata.erase("exited_boottime_ns");
        store_.save(metadata);

        // The generation-specific path is durable before any kernel resource is created.
        group.create(limits);
        owns_group = true;

        if (metadata.at("network") == "bridge") {
            bridge.emplace(store_, id);
            bridge->cleanup();
        }

        Signals signals(false);
        std::optional<Terminal> terminal;
        if (use_terminal) {
            terminal.emplace();
        }
        auto [log_input, log_output] = detached ? output_pipe() : std::pair<Fd, Fd>{};
        auto child = Child::spawn(container_namespaces(), [&](Fd& errors) {
            if (detached) {
                duplicate_stdio(log_output.get(), STDOUT_FILENO);
                duplicate_stdio(log_output.get(), STDERR_FILENO);
            }
            if (terminal) {
                terminal->attach();
            }
            validate_standard_fds();
            close_inherited_fds(errors.get());
            configure_namespace(hostname);
            if (bridge) {
                configure_bridge_peer(id, address);
            }
            mount_container_root(directory, layers, cwd, read_only);
            return supervise_workload(errors, command, env);
        });
        log_output.reset();
        if (terminal) {
            terminal->close_slave();
        }
        group.attach(child.pid());
        if (bridge) {
            bridge->connect(child.pid());
        }
        const auto identity = ProcessIdentity::capture(child.pid());
        metadata["init"] = process_value(identity);
        for (const char* name : {"pid", "mnt", "net", "uts", "ipc"}) {
            metadata["namespaces"][name] = namespace_label(child.pid(), name);
        }
        store_.save(metadata);
        child.start();
        child.await_exec(true);
        metadata["status"] = "running";
        metadata["started_at"] = clock_stamp();
        metadata["started_boottime_ns"] = boot_time_ns();
        store_.save(metadata);
        lock.close_in_child();
        locked = false;
        notify_parent(notify, "OK");
        if (terminal) {
            terminal->relay(identity, signals);
        } else {
            monitor_workload(identity, log_input.get(), directory / "output.log", signals);
        }
        exit = child.wait();
    } catch (const std::exception& error) {
        metadata["error"] = error.what();
    }

    // Collect counters before removing the group, even for failed startups.
    if (owns_group) {
        try {
            metadata["final_stats"] = group.stats();
        } catch (const std::exception& error) {
            metadata["metrics_error"] = error.what();
        }
        try {
            group.remove();
            owns_group = false;
        } catch (const std::exception& error) {
            metadata["cleanup_error"] = error.what();
        }
    }
    auto finish = [&] {
        if (bridge) {
            try {
                bridge->cleanup();
            } catch (const std::exception& error) {
                metadata["network_cleanup_error"] = error.what();
            }
        }
        metadata["status"] = metadata.contains("error") ? "failed" : "stopped";
        metadata["exited_at"] = clock_stamp();
        metadata["exited_boottime_ns"] = boot_time_ns();
        metadata["exit_code"] = exit;
        metadata["cgroup_owned"] = owns_group;
        metadata["supervisor"] = nullptr;
        store_.save(metadata);
    };
    if (locked) {
        finish();
    } else {
        auto final_lock = store_.lock();
        finish();
    }
    if (metadata.contains("error")) {
        const auto error = metadata.at("error").get<std::string>();
        notify_parent(notify, error);
        if (!detached) {
            std::cerr << "nano: " << error << '\n';
        }
    }
    return exit;
}

void Containers::refresh(json& metadata) {
    if (!active(metadata) || get_identity(metadata.at("supervisor")).open_live()) {
        return;
    }
    if (get_identity(metadata.at("init")).open_live()) {
        if (metadata.at("status") != "orphaned") {
            metadata["status"] = "orphaned";
            store_.save(metadata);
        }
        return;
    }
    if (metadata.at("cgroup_owned").get<bool>()) {
        try {
            cgroup_for(metadata).remove();
            metadata["cgroup_owned"] = false;
        } catch (const std::exception& error) {
            metadata["cleanup_error"] = error.what();
        }
    }
    if (metadata.at("network") == "bridge") {
        try {
            BridgeNetwork(store_, metadata.at("id").get<std::string>()).cleanup();
        } catch (const std::exception& error) {
            metadata["network_cleanup_error"] = error.what();
        }
    }
    metadata["status"] = "failed";
    metadata["error"] = "container exited without a supervisor status";
    metadata["exited_at"] = clock_stamp();
    store_.save(metadata);
}

json Containers::inspect(std::string_view identifier) {
    auto lock = store_.lock();
    auto metadata = store_.lookup(identifier);
    refresh(metadata);
    if (metadata.contains("environment")) {
        for (auto& entry : metadata["environment"]) {
            auto variable = entry.get<std::string>();
            const auto equal = variable.find('=');
            if (equal != std::string::npos) {
                variable.resize(equal);
            }
            entry = std::move(variable);
        }
    }
    return metadata;
}

std::vector<json> Containers::list(bool all) {
    auto lock = store_.lock();
    auto containers = store_.containers();
    for (auto& container : containers) {
        refresh(container);
    }
    if (!all) {
        std::erase_if(containers, [](const auto& metadata) { return !active(metadata); });
    }
    std::ranges::sort(containers,
                      [](const auto& a, const auto& b) { return a.at("name") < b.at("name"); });
    return containers;
}

int Containers::execute(std::string_view identifier, const std::vector<std::string>& command,
                        bool use_terminal) {
    if (::geteuid() != 0) {
        throw std::runtime_error("container namespace entry requires root");
    }
    auto lock = store_.lock();
    auto metadata = store_.lookup(identifier);
    refresh(metadata);
    if (metadata.at("status") != "running") {
        throw std::runtime_error("container must be running to execute another workload");
    }
    if (command.empty() || command.front().empty()) {
        throw std::invalid_argument("supply a command to execute");
    }
    const auto init = get_identity(metadata.at("init"));
    auto active_init = init.open_live();
    if (!active_init) {
        throw std::runtime_error("container exited before namespace entry");
    }
    const auto init_root = fs::path("/proc") / std::to_string(init.pid) / "root";
    auto root = open_fd(init_root, O_PATH | O_DIRECTORY);
    const auto cwd = metadata.at("cwd").get<std::string>();
    const auto environment = metadata.at("environment").get<std::vector<std::string>>();
    Signals signals(false);
    std::optional<Terminal> terminal;
    if (use_terminal) {
        terminal.emplace();
    }
    auto child = Child::spawn(0, [&](Fd& errors) {
        // A single setns on the pidfd ties namespace entry to the verified task.
        // If the PID was recycled while opening root, this pidfd no longer permits entry.
        constexpr int namespaces = CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | CLONE_NEWUTS |
                                   CLONE_NEWIPC | CLONE_NEWCGROUP;
        if (::setns(active_init.get(), namespaces) != 0) {
            system_error("join container namespaces");
        }
        if (::fchdir(root.get()) != 0 || ::chroot(".") != 0 || ::chdir("/") != 0 ||
            ::chdir(cwd.c_str()) != 0) {
            system_error("enter container root filesystem");
        }
        if (terminal) {
            terminal->attach();
        }
        validate_standard_fds();
        close_inherited_fds(errors.get());
        return supervise_exec(errors, command, environment);
    });
    if (terminal) {
        terminal->close_slave();
    }
    cgroup_for(metadata).attach(child.pid());
    const auto identity = ProcessIdentity::capture(child.pid());
    child.start();
    child.await_exec(true);
    lock.close_in_child();
    if (terminal) {
        terminal->relay(identity, signals);
    } else {
        monitor_workload(identity, -1, {}, signals);
    }
    return child.wait();
}

void Containers::stop(std::string_view identifier, unsigned seconds, bool force) {
    Fd pidfd;
    fs::path config;
    std::string generation;
    auto force_stop = [&](const json& metadata) {
        if (metadata.at("cgroup_owned").get<bool>() && cgroup_for(metadata).kill()) {
            return;
        }
        if (pidfd) {
            signal_process(pidfd.get(), SIGKILL);
        }
    };
    {
        auto lock = store_.lock();
        auto metadata = store_.lookup(identifier);
        refresh(metadata);
        if (!active(metadata)) {
            return;
        }
        config = store_.container(metadata.at("id").get<std::string>()) / "config.json";
        generation = metadata.at("cgroup_path").get<std::string>();
        pidfd = get_identity(metadata.at("init")).open_live();
        metadata["status"] = "stopping";
        store_.save(metadata);
        if (force) {
            force_stop(metadata);
        } else if (pidfd) {
            signal_process(pidfd.get(), SIGTERM);
        }
    }

    if (pidfd && !force && !wait_pidfd(pidfd.get(), static_cast<int>(seconds * 1000))) {
        auto lock = store_.lock();
        if (fs::exists(config)) {
            const auto current = load_json(config);
            if (active(current) && current.at("cgroup_path") == generation) {
                force_stop(current);
            }
        }
    }
    if (pidfd) {
        wait_pidfd(pidfd.get(), 5000);
    }

    // Use the original activation even if a concurrent command removes or restarts it.
    for (int retry = 0; retry < 100; ++retry) {
        {
            auto lock = store_.lock();
            if (!fs::exists(config)) {
                return;
            }
            auto metadata = load_json(config);
            if (metadata.at("cgroup_path") != generation) {
                return;
            }
            refresh(metadata);
            if (!active(metadata)) {
                return;
            }
        }
        std::this_thread::sleep_for(50ms);
    }
    throw std::runtime_error("container cleanup is still in progress");
}

void Containers::remove(std::string_view identifier) {
    auto lock = store_.lock();
    auto metadata = store_.lookup(identifier);
    refresh(metadata);
    if (active(metadata)) {
        throw std::runtime_error("stop the container before removing it");
    }
    if (metadata.at("cgroup_owned").get<bool>()) {
        cgroup_for(metadata).remove();
    }
    const auto id = metadata.at("id").get<std::string>();
    if (metadata.at("network") == "bridge") {
        BridgeNetwork(store_, id).cleanup();
    }
    fs::remove_all(store_.container(id));
}

json Containers::stats(std::string_view identifier) {
    auto lock = store_.lock();
    auto metadata = store_.lookup(identifier);
    refresh(metadata);
    if (active(metadata) && metadata.at("cgroup_owned").get<bool>()) {
        try {
            auto metrics = cgroup_for(metadata).stats();
            const auto expected = get_identity(metadata.at("init"));
            metrics["network"] = network_stats(expected);
            if (metadata.contains("started_boottime_ns")) {
                const auto started = metadata.at("started_boottime_ns").get<std::uint64_t>();
                const auto now = boot_time_ns();
                if (now >= started) {
                    metrics["uptime_seconds"] = static_cast<double>(now - started) / 1e9;
                }
            }
            return metrics;
        } catch (const std::system_error& error) {
            if (error.code().value() != ENOENT) {
                throw;
            }
        }
    }
    if (metadata.contains("final_stats")) {
        auto metrics = metadata.at("final_stats");
        if (metadata.contains("started_boottime_ns") && metadata.contains("exited_boottime_ns")) {
            const auto started = metadata.at("started_boottime_ns").get<std::uint64_t>();
            const auto stopped = metadata.at("exited_boottime_ns").get<std::uint64_t>();
            if (stopped >= started) {
                metrics["uptime_seconds"] = static_cast<double>(stopped - started) / 1e9;
            }
        }
        return metrics;
    }
    throw std::runtime_error("no cgroup statistics are available for this container");
}

}  // namespace nano
