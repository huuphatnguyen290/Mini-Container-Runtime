#include "nano/network.hpp"

#include <unistd.h>

#include <array>
#include <charconv>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "nano/process.hpp"

namespace nano {
namespace {

using nlohmann::json;

fs::path device_path(std::string_view device) { return fs::path("/sys/class/net") / device; }

std::string device_group(std::string_view identity) {
    const auto suffix = identity.substr(identity.size() - 8);
    unsigned bits = 0;
    const auto [end, error] =
        std::from_chars(suffix.data(), suffix.data() + suffix.size(), bits, 16);
    if (error != std::errc{} || end != suffix.data() + suffix.size()) {
        throw std::invalid_argument("invalid network identity");
    }
    return std::to_string(0x40000000U | (bits & 0x3fffffffU));
}

bool owns_device(const std::string& name, const std::string& alias, const std::string& group) {
    const auto path = device_path(name);
    if (!fs::exists(path)) {
        return false;
    }
    const auto recorded = read_text(path / "ifalias");
    if (recorded == alias + '\n') {
        return true;
    }
    if ((recorded.empty() || recorded == "\n") &&
        read_text(path / "netdev_group") == group + '\n') {
        return true;
    }
    throw std::runtime_error("interface exists without NanoRuntime ownership: " + name);
}

int ip_command(std::initializer_list<std::string> arguments) {
    const char* executable = ::access("/usr/sbin/ip", X_OK) == 0 ? "/usr/sbin/ip" : "/usr/bin/ip";
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(executable));
    for (const auto& value : arguments) {
        argv.push_back(const_cast<char*>(value.c_str()));
    }
    argv.push_back(nullptr);
    char path[] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin";
    char language[] = "LANG=C";
    char* env[] = {path, language, nullptr};
    const auto child = ::fork();
    if (child < 0) {
        system_error("fork ip");
    }
    if (child == 0) {
        ::execve(executable, argv.data(), env);
        ::_exit(127);
    }
    return wait_exit(child);
}

void ip(std::initializer_list<std::string> arguments) {
    const auto status = ip_command(arguments);
    if (status != 0) {
        std::string operation;
        for (const auto& value : arguments) {
            operation += ' ' + value;
        }
        throw std::runtime_error("ip" + operation + " exited with status " +
                                 std::to_string(status));
    }
}

bool is_allocation(std::string_view address, unsigned& number) {
    constexpr std::string_view prefix = "10.88.0.";
    if (!address.starts_with(prefix) || !address.ends_with("/24")) {
        return false;
    }
    const auto suffix = address.substr(prefix.size(), address.size() - prefix.size() - 3);
    const auto [end, error] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), number);
    return error == std::errc{} && end == suffix.data() + suffix.size() && number >= 2 &&
           number <= 254;
}

}  // namespace

std::string reserve_bridge_address(const StateStore& store) {
    std::array<bool, 255> occupied{};
    for (const auto& container : store.containers()) {
        unsigned index = 0;
        if (is_allocation(container.value("ipv4", ""), index)) {
            occupied[index] = true;
        }
    }
    for (unsigned index = 2; index <= 254; ++index) {
        if (!occupied[index]) {
            return "10.88.0." + std::to_string(index) + "/24";
        }
    }
    throw std::runtime_error("no available bridge addresses in 10.88.0.0/24");
}

BridgeNetwork::BridgeNetwork(const StateStore& store, std::string_view container_id) {
    (void)store.container(container_id);
    const auto path = store.root() / "bridge.json";
    if (!fs::exists(path)) {
        atomic_json(path, {{"id", random_id()}});
    }
    const auto config = load_json(path);
    const auto id = config.at("id").get<std::string>();
    (void)store.container(id);
    name_ = "nb" + id.substr(0, 12);
    alias_ = "nano-runtime:" + id;
    host_peer_ = "nv" + std::string(container_id.substr(0, 12));
    namespace_peer_ = "np" + std::string(container_id.substr(0, 12));
    peer_alias_ = "nano-runtime:" + std::string(container_id);
    bridge_group_ = device_group(id);
    peer_group_ = device_group(container_id);
}

void BridgeNetwork::connect(pid_t namespace_pid) const {
    if (namespace_pid <= 0) {
        throw std::invalid_argument("invalid PID for veth attachment");
    }
    if (!owns_device(name_, alias_, bridge_group_)) {
        // Linux applies IFLA_GROUP during creation. The alias is added after registration.
        ip({"link", "add", "name", name_, "group", bridge_group_, "type", "bridge"});
    }
    if (!fs::exists(device_path(name_) / "bridge")) {
        throw std::runtime_error("managed bridge path has an unexpected interface type");
    }
    ip({"link", "set", "dev", name_, "alias", alias_});
    ip({"link", "set", "dev", name_, "up"});
    ip({"link", "add", "name", host_peer_, "group", peer_group_, "type", "veth", "peer", "name",
        namespace_peer_});
    try {
        ip({"link", "set", "dev", host_peer_, "alias", peer_alias_});
        ip({"link", "set", "dev", host_peer_, "master", name_});
        ip({"link", "set", "dev", host_peer_, "up"});
        ip({"link", "set", "dev", namespace_peer_, "netns", std::to_string(namespace_pid)});
    } catch (...) {
        if (owns_device(host_peer_, peer_alias_, peer_group_)) {
            ip_command({"link", "delete", "dev", host_peer_});
        }
        throw;
    }
}

void configure_bridge_peer(std::string_view container_id, std::string_view address) {
    unsigned allocation = 0;
    if (!is_allocation(address, allocation)) {
        throw std::runtime_error("invalid allocated bridge address");
    }
    const auto peer = "np" + std::string(container_id.substr(0, 12));
    ip({"link", "set", "dev", peer, "name", "eth0"});
    ip({"address", "add", std::string(address), "dev", "eth0"});
    ip({"link", "set", "dev", "eth0", "up"});
}

void BridgeNetwork::cleanup() const {
    if (owns_device(host_peer_, peer_alias_, peer_group_)) {
        ip({"link", "delete", "dev", host_peer_});
    }
    if (owns_device(name_, alias_, bridge_group_)) {
        const auto ports = device_path(name_) / "brif";
        if (fs::is_directory(ports) && fs::is_empty(ports)) {
            ip({"link", "delete", "dev", name_});
        }
    }
}

}  // namespace nano
