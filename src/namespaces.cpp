#include <linux/if.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nano/isolation.hpp"

namespace nano {

int container_namespaces() {
    return CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS | CLONE_NEWIPC;
}

void configure_namespace(const std::string& hostname) {
    if (::unshare(CLONE_NEWCGROUP) != 0) {
        system_error("create cgroup namespace after attachment");
    }
    if (::sethostname(hostname.c_str(), hostname.size()) != 0) {
        system_error("set container hostname");
    }
    Fd socket(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!socket) {
        system_error("open loopback configuration socket");
    }
    ifreq request{};
    request.ifr_name[0] = 'l';
    request.ifr_name[1] = 'o';
    if (::ioctl(socket.get(), SIOCGIFFLAGS, &request) != 0) {
        system_error("read container loopback flags");
    }
    request.ifr_flags = static_cast<short>(request.ifr_flags | IFF_UP);
    if (::ioctl(socket.get(), SIOCSIFFLAGS, &request) != 0) {
        system_error("enable container loopback");
    }
}

}  // namespace nano
