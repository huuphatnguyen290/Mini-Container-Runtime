#pragma once

#include "nano/state.hpp"

namespace nano {

std::string reserve_bridge_address(const StateStore& store);
void configure_bridge_peer(std::string_view container_id, std::string_view address);

class BridgeNetwork {
   public:
    BridgeNetwork(const StateStore& store, std::string_view container_id);
    void connect(pid_t namespace_pid) const;
    void cleanup() const;

   private:
    std::string name_;
    std::string alias_;
    std::string host_peer_;
    std::string namespace_peer_;
    std::string peer_alias_;
    std::string bridge_group_;
    std::string peer_group_;
};

}  // namespace nano
