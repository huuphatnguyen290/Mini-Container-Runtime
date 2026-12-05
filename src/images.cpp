#include "nano/images.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>

namespace nano {
namespace {

constexpr std::uint64_t archive_limit = 4ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t expanded_limit = 16ULL * 1024 * 1024 * 1024;

class Stage {
   public:
    explicit Stage(const fs::path& base) : path(base / random_id()) {
        if (::mkdir(path.c_str(), 0700) != 0) {
            system_error("create image staging directory");
        }
    }
    ~Stage() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    const fs::path path;
};

std::string hex(const unsigned char* bytes, std::size_t size) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string digest;
    for (std::size_t i = 0; i < size; ++i) {
        digest += digits[bytes[i] >> 4];
        digest += digits[bytes[i] & 15];
    }
    return digest;
}

std::pair<std::string, std::uint64_t> copy_archive(const fs::path& path, int output) {
    auto input = open_fd(path, O_RDONLY | O_NONBLOCK);
    struct stat metadata {};
    if (::fstat(input.get(), &metadata) < 0) {
        system_error("stat image archive");
    }
    if (!S_ISREG(metadata.st_mode)) {
        throw std::invalid_argument("image archive must be a regular file");
    }
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(),
                                                                         EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("initialize archive SHA-256");
    }
    std::array<char, 65536> buffer{};
    std::uint64_t size = 0;
    while (true) {
        const auto count = retry_read(input.get(), buffer.data(), buffer.size());
        if (count < 0) {
            system_error("read image archive");
        }
        if (count == 0) {
            break;
        }
        const auto length = static_cast<std::size_t>(count);
        size += length;
        if (size > archive_limit) {
            throw std::runtime_error("image archive exceeds 4 GiB");
        }
        if (EVP_DigestUpdate(digest.get(), buffer.data(), length) != 1) {
            throw std::runtime_error("update archive SHA-256");
        }
        write_all(output, {buffer.data(), length});
    }
    if (::lseek(output, 0, SEEK_SET) < 0) {
        system_error("rewind image archive");
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> result{};
    unsigned int length = 0;
    if (EVP_DigestFinal_ex(digest.get(), result.data(), &length) != 1) {
        throw std::runtime_error("finish archive SHA-256");
    }
    return {hex(result.data(), length), size};
}

fs::path archive_path(const char* name) {
    if (!name || !*name || std::string_view(name).size() > 4096) {
        throw std::runtime_error("archive entry has an invalid path");
    }
    const fs::path original(name);
    if (original.is_absolute()) {
        throw std::runtime_error("absolute archive path: " + original.string());
    }
    fs::path relative;
    for (const auto& part : original) {
        if (part == "..") {
            throw std::runtime_error("parent traversal in archive path: " + original.string());
        }
        if (part != "." && !part.empty()) {
            relative /= part;
        }
    }
    return relative;
}

void check_ancestors(const fs::path& root, const fs::path& relative, bool create) {
    auto current = root;
    for (const auto& component : relative.parent_path()) {
        current /= component;
        auto type = fs::symlink_status(current).type();
        if (type == fs::file_type::not_found && create) {
            if (::mkdir(current.c_str(), 0755) != 0) {
                system_error("create archive directory " + current.string());
            }
            type = fs::file_type::directory;
        }
        if (type != fs::file_type::directory) {
            throw std::runtime_error("archive ancestor must be a directory: " + current.string());
        }
    }
}

void require_archive(int result, archive* reader) {
    if (result != ARCHIVE_OK) {
        const char* error = archive_error_string(reader);
        throw std::runtime_error(error ? error : "read tar archive");
    }
}

void extract(int input, const fs::path& root) {
    const std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(),
                                                                        archive_read_free);
    if (!reader) {
        throw std::runtime_error("allocate archive reader");
    }
    require_archive(archive_read_support_format_tar(reader.get()), reader.get());
    require_archive(archive_read_support_filter_gzip(reader.get()), reader.get());
    require_archive(archive_read_open_fd(reader.get(), input, 65536), reader.get());
    std::uint64_t expanded = 0;
    std::size_t entries = 0;
    archive_entry* entry = nullptr;
    for (;;) {
        const int code = archive_read_next_header(reader.get(), &entry);
        if (code == ARCHIVE_EOF) {
            break;
        }
        require_archive(code, reader.get());
        if (++entries > 100000) {
            throw std::runtime_error("archive exceeds 100000 entries");
        }
        const auto relative = archive_path(archive_entry_pathname(entry));
        const auto type = archive_entry_filetype(entry);
        if (relative.empty() && type == AE_IFDIR) {
            continue;
        }
        if (relative.empty()) {
            throw std::runtime_error("file entry has an empty archive path");
        }
        const auto target = root / relative;
        check_ancestors(root, relative, true);
        if (const char* hardlink = archive_entry_hardlink(entry)) {
            const auto source = archive_path(hardlink);
            check_ancestors(root, source, false);
            if (source.empty() ||
                fs::symlink_status(root / source).type() != fs::file_type::regular) {
                throw std::runtime_error("hard link target must be an extracted regular file");
            }
            fs::create_hard_link(root / source, target);
        } else if (type == AE_IFDIR) {
            if (::mkdir(target.c_str(), 0755) != 0 &&
                (errno != EEXIST ||
                 fs::symlink_status(target).type() != fs::file_type::directory)) {
                system_error("create archive directory " + target.string());
            }
        } else if (type == AE_IFREG) {
            const auto size = archive_entry_size(entry);
            if (size < 0 || static_cast<std::uint64_t>(size) > expanded_limit - expanded) {
                throw std::runtime_error("expanded archive exceeds 16 GiB");
            }
            const auto mode = static_cast<unsigned>(archive_entry_perm(entry) & 0777) | 0600U;
            auto output = open_fd(target, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            std::array<char, 65536> buffer{};
            for (;;) {
                const auto count = archive_read_data(reader.get(), buffer.data(), buffer.size());
                if (count < 0) {
                    require_archive(ARCHIVE_FATAL, reader.get());
                }
                if (count == 0) {
                    break;
                }
                const auto length = static_cast<std::size_t>(count);
                if (length > expanded_limit - expanded) {
                    throw std::runtime_error("expanded archive exceeds 16 GiB");
                }
                expanded += length;
                write_all(output.get(), {buffer.data(), length});
            }
            if (::fchmod(output.get(), mode) != 0) {
                system_error("set image file permissions");
            }
        } else if (type == AE_IFLNK) {
            const char* destination = archive_entry_symlink(entry);
            if (!destination || !*destination) {
                throw std::runtime_error("empty archive symlink");
            }
            // These are inert image data. Extraction never traverses a symlink,
            // and workload resolution happens only after pivot_root.
            fs::create_symlink(destination, target);
        } else {
            throw std::runtime_error("unsupported archive entry type: " + relative.string());
        }
    }
    if (entries == 0) {
        throw std::runtime_error("empty image archive");
    }
}

void hash_bytes(EVP_MD_CTX* digest, std::string_view bytes) {
    if (EVP_DigestUpdate(digest, bytes.data(), bytes.size()) != 1) {
        throw std::runtime_error("update layer tree digest");
    }
}

void hash_field(EVP_MD_CTX* digest, std::string_view field) {
    hash_bytes(digest, std::to_string(field.size()) + ":");
    hash_bytes(digest, field);
}

std::string tree_digest(const fs::path& root) {
    if (fs::symlink_status(root).type() != fs::file_type::directory) {
        throw std::runtime_error("image layer must be a real directory: " + root.string());
    }
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(),
                                                                         EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("initialize layer tree digest");
    }
    std::vector<fs::path> entries;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        entries.push_back(entry.path().lexically_relative(root));
    }
    std::ranges::sort(entries);
    for (const auto& relative : entries) {
        const auto file = root / relative;
        const auto status = fs::symlink_status(file);
        hash_field(digest.get(), relative.string());
        hash_field(digest.get(),
                   std::to_string(static_cast<unsigned>(status.permissions()) & 0777U));
        if (fs::is_directory(status)) {
            hash_field(digest.get(), "directory");
        } else if (fs::is_symlink(status)) {
            hash_field(digest.get(), "symlink");
            hash_field(digest.get(), fs::read_symlink(file).string());
        } else if (fs::is_regular_file(status)) {
            hash_field(digest.get(), "file");
            auto input = open_fd(file, O_RDONLY | O_NOFOLLOW);
            const auto expected = fs::file_size(file);
            hash_field(digest.get(), std::to_string(expected));
            std::array<char, 65536> buffer{};
            std::uintmax_t read = 0;
            while (true) {
                const auto size = retry_read(input.get(), buffer.data(), buffer.size());
                if (size < 0) {
                    system_error("read layer file " + file.string());
                }
                if (size == 0) {
                    break;
                }
                read += static_cast<std::size_t>(size);
                hash_bytes(digest.get(), {buffer.data(), static_cast<std::size_t>(size)});
            }
            if (read != expected) {
                throw std::runtime_error("image layer file changed during verification");
            }
        } else {
            throw std::runtime_error("unexpected file type in stored layer");
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> result{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(digest.get(), result.data(), &size) != 1) {
        throw std::runtime_error("finish layer tree digest");
    }
    return hex(result.data(), size);
}

std::map<std::string, std::string> known_tree_digests(const StateStore& store) {
    std::map<std::string, std::string> results;
    const auto add = [&results](const nlohmann::json& manifest) {
        for (const auto& layer : manifest.at("layers")) {
            if (!layer.contains("tree_sha256")) {
                continue;
            }
            const auto expected = layer.at("tree_sha256").get<std::string>();
            auto [stored, inserted] =
                results.emplace(layer.at("digest").get<std::string>(), expected);
            if (!inserted && stored->second != expected) {
                throw std::runtime_error("inconsistent layer tree digests in stored metadata");
            }
        }
    };
    for (const auto& image : store.images()) {
        add(image);
    }
    for (const auto& container : store.containers()) {
        add(container);
    }
    return results;
}

std::set<std::string> used_layers(const StateStore& store) {
    std::set<std::string> result;
    const auto retain = [&result](const nlohmann::json& metadata) {
        for (const auto& layer : metadata.at("layers")) {
            result.insert(layer.at("digest").get<std::string>());
        }
    };
    for (const auto& image : store.images()) {
        retain(image);
    }
    for (const auto& container : store.containers()) {
        retain(container);
    }
    return result;
}

}  // namespace

nlohmann::json import_image(const StateStore& store, std::string name,
                            const std::vector<fs::path>& archives) {
    if (archives.empty() || archives.size() > 32) {
        throw std::invalid_argument("supply between 1 and 32 image layers");
    }
    auto manifest_path = store.image(name);
    if (fs::exists(manifest_path)) {
        throw std::runtime_error("image already exists: " + name);
    }
    Stage stage(store.root() / "staging");
    nlohmann::json layers = nlohmann::json::array();
    const auto known = known_tree_digests(store);
    std::set<std::string> digests;
    std::string sequence;
    for (const auto& archive : archives) {
        auto file = open_fd(stage.path / "archive", O_RDWR | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
        auto [digest, size] = copy_archive(archive, file.get());
        if (!digests.insert(digest).second) {
            throw std::runtime_error("duplicate layer in image");
        }
        const auto layer = store.layer(digest);
        const bool existing = fs::exists(layer);
        std::string verified;
        if (const auto previously = known.find(digest); existing && previously != known.end()) {
            verified = tree_digest(layer);
            if (verified != previously->second) {
                throw std::runtime_error("stored image layer failed integrity verification: " +
                                         digest);
            }
        } else {
            const auto tree = stage.path / "rootfs";
            fs::create_directory(tree);
            extract(file.get(), tree);
            verified = tree_digest(tree);
            if (existing) {
                if (tree_digest(layer) != verified) {
                    throw std::runtime_error("stored layer differs from the imported archive: " +
                                             digest);
                }
                fs::remove_all(tree);
            } else {
                fs::rename(tree, layer);
            }
        }
        layers.push_back({{"digest", digest}, {"tree_sha256", verified}, {"archive_bytes", size}});
        sequence += digest;
    }
    ::utsname host{};
    if (::uname(&host) < 0) {
        system_error("uname");
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> image_id{};
    std::size_t digest_size = 0;
    if (EVP_Q_digest(nullptr, "SHA256", nullptr, sequence.data(), sequence.size(), image_id.data(),
                     &digest_size) != 1) {
        throw std::runtime_error("hash layer list");
    }
    nlohmann::json manifest{{"name", name},
                            {"id", "sha256:" + hex(image_id.data(), digest_size)},
                            {"layers", layers},
                            {"imported_on", clock_stamp()},
                            {"architecture", host.machine},
                            {"config", {{"cwd", "/"}, {"entrypoint", {"/bin/sh"}}}}};
    atomic_json(manifest_path, manifest);
    return manifest;
}

void verify_image(const StateStore& store, std::string_view name) {
    const auto manifest = load_json(store.image(name));
    for (const auto& layer : manifest.at("layers")) {
        const auto digest = layer.at("digest").get<std::string>();
        if (!layer.contains("tree_sha256")) {
            throw std::runtime_error(
                "image predates layer verification; import its archive under a new name");
        }
        if (tree_digest(store.layer(digest)) != layer.at("tree_sha256").get<std::string>()) {
            throw std::runtime_error("stored image layer failed integrity verification: " + digest);
        }
    }
}

void tag_image(const StateStore& store, std::string_view from, std::string_view to) {
    auto metadata = load_json(store.image(from));
    const auto target = store.image(to);
    if (fs::exists(target)) {
        throw std::runtime_error("image already exists: " + std::string(to));
    }
    metadata["name"] = to;
    atomic_json(target, metadata);
}

std::uint64_t collect_layers(const StateStore& store, bool remove) {
    const auto used = used_layers(store);
    std::uint64_t reclaimable = 0;
    for (const auto& entry : fs::directory_iterator(store.root() / "layers")) {
        const auto digest = entry.path().filename().string();
        if (digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == digest.npos &&
            !used.contains(digest)) {
            reclaimable += allocated_bytes(entry.path());
            if (remove) {
                fs::remove_all(store.layer(digest));
            }
        }
    }
    return reclaimable;
}

nlohmann::json storage_usage(const StateStore& store) {
    const auto images = store.images();
    const auto containers = store.containers();
    std::uint64_t writable = 0;
    std::uint64_t logs = 0;
    std::uint64_t independent_layers = 0;
    std::set<std::string> shared;
    for (const auto& container : containers) {
        const auto dir = store.container(container.at("id").get<std::string>());
        writable += allocated_bytes(dir / "upper");
        logs += allocated_bytes(dir / "output.log") + allocated_bytes(dir / "output.log.1");
        for (const auto& layer : container.at("layers")) {
            const auto digest = layer.at("digest").get<std::string>();
            if (!shared.insert(digest).second) {
                independent_layers += allocated_bytes(store.layer(digest));
            }
        }
    }
    return {{"images", images.size()},
            {"containers", containers.size()},
            {"shared_layers", shared.size()},
            {"image_bytes", allocated_bytes(store.root() / "images")},
            {"layer_bytes", allocated_bytes(store.root() / "layers")},
            {"writable_bytes", writable},
            {"log_bytes", logs},
            {"reclaimable_layer_bytes", collect_layers(store, false)},
            {"avoided_duplicate_layer_bytes", independent_layers}};
}

}  // namespace nano
