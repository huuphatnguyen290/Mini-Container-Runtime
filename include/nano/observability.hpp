#pragma once

#include <span>

#include "nano/containers.hpp"

namespace nano {

int observation_command(Containers& runtime, std::string_view command, std::span<char*> arguments);

}  // namespace nano
