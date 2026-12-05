#include "nano/cgroups.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <stdexcept>

TEST(ResourceLimits, ParsesBinarySizesAndChecksOverflow) {
    EXPECT_EQ(nano::parse_bytes("512MiB"), 536870912U);
    EXPECT_EQ(nano::parse_bytes("0"), 0U);
    EXPECT_EQ(nano::parse_bytes("10KiB"), 10240U);
    EXPECT_THROW(nano::parse_bytes("-1"), std::invalid_argument);
    EXPECT_THROW(nano::parse_bytes("1MB"), std::invalid_argument);
    EXPECT_THROW(nano::parse_bytes("18446744073709551615GiB"), std::invalid_argument);
}

TEST(ResourceLimits, CalculatesQuotaWithoutFloatingPointRounding) {
    EXPECT_EQ(nano::parse_cpu_quota("0.5"), 50000U);
    EXPECT_EQ(nano::parse_cpu_quota("1.00001"), 100001U);
    EXPECT_EQ(nano::parse_cpu_quota("0.01"), 1000U);
    EXPECT_THROW(nano::parse_cpu_quota("0.00999"), std::invalid_argument);
    EXPECT_THROW(nano::parse_cpu_quota("1024.01"), std::invalid_argument);
    EXPECT_THROW(nano::parse_cpu_quota("1e1"), std::invalid_argument);
}

TEST(ResourceLimits, RetainsOptionalMemoryThrottleWhenSerialized) {
    nano::Limits limits;
    limits.memory_high = 100;
    const nlohmann::json encoded = limits;
    auto decoded = encoded.get<nano::Limits>();
    EXPECT_EQ(decoded.memory_high, limits.memory_high);
    EXPECT_EQ(decoded.memory, limits.memory);
    EXPECT_EQ(decoded.swap, 0U);
}
