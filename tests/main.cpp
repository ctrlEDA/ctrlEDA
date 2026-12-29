#include <catch2/catch_session.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

namespace {
bool failed = false;
struct Watch : Catch::EventListenerBase {
    using EventListenerBase::EventListenerBase;
    void testRunEnded(const Catch::TestRunStats& run) override { failed = run.totals.assertions.failed > 0 || run.totals.testCases.failed > 0; }
};
CATCH_REGISTER_LISTENER(Watch)
}  // namespace

// Catch ends with the number of checks that failed, and with 4 when a test was skipped: ctest took a test with four
// failures for one that was skipped.
int main(int argc, char* argv[]) {
    const int result = Catch::Session().run(argc, argv);
    return failed ? 1 : result;
}
