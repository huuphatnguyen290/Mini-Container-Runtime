#pragma once

#include <signal.h>

#include "nano/process.hpp"

namespace nano {

class Signals {
   public:
    explicit Signals(bool namespace_init);
    ~Signals();
    Signals(const Signals&) = delete;
    Signals& operator=(const Signals&) = delete;
    int descriptor() const noexcept { return fd_.get(); }
    int receive() const;
    void restore() const;

   private:
    sigset_t old_{};
    Fd fd_;
};

int supervise_workload(Fd& errors, const std::vector<std::string>& command,
                       const std::vector<std::string>& environment);
int supervise_exec(Fd& errors, const std::vector<std::string>& command,
                   const std::vector<std::string>& environment);
void monitor_workload(const ProcessIdentity& identity, int output, const fs::path& log_file,
                      const Signals& signals);

}  // namespace nano
