#pragma once

#include "nano/state.hpp"

namespace nano {

nlohmann::json import_image(const StateStore& store, std::string name,
                            const std::vector<fs::path>& archives);
void verify_image(const StateStore& store, std::string_view name);
void tag_image(const StateStore& store, std::string_view from, std::string_view to);
std::uint64_t collect_layers(const StateStore& store, bool remove);
nlohmann::json storage_usage(const StateStore& store);

}  // namespace nano
