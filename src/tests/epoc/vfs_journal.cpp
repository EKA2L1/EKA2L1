#include <catch2/catch.hpp>

#include <common/fileutils.h>
#include <common/path.h>
#include <vfs/journal.h>
#include <vfs/vfs.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace eka2l1;

namespace {
    struct journal_fixture {
        std::string root = "journal_test";
        io_system io;

        journal_fixture() {
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(root);
            auto fs = create_physical_filesystem(epocver::epoc94, "");
            io.add_filesystem(fs);
            REQUIRE(io.mount_physical_path(drive_c, drive_media::physical, io_attrib_internal, host_path{ root }));
        }

        ~journal_fixture() {
            std::filesystem::remove_all(root);
        }

        void write(const std::string &name, const std::string &text) {
            std::ofstream(root + "/" + name, std::ios::binary) << text;
        }

        std::string read(const std::string &name) {
            std::ifstream file(root + "/" + name, std::ios::binary);
            return { std::istreambuf_iterator<char>(file), {} };
        }

        bool exists(const std::string &name) {
            return std::filesystem::exists(root + "/" + name);
        }
    };
}

TEST_CASE_METHOD(journal_fixture, "rolling back restores, recreates and removes files", "[vfs][snapshot]") {
    write("changed.dat", "old");
    write("deleted.dat", "kept");

    auto &journal = io.journal();
    auto mark = journal.mark();

    journal.touch(guest_path{ u"C:\\changed.dat" });
    write("changed.dat", "something new");
    journal.touch(guest_path{ u"C:\\deleted.dat" });
    std::filesystem::remove(root + "/deleted.dat");
    journal.touch(guest_path{ u"C:\\made\\new.dat" });
    std::filesystem::create_directories(root + "/made");
    write("made/new.dat", "new");

    REQUIRE(journal.rollback(mark));
    REQUIRE(read("changed.dat") == "old");
    REQUIRE(read("deleted.dat") == "kept");
    REQUIRE_FALSE(exists("made"));
}

TEST_CASE_METHOD(journal_fixture, "a rollback can itself be undone", "[vfs][snapshot]") {
    write("save.dat", "one");

    auto &journal = io.journal();
    auto saved = journal.mark();
    journal.touch(guest_path{ u"C:\\save.dat" });
    write("save.dat", "two");

    auto undo = journal.mark();
    REQUIRE(journal.rollback(saved));
    REQUIRE(read("save.dat") == "one");
    REQUIRE(journal.rollback(undo));
    REQUIRE(read("save.dat") == "two");
    REQUIRE(journal.rollback(saved));
    REQUIRE(read("save.dat") == "one");
}

TEST_CASE_METHOD(journal_fixture, "dropping a newer mark keeps its changes for the older one", "[vfs][snapshot]") {
    write("save.dat", "one");

    auto &journal = io.journal();
    auto older = journal.mark();
    auto newer = journal.mark();
    journal.touch(guest_path{ u"C:\\save.dat" });
    write("save.dat", "two");
    newer.reset();

    REQUIRE(journal.rollback(older));
    REQUIRE(read("save.dat") == "one");
    REQUIRE_FALSE(journal.rollback(nullptr));
}

TEST_CASE_METHOD(journal_fixture, "moving a directory is rolled back with its content", "[vfs][snapshot]") {
    std::filesystem::create_directories(root + "/from");
    write("from/a.dat", "a");

    auto &journal = io.journal();
    auto mark = journal.mark();
    journal.touch_move(guest_path{ u"C:\\from\\" }, guest_path{ u"C:\\to\\" });
    std::filesystem::rename(root + "/from", root + "/to");

    REQUIRE(journal.rollback(mark));
    REQUIRE(read("from/a.dat") == "a");
    REQUIRE_FALSE(exists("to"));
}
