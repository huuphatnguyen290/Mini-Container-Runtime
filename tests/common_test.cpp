#include "nano/common.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>

TEST(Names, RejectPathsAndEmptyNames) {
    EXPECT_TRUE(nano::valid_name("worker-01"));
    EXPECT_FALSE(nano::valid_name("../worker"));
    EXPECT_FALSE(nano::valid_name(""));
    EXPECT_FALSE(nano::valid_name("."));
    EXPECT_FALSE(nano::valid_name("one/two"));
    EXPECT_FALSE(nano::valid_name(std::string(65, 'a')));
}

TEST(Identifiers, GenerateFixedLengthRandomHex) {
    const auto first = nano::random_id();
    EXPECT_EQ(first.size(), 32U);
    EXPECT_EQ(first.find_first_not_of("0123456789abcdef"), std::string::npos);
    EXPECT_NE(first, nano::random_id());
}

TEST(FileDescriptors, TransferOwnershipAndSetCloseOnExec) {
    auto original = nano::open_fd("/dev/null", O_RDONLY);
    const int number = original.get();
    EXPECT_EQ(fcntl(number, F_GETFD), FD_CLOEXEC);
    auto moved = std::move(original);
    EXPECT_FALSE(original);
    EXPECT_EQ(moved.get(), number);
    moved.reset();
    EXPECT_EQ(fcntl(number, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
}
