#include "nano/process.hpp"

#include <gtest/gtest.h>

#include <csignal>
#include <stdexcept>

TEST(Process, ReleasesChildAndCollectsExitStatus) {
    auto child = nano::Child::spawn(0, [](nano::Fd&) { return 42; });
    auto identity = nano::ProcessIdentity::capture(child.pid());
    EXPECT_TRUE(identity.open_live());
    child.start();
    child.await_exec();
    EXPECT_EQ(child.wait(), 42);
    EXPECT_FALSE(identity.open_live());
}

TEST(Process, ReportsChildStartupError) {
    auto child = nano::Child::spawn(
        0, [](nano::Fd&) -> int { throw std::runtime_error("expected failure"); });
    child.start();
    EXPECT_THROW(child.await_exec(), std::runtime_error);
    EXPECT_EQ(child.wait(), 125);
}

TEST(Process, ReportsDeathBeforeTheExecAttempt) {
    auto child = nano::Child::spawn(0, [](nano::Fd&) {
        ::raise(SIGKILL);
        return 0;
    });
    child.start();
    EXPECT_THROW(child.await_exec(true), std::runtime_error);
    EXPECT_EQ(child.wait(), 128 + SIGKILL);
}

TEST(Process, AcceptsACompletedExecAttemptFromAShortLivedApplication) {
    auto child = nano::Child::spawn(0, [](nano::Fd& errors) {
        nano::mark_exec_attempt(errors.get());
        return 42;
    });
    child.start();
    EXPECT_NO_THROW(child.await_exec(true));
    EXPECT_EQ(child.wait(), 42);
}

TEST(Process, SignalsOnlyTheVerifiedTask) {
    auto child = nano::Child::spawn(0, [](nano::Fd&) { return 0; });
    auto identity = nano::ProcessIdentity::capture(child.pid());
    auto fd = identity.open_live();
    ASSERT_TRUE(fd);
    identity.start_time += "0";
    EXPECT_FALSE(identity.open_live());
    EXPECT_TRUE(nano::signal_process(fd.get(), SIGKILL));
    EXPECT_EQ(child.wait(), 128 + SIGKILL);
}
