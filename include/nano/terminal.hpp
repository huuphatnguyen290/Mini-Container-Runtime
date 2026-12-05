#pragma once

#include "nano/supervisor.hpp"

namespace nano {

class Terminal {
   public:
    Terminal();
    void attach();
    void close_slave() noexcept { slave_.reset(); }
    void relay(const ProcessIdentity& process, const Signals& signals);

   private:
    Fd master_;
    Fd slave_;
    void resize() const;
};

}  // namespace nano
