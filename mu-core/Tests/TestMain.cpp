// mu-core test runner - console entry that runs every juce::UnitTest registered in the
// link graph (each test file defines a `static MyTest x;` at file scope).
//
// Build:  cmake --build build --config Debug --target mu-core-tests
// Run:    build/mu-core/Tests/mu-core-tests_artefacts/Debug/mu-core-tests.exe
// Scope:  shared mu-core behaviour that needs no product: ProcessorCore (host transport
//         publishing, layer access). No ProcessorBase, mixer, FX or licensing sources are linked.

#include "Tests/TestSelection.h"
#include <juce_core/juce_core.h>
#include <cstdio>
#include <iostream>

class StdoutLogger : public juce::Logger
{
public:
    void logMessage(const juce::String& msg) override { std::cout << msg << std::endl; }
};

int main(int argc, char** argv)
{
    StdoutLogger logger;
    juce::Logger::setCurrentLogger(&logger);

    juce::UnitTestRunner runner;
    runner.setAssertOnFailure(false);
    mu_test::runSelected(runner, argc, argv);   // default: every test but the perf probes (categories ending "-perf"); --all, or one category (Tests/TestSelection.h)

    int totalFailures = 0;
    for (int i = 0; i < runner.getNumResults(); ++i)
        totalFailures += runner.getResult(i)->failures;

    std::printf("\n=== mu-core-tests: %d failure(s) across %d test result(s) ===\n",
                totalFailures, runner.getNumResults());
    juce::Logger::setCurrentLogger(nullptr);
    return totalFailures == 0 ? 0 : 1;
}
