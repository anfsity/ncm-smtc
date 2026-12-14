#include <boost/ut.hpp>

auto register_cli_tests() -> void;
auto register_cdp_protocol_tests() -> void;
auto register_state_tests() -> void;

auto main(int argc, char** argv) -> int {
    register_cli_tests();
    register_cdp_protocol_tests();
    register_state_tests();

    const bool failed = boost::ut::cfg<boost::ut::override>.run({
        .report_errors = true,
        .argc = argc,
        .argv = const_cast<const char**>(argv),
    });
    return failed ? 1 : 0;
}
