#pragma once

#include <nlohmann/json_fwd.hpp>
#include <vector>

#include "nano/common.hpp"

namespace nano {

class DirectoryLock {
   public:
    explicit DirectoryLock(const fs::path& path);
    void close_in_child() noexcept { fd_.reset(); }

   private:
    Fd fd_;
};

class StateStore {
   public:
    explicit StateStore(fs::path root);
    static StateStore configured();

    const fs::path& root() const noexcept { return root_; }
    DirectoryLock lock() const;
    fs::path container(std::string_view id) const;
    fs::path layer(std::string_view digest) const;
    fs::path image(std::string_view name) const;
    std::vector<nlohmann::json> containers() const;
    std::vector<nlohmann::json> images() const;
    nlohmann::json lookup(std::string_view identifier) const;
    void save(const nlohmann::json& metadata) const;

   private:
    fs::path root_;
};

void atomic_json(const fs::path& path, const nlohmann::json& data);
nlohmann::json load_json(const fs::path& path);
std::uint64_t allocated_bytes(const fs::path& path);

}  // namespace nano
