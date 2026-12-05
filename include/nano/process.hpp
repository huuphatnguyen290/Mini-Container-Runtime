#pragma once

#include <sys/types.h>

#include <functional>

#include "nano/common.hpp"

namespace nano {

using ChildMain = std::function<int(Fd& startup_error)>;

class Child {
   public:
    static Child spawn(int namespace_flags, ChildMain main);
    Child(Child&& other) noexcept;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child();

    pid_t pid() const noexcept { return pid_; }
    void start();
    void await_exec(bool require_exec_attempt = false);
    int wait();

   private:
    Child(pid_t pid, Fd gate, Fd errors);
    pid_t pid_;
    Fd gate_;
    Fd errors_;
};

struct ProcessIdentity {
    pid_t pid = -1;
    std::string boot_id;
    std::string start_time;

    static ProcessIdentity capture(pid_t pid);
    Fd open_live() const;
};

bool signal_process(int pidfd, int signal);
int wait_exit(pid_t pid);
void mark_exec_attempt(int startup_fd);

}  // namespace nano
