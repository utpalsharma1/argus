// ---------------------------------------------------------------------------
// Test runner.
//
//     ./bin/argus_tests             run everything
//     ./bin/argus_tests hungarian   run only tests whose name contains this
// ---------------------------------------------------------------------------
#include <iostream>
#include <string>

#include "test_framework.hpp"

#include "argus/core/log.hpp"

int main(int argc, char** argv) {
    // Tests exercise error paths deliberately; their warnings are noise here.
    argus::log::set_level(argus::log::Level::Error);

    std::string filter;
    if (argc > 1) {
        filter = argv[1];
        std::cout << "\n  filter: \"" << filter << "\"\n";
    }

    std::cout << "\n  Argus test suite\n";
    std::cout << "  " << std::string(60, '=') << "\n";

    return testing::run_all(filter);
}
