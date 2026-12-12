// SPDX-License-Identifier: GPL-3.0-or-later
//
// choralim-plugin-host — crash-isolated Tap B monitor-chain worker.
//
// Milestone 1.1 stub: answers --version and --protocol so the studio app can locate the binary
// and verify protocol compatibility. Milestone 2.1 adds the shared-memory audio ring and IPC
// control channel that run third-party amp sims (Tap B) here, so a plugin crash resets only the
// monitor bus and never interrupts Tap A Dry DI capture in the main process.

#include <choralim/core/version.hpp>

#include <cstdio>
#include <string_view>

namespace {

constexpr std::string_view kToolName = "choralim-plugin-host";
constexpr std::string_view kProtocolName = "choralim.plugin-host";
constexpr int kProtocolVersion = 1;

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;

void printUsage(std::FILE* stream)
{
    std::fprintf(stream,
                 "Usage: %.*s [--version | --protocol | --help]\n"
                 "\n"
                 "Crash-isolated plugin host for the Choralim Tap B monitor chain. Hosting\n"
                 "arrives in Milestone 2.1; this build only reports its version and IPC protocol.\n"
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
