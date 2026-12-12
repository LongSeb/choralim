// SPDX-License-Identifier: GPL-3.0-or-later
//
// choralim-scanner — out-of-process VST3 / AU / CLAP discovery helper.
//
// Milestone 1.1 stub: answers --version and --protocol so the studio app can locate the binary
// and verify protocol compatibility before Milestone 2.1 adds real scanning. A plugin that crashes
// during a scan will only ever take down this process, never the Tap A Dry DI capture.

#include <choralim/core/version.hpp>

#include <cstdio>
#include <string_view>

namespace {

constexpr std::string_view kToolName = "choralim-scanner";
constexpr std::string_view kProtocolName = "choralim.scanner";
constexpr int kProtocolVersion = 1;

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;

void printUsage(std::FILE* stream)
{
    std::fprintf(stream,
                 "Usage: %.*s [--version | --protocol | --help]\n"
                 "\n"
                 "Out-of-process plugin scanner for Choralim. Plugin discovery arrives in\n"
                 "Milestone 2.1; this build only reports its version and IPC protocol.\n"
                 "\n"
                 "  --version   Print the tool and Choralim core version.\n"
                 "  --protocol  Print the IPC handshake descriptor as one line of JSON.\n"
                 "  --help      Show this message.\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data());
}

void printVersion()
{
    std::printf("%.*s %s\n", static_cast<int>(kToolName.size()), kToolName.data(), choralim::core::kVersionString);
}

void printProtocol()
{
    std::printf("{\"tool\":\"%.*s\",\"protocol\":\"%.*s\",\"protocolVersion\":%d,"
                "\"coreVersion\":\"%s\",\"capabilities\":[]}\n",
                static_cast<int>(kToolName.size()),
                kToolName.data(),
                static_cast<int>(kProtocolName.size()),
                kProtocolName.data(),
                kProtocolVersion,
                choralim::core::kVersionString);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        printUsage(stderr);
        return kExitUsage;
    }

    const std::string_view argument { argv[1] };

    if (argument == "--version" || argument == "-v") {
        printVersion();
        return kExitOk;
    }

    if (argument == "--protocol") {
        printProtocol();
        return kExitOk;
    }

    if (argument == "--help" || argument == "-h") {
        printUsage(stdout);
        return kExitOk;
    }

    std::fprintf(stderr,
                 "%.*s: unknown argument '%.*s'\n\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data(),
                 static_cast<int>(argument.size()),
                 argument.data());
    printUsage(stderr);
    return kExitUsage;
}
