#include "quarry/version.hpp"

#include <CLI/CLI.hpp>

#include <cstdio>
#include <exception>
#include <string>

namespace {

int run(int argc, char** argv) {
    CLI::App app{"Columnar SQL engine with a visible query plan", "quarry"};
    app.set_version_flag("--version", "quarry " + std::string(quarry::version));
    CLI11_PARSE(app, argc, argv);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "quarry: %s\n", error.what());
        return 70;
    }
}
