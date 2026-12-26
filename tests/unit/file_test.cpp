#include "engine/storage/file.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace quarry;
using namespace quarry::storage;
using namespace quarry::test;

TEST_CASE("a file appears under its name only when it is complete") {
    const Folder folder("complete");
    const std::string path = folder.file("a.qry");
    {
        auto file = AtomicFile::create(path);
        REQUIRE(file);
        REQUIRE((*file)->write("first"));
        REQUIRE((*file)->write(std::string(3'000'000, 'x')));
        CHECK(!file_exists(path));
        CHECK(file_exists(path + std::string(unfinished)));
        REQUIRE((*file)->commit());
    }
    CHECK(folder.count() == 1);
    CHECK(read_file(path) == "first" + std::string(3'000'000, 'x'));
}

TEST_CASE("a file that is not finished leaves the old one as it was") {
    const Folder folder("unfinished");
    const std::string path = folder.file("a.qry");
    {
        const auto file = AtomicFile::create(path);
        REQUIRE((*file)->write("old"));
        REQUIRE((*file)->commit());
    }
    {
        const auto file = AtomicFile::create(path);
        REQUIRE((*file)->write("new"));
    }
    CHECK(folder.count() == 1);
    CHECK(read_file(path) == "old");
}

TEST_CASE("what a crash has left behind is written over") {
    const Folder folder("crash");
    const std::string path = folder.file("a.qry");
    {
        const auto left = AtomicFile::create(path + std::string(unfinished));
        REQUIRE((*left)->write(std::string(100, 'z')));
        REQUIRE((*left)->commit());
    }
    const auto file = AtomicFile::create(path);
    REQUIRE(file);
    REQUIRE((*file)->write("new"));
    REQUIRE((*file)->commit());
    CHECK(read_file(path) == "new");
}

TEST_CASE("an open file stays as it is while another takes its name") {
    const Folder folder("replace");
    const std::string path = folder.file("a.qry");
    for (const std::string_view text : {"old", "newer"}) {
        SourcePtr before;
        if (file_exists(path))
            before = *open_file(path);
        const auto file = AtomicFile::create(path);
        REQUIRE((*file)->write(text));
        REQUIRE((*file)->commit());
        if (before) {
            CHECK(before->size() == 3);
            CHECK(before->read(0, 3) == "old");
        }
    }
    CHECK(read_file(path) == "newer");
}

#ifndef __EMSCRIPTEN__
TEST_CASE("two writers of one file are refused") {
    const Folder folder("writers");
    const auto first = AtomicFile::create(folder.file("a.qry"));
    REQUIRE(first);
    const auto second = AtomicFile::create(folder.file("a.qry"));
    REQUIRE(!second);
    CHECK(second.error().code == ErrorCode::file);
    REQUIRE((*first)->write("x"));
    REQUIRE((*first)->commit());
    CHECK(read_file(folder.file("a.qry")) == "x");
}
#endif

TEST_CASE("reading outside of a file is an error") {
    const SourcePtr source = memory_source("0123456789");
    CHECK(source->read(2, 3) == "234");
    CHECK(source->read(10, 0) == "");
    CHECK(!source->read(8, 3));
    CHECK(!source->read(11, 0));
    CHECK(!source->read(UINT64_MAX, 2));
    CHECK(!source->read(1, UINT64_MAX));
}

TEST_CASE("files that cannot be opened say why") {
    const Folder folder("missing");
    CHECK(open_file(folder.file("no.qry")).error().message.ends_with("there is no such file"));
    CHECK(open_file(folder.file("")).error().message.ends_with("it is a folder"));
    CHECK(!AtomicFile::create(folder.file("no/such/folder.qry")));
}
