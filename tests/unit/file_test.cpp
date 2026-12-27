#include "engine/storage/file.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#endif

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

TEST_CASE("a file can be read as soon as it has its name") {
    // On Windows a file that is open without sharing cannot be opened again. It is still
    // open for writing at the moment when it gets its name.
    const Folder folder("shared");
    const std::string path = folder.file("a.qry");
    const auto file = AtomicFile::create(path);
    REQUIRE((*file)->write(std::string(2'000'000, 'x')));
    CHECK(open_file(path + std::string(unfinished)));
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

TEST_CASE("a file that is given up is gone although another program still reads it") {
    const Folder folder("given-up");
    const std::string path = folder.file("a.qry");
    SourcePtr reader; // as a virus scanner does
    {
        const auto file = AtomicFile::create(path);
        REQUIRE((*file)->write(std::string(2'000'000, 'x')));
        reader = *open_file(path + std::string(unfinished));
    }
    CHECK(folder.count() == 0);
    CHECK(AtomicFile::create(path));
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

#ifdef __linux__
TEST_CASE("a file for which there is no room leaves the old one as it was") {
    const Folder folder("full");
    const std::string path = folder.file("a.qry");
    {
        const auto file = AtomicFile::create(path);
        REQUIRE((*file)->write("old"));
        REQUIRE((*file)->commit());
    }
    // The system refuses to make a file longer than this, as it does on a full disk.
    rlimit before{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &before) == 0);
    auto* const handler = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit small{100'000, before.rlim_max};
    REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
    {
        const auto file = AtomicFile::create(path);
        REQUIRE(file);
        CHECK((*file)->write("new")); // waits in memory
        const auto written = (*file)->write(std::string(2'000'000, 'x'));
        REQUIRE(!written);
        CHECK(written.error().code == ErrorCode::file);
        CHECK(!(*file)->commit());
    }
    REQUIRE(setrlimit(RLIMIT_FSIZE, &before) == 0);
    std::signal(SIGXFSZ, handler);
    CHECK(folder.count() == 1);
    CHECK(read_file(path) == "old");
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
