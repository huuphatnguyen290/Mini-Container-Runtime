#pragma once

#include "nano/state.hpp"

namespace nano {

nlohmann::json check_storage(const StateStore& store);
std::uint64_t remove_abandoned_staging(const StateStore& store);

}  // namespace nano
