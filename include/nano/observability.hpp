#pragma once

#include "nano/containers.hpp"

#include <span>

namespace nano {

int observation_command(Containers& runtime, std::string_view command, std::span<char*> arguments);

}  // namespace nano
