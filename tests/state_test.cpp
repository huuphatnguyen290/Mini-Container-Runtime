#include "nano/state.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace {

class StateTest : public testing::Test {
   protected:
    const nano::fs::path path =
        nano::fs::temp_directory_path() / ("nano-test-" + nano::random_id());
    void TearDown() override { nano::fs::remove_all(path); }
};

TEST_F(StateTest, ReadsAndAtomicallyReplacesContainerMetadata) {
    nano::StateStore store(path);
    auto lock = store.lock();
    const std::string id = "abcdef00000000000000000000000000";
    nano::fs::create_directory(store.container(id));
    store.save({{"id", id}, {"name", "test"}, {"status", "created"}});
    EXPECT_EQ(store.lookup("abcdef").at("status"), "created");
    store.save({{"id", id}, {"name", "test"}, {"status", "stopped"}});
    EXPECT_EQ(store.lookup("test").at("status"), "stopped");
    EXPECT_THROW(store.container("../anything"), std::invalid_argument);
}

TEST_F(StateTest, RefusesStateDirectorySymlink) {
    nano::fs::create_directory_symlink("/tmp", path);
    EXPECT_THROW(nano::StateStore{path}, std::runtime_error);
}

}  // namespace
