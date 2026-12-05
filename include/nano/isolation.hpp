#pragma once

#include <vector>

#include "nano/common.hpp"

namespace nano {

int container_namespaces();
void configure_namespace(const std::string& hostname);
void mount_container_root(const fs::path& container, const std::vector<fs::path>& layers,
                          const fs::path& workdir, bool read_only);
bool has_container_capabilities();
void restrict_workload();
void close_inherited_fds(int startup_fd);
void execute_workload(const std::vector<std::string>& command,
                      const std::vector<std::string>& environment, int startup_fd);

}  // namespace nano
