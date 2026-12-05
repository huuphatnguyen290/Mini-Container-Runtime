#include "nano/isolation.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sched.h>
#include <sys/prctl.h>

#include "nano/process.hpp"

TEST(Isolation, RequestsIndependentProcessMountAndNetworkNamespaces) {
    constexpr int expected =
        CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS;
    EXPECT_EQ(nano::container_namespaces(), expected);
}

TEST(Isolation, ClosesUnexpectedFileDescriptorsAndPreservesStartupChannel) {
    const auto file = nano::open_fd("/dev/null", O_RDONLY);
    auto child = nano::Child::spawn(0, [&](nano::Fd& status) {
        nano::close_inherited_fds(status.get());
        const bool closed = ::fcntl(file.get(), F_GETFD) == -1 && errno == EBADF;
        const bool channel_exists = ::fcntl(status.get(), F_GETFD) >= 0;
        return closed && channel_exists ? 0 : 1;
    });
    child.start();
    child.await_exec();
    EXPECT_EQ(child.wait(), 0);
}
