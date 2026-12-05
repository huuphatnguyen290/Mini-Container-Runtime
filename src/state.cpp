#include "nano/state.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>

namespace nano {
namespace {

void verify_directory(const fs::path& path, bool private_directory) {
    struct stat metadata {};
    if (::lstat(path.c_str(), &metadata) == -1) {
        system_error("inspect state path " + path.string());
    }
    const bool trusted_owner =
        metadata.st_uid == ::geteuid() || (!private_directory && metadata.st_uid == 0);
    const bool writable_by_others = (metadata.st_mode & 0022) != 0;
    const bool sticky_root =
        !private_directory && metadata.st_uid == 0 && (metadata.st_mode & S_ISVTX) != 0;
    if (!S_ISDIR(metadata.st_mode) || !trusted_owner || (writable_by_others && !sticky_root) ||
        (private_directory && (metadata.st_mode & 0077) != 0)) {
        throw std::runtime_error("unsafe state directory " + path.string() +
                                 " (expected an owner-only directory under trusted parents)");
    }
}

void ensure_private(const fs::path& path) {
    if (::mkdir(path.c_str(), 0700) == -1 && errno != EEXIST) {
        system_error("create state directory " + path.string());
    }
    verify_directory(path, true);
}

bool hex_id(std::string_view id, std::size_t length) {
    return id.size() == length && id.find_first_not_of("0123456789abcdef") == id.npos;
}

void sync_fd(int fd) {
    while (::fsync(fd) == -1) {
        if (errno != EINTR) {
            system_error("fsync");
        }
    }
}

std::uint64_t count_blocks(const fs::path& path, std::set<std::pair<dev_t, ino_t>>& counted) {
    struct stat metadata {};
    if (::lstat(path.c_str(), &metadata) == -1) {
        if (errno == ENOENT) {
            return 0;
        }
        system_error("stat " + path.string());
    }
    if (!counted.emplace(metadata.st_dev, metadata.st_ino).second) {
        return 0;
    }
    auto bytes = static_cast<std::uint64_t>(metadata.st_blocks) * 512;
    if (S_ISDIR(metadata.st_mode)) {
        for (const auto& entry : fs::directory_iterator(path)) {
            bytes += count_blocks(entry.path(), counted);
        }
    }
    return bytes;
}

}  // namespace

DirectoryLock::DirectoryLock(const fs::path& path)
    : fd_(open_fd(path, O_RDWR | O_CREAT | O_NOFOLLOW, 0600)) {
    while (::flock(fd_.get(), LOCK_EX) < 0) {
        if (errno != EINTR) {
            system_error("lock state");
        }
    }
}

StateStore::StateStore(fs::path root) : root_(fs::absolute(root).lexically_normal()) {
    if (root_ != root_.root_path() && root_.filename().empty()) {
        root_ = root_.parent_path();
    }
    if (root_ == root_.root_path() || root_.string().find_first_of(":,\\\n") != std::string::npos) {
        throw std::invalid_argument("state path cannot be / or contain OverlayFS separators");
    }
    auto current = root_.root_path();
    auto relative = root_.lexically_relative(current);
    for (auto component = relative.begin(); component != relative.end(); ++component) {
        current /= *component;
        if (std::next(component) == relative.end()) {
            ensure_private(current);
        } else {
            verify_directory(current, false);
        }
    }
    for (const char* name : {"containers", "images", "layers", "staging"}) {
        ensure_private(root_ / name);
    }
}

StateStore StateStore::configured() {
    return StateStore(environment("NANO_STATE_DIR", "/var/lib/nano-runtime"));
}

DirectoryLock StateStore::lock() const { return DirectoryLock(root_ / ".lock"); }

fs::path StateStore::container(std::string_view id) const {
    if (!hex_id(id, 32)) {
        throw std::invalid_argument("invalid container ID");
    }
    return root_ / "containers" / id;
}

fs::path StateStore::layer(std::string_view digest) const {
    if (!hex_id(digest, 64)) {
        throw std::invalid_argument("invalid layer digest");
    }
    return root_ / "layers" / digest;
}

fs::path StateStore::image(std::string_view name) const {
    require_name(name);
    return root_ / "images" / (std::string(name) + ".json");
}

std::vector<nlohmann::json> StateStore::containers() const {
    std::vector<nlohmann::json> result;
    for (const auto& entry : fs::directory_iterator(root_ / "containers")) {
        const auto id = entry.path().filename().string();
        if (!hex_id(id, 32)) {
            continue;
        }
        auto value = load_json(container(id) / "config.json");
        if (value.at("id") != id) {
            throw std::runtime_error("container ID differs from its state directory");
        }
        result.push_back(std::move(value));
    }
    return result;
}

std::vector<nlohmann::json> StateStore::images() const {
    std::vector<nlohmann::json> result;
    for (const auto& entry : fs::directory_iterator(root_ / "images")) {
        if (entry.path().extension() == ".json") {
            auto value = load_json(entry.path());
            if (image(value.at("name").get<std::string>()) != entry.path()) {
                throw std::runtime_error("image name differs from its manifest filename");
            }
            result.push_back(std::move(value));
        }
    }
    return result;
}

nlohmann::json StateStore::lookup(std::string_view identifier) const {
    require_name(identifier);
    const auto all = containers();
    const nlohmann::json* prefix = nullptr;
    bool ambiguous = false;
    for (const auto& container : all) {
        const auto& id = container.at("id").get_ref<const std::string&>();
        if (container.at("name") == identifier || id == identifier) {
            return container;
        }
        if (identifier.size() >= 6 && id.starts_with(identifier)) {
            ambiguous = prefix != nullptr;
            prefix = &container;
        }
    }
    if (ambiguous) {
        throw std::runtime_error("ambiguous container ID: " + std::string(identifier));
    }
    if (prefix) {
        return *prefix;
    }
    throw std::runtime_error("container not found: " + std::string(identifier));
}

void StateStore::save(const nlohmann::json& metadata) const {
    atomic_json(container(metadata.at("id").get<std::string>()) / "config.json", metadata);
}

void atomic_json(const fs::path& path, const nlohmann::json& data) {
    const auto serialized = data.dump() + '\n';
    if (serialized.size() > 1024 * 1024) {
        throw std::invalid_argument("metadata exceeds the 1 MiB size limit");
    }
    const auto temporary = path.parent_path() / (".tmp-" + random_id());
    try {
        auto descriptor = open_fd(temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        write_all(descriptor.get(), serialized);
        sync_fd(descriptor.get());
        fs::rename(temporary, path);
        sync_fd(open_fd(path.parent_path(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW).get());
    } catch (...) {
        ::unlink(temporary.c_str());
        throw;
    }
}

nlohmann::json load_json(const fs::path& path) { return nlohmann::json::parse(read_text(path)); }

std::uint64_t allocated_bytes(const fs::path& path) {
    std::set<std::pair<dev_t, ino_t>> counted;
    return count_blocks(path, counted);
}

}  // namespace nano
