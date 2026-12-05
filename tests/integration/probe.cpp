#include <arpa/inet.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string_view>
#include <thread>

namespace {

volatile std::sig_atomic_t stopping = 0;

void terminate(int) { stopping = 1; }

int listen_and_wait(bool bridged) {
    std::signal(SIGTERM, terminate);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return 1;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(27131);
    address.sin_addr.s_addr = htonl(bridged ? INADDR_ANY : INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        ::listen(fd, 1) < 0) {
        std::cerr << "loopback: " << std::strerror(errno) << '\n';
        return 2;
    }
    const int memory = ::shmget(0x77a0, 4096, IPC_CREAT | IPC_EXCL | 0600);
    if (memory < 0) {
        std::cerr << "SysV IPC: " << std::strerror(errno) << '\n';
        return 3;
    }
    std::cout << "listening\n" << std::flush;
    while (!stopping) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::cout << "terminated gracefully\n" << std::flush;
    ::shmctl(memory, IPC_RMID, nullptr);
    ::close(fd);
    return 0;
}

int connect_to_peer(const char* address) {
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(27131);
    if (::inet_pton(AF_INET, address, &peer.sin_addr) != 1) {
        return 1;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return 2;
    }
    const int status = ::connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer));
    if (status < 0) {
        std::cerr << "connect bridge peer: " << std::strerror(errno) << '\n';
    }
    ::close(fd);
    return status == 0 ? 0 : 3;
}

int check_pids() {
    std::array<pid_t, 12> children{};
    bool refused = false;
    for (auto& child : children) {
        child = ::fork();
        if (child == 0) {
            ::sleep(10);
            ::_exit(0);
        }
        if (child < 0) {
            refused = errno == EAGAIN;
            break;
        }
    }
    for (const auto child : children) {
        if (child > 0) {
            ::kill(child, SIGKILL);
            ::waitpid(child, nullptr, 0);
        }
    }
    return refused ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "connect") {
        return connect_to_peer(argv[2]);
    }
    if (argc != 2) {
        return 2;
    }
    const std::string_view command = argv[1];
    if (command == "listen" || command == "bridge-listen") {
        return listen_and_wait(command == "bridge-listen");
    }
    if (command == "pids") {
        return check_pids();
    }
    if (command == "identity") {
        std::ifstream process("/proc/1/comm");
        std::string init;
        std::getline(process, init);
        std::array<char, 256> hostname{};
        if (::gethostname(hostname.data(), hostname.size()) != 0) {
            return 3;
        }
        std::cout << ::getpid() << ' ' << init << ' ' << hostname.data() << '\n';
        return ::getpid() == 2 && init == "nano" ? 0 : 1;
    }
    return 2;
}
