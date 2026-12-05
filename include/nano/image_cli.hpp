#pragma once

#include <span>
#include <string_view>

namespace nano {

int image_command(std::span<char*> arguments);

}  // namespace nano
