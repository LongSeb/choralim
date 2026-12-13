// SPDX-License-Identifier: GPL-3.0-or-later
//
// choralim-scanner — out-of-process VST3 plugin discovery and validation helper.
//
// Probes a single explicit VST3 path in a throwaway subprocess so a crashing, hung,
// or misbehaving third-party module can never interrupt Tap A Dry DI capture in the
// main Choralim studio application.

#include <choralim/core/version.hpp>

#if defined(JUCE_PLUGINHOST_VST3) && JUCE_PLUGINHOST_VST3
#if defined(JUCE_MODULE_AVAILABLE_juce_audio_processors) && JUCE_MODULE_AVAILABLE_juce_audio_processors
#include <juce_audio_processors/juce_audio_processors.h>
#define CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT 1
#elif defined(JUCE_MODULE_AVAILABLE_juce_audio_processors_headless) && JUCE_MODULE_AVAILABLE_juce_audio_processors_headless
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>
#define CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT 0
#elif defined(__has_include)
#if __has_include(<juce_audio_processors/juce_audio_processors.h>)
#include <juce_audio_processors/juce_audio_processors.h>
#define CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT 1
#else
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>
#define CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT 0
#endif
#else
#include <juce_audio_processors/juce_audio_processors.h>
#define CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT 1
#endif
#endif

#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <share.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

constexpr std::string_view kToolName = "choralim-scanner";
constexpr std::string_view kProtocolName = "choralim.scanner";
constexpr int kProtocolVersion = 1;

constexpr int kExitOk = 0;
constexpr int kExitScanFailed = 1;
constexpr int kExitUsage = 2;

struct ScanResult {
    bool ok = false;
    std::string name;
    std::string error;
    std::string manufacturer;
};

void appendJsonString(std::string& out, std::string_view value)
{
    out.push_back('"');
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20U) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

void printScanResult(const ScanResult& result)
{
    std::string json;
    json.reserve(96 + result.name.size() + result.error.size() + result.manufacturer.size());
    json += "{\"ok\":";
    json += result.ok ? "true" : "false";
    json += ",\"name\":";
    appendJsonString(json, result.name);
    json += ",\"error\":";
    appendJsonString(json, result.error);
    json += ",\"manufacturer\":";
    appendJsonString(json, result.manufacturer);
    json += "}\n";

    std::fwrite(json.data(), 1, json.size(), stdout);
    std::fflush(stdout);
}

void printUsage(std::FILE* stream)
{
    std::fprintf(stream,
                 "Usage: %.*s [--scan <path> | --version | --protocol | --help]\n"
                 "\n"
                 "Out-of-process VST3 plugin scanner for Choralim. Loads and validates a\n"
                 "single plugin in an isolated subprocess and writes one JSON object to stdout.\n"
                 "\n"
                 "  --scan <path>  Probe a VST3 file or .vst3 bundle as an audio effect.\n"
                 "  --version      Print the tool and Choralim core version.\n"
                 "  --protocol     Print the IPC handshake descriptor as one line of JSON.\n"
                 "  --help         Show this message.\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data());
}

void printVersion()
{
    std::printf("%.*s %s\n",
                static_cast<int>(kToolName.size()),
                kToolName.data(),
                choralim::core::kVersionString);
}

void printProtocol()
{
#if defined(JUCE_PLUGINHOST_VST3) && JUCE_PLUGINHOST_VST3
    constexpr std::string_view kCapabilities = "[\"vst3-scan\"]";
#else
    constexpr std::string_view kCapabilities = "[]";
#endif
    std::printf("{\"tool\":\"%.*s\",\"protocol\":\"%.*s\",\"protocolVersion\":%d,"
                "\"coreVersion\":\"%s\",\"capabilities\":%.*s}\n",
                static_cast<int>(kToolName.size()),
                kToolName.data(),
                static_cast<int>(kProtocolName.size()),
                kProtocolName.data(),
                kProtocolVersion,
                choralim::core::kVersionString,
                static_cast<int>(kCapabilities.size()),
                kCapabilities.data());
}

#if defined(_WIN32) && defined(_MSC_VER)
std::string wideToUtf8(std::wstring_view wide)
{
    if (wide.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(CP_UTF8,
                                             0,
                                             wide.data(),
                                             static_cast<int>(wide.size()),
                                             nullptr,
                                             0,
                                             nullptr,
                                             nullptr);
    if (required <= 0) {
        return {};
    }

    std::string utf8(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8,
                        0,
                        wide.data(),
                        static_cast<int>(wide.size()),
                        utf8.data(),
                        required,
                        nullptr,
                        nullptr);
    return utf8;
}
#endif

#if defined(JUCE_PLUGINHOST_VST3) && JUCE_PLUGINHOST_VST3

// Redirects fd 1 (stdout) to the OS null device while third-party plugin code runs,
// ensuring plugin diagnostics printed to stdout never corrupt the JSON response.
class ScopedStdoutSilence {
public:
    ScopedStdoutSilence()
    {
        std::fflush(stdout);
#if defined(_WIN32)
        savedFd_ = _dup(1);
        if (savedFd_ >= 0) {
            int nullFd = -1;
            if (_sopen_s(&nullFd, "NUL", _O_WRONLY, _SH_DENYNO, 0) == 0 && nullFd >= 0) {
                if (_dup2(nullFd, 1) != 0) {
                    _close(savedFd_);
                    savedFd_ = -1;
                }
                _close(nullFd);
            } else {
                _close(savedFd_);
                savedFd_ = -1;
            }
        }
#else
        savedFd_ = dup(1);
        if (savedFd_ >= 0) {
            const int nullFd = open("/dev/null", O_WRONLY);
            if (nullFd >= 0) {
                if (dup2(nullFd, 1) < 0) {
                    close(savedFd_);
                    savedFd_ = -1;
                }
                close(nullFd);
            } else {
                close(savedFd_);
                savedFd_ = -1;
            }
        }
#endif
    }

    ~ScopedStdoutSilence()
    {
        if (savedFd_ >= 0) {
            std::fflush(stdout);
#if defined(_WIN32)
            (void)_dup2(savedFd_, 1);
            _close(savedFd_);
#else
            (void)dup2(savedFd_, 1);
            close(savedFd_);
#endif
        }
    }

    ScopedStdoutSilence(const ScopedStdoutSilence&) = delete;
    ScopedStdoutSilence& operator=(const ScopedStdoutSilence&) = delete;

private:
    int savedFd_ = -1;
};

bool isChoralimPlugin(const juce::PluginDescription& desc)
{
    const auto name = desc.name.trim();
    const auto descriptiveName = desc.descriptiveName.trim();
    const auto manufacturer = desc.manufacturerName.trim();

    if (name.equalsIgnoreCase("Choralim")
        || name.equalsIgnoreCase("Choralim Capture")
        || name.equalsIgnoreCase("ChoralimPlugin")
        || descriptiveName.equalsIgnoreCase("Choralim")
        || descriptiveName.equalsIgnoreCase("Choralim Capture")
        || descriptiveName.equalsIgnoreCase("ChoralimPlugin")) {
        return true;
    }

    if (manufacturer.equalsIgnoreCase("Choralim")
        && (name.startsWithIgnoreCase("Choralim") || descriptiveName.startsWithIgnoreCase("Choralim"))) {
        return true;
    }

    return false;
}

bool supportsAudioEffectBusLayout(juce::AudioPluginInstance& instance)
{
    if (instance.getMainBusNumInputChannels() > 0 && instance.getMainBusNumOutputChannels() > 0) {
        return true;
    }

    const juce::AudioProcessor::BusesLayout candidateLayouts[] = {
        { { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } },
        { { juce::AudioChannelSet::mono() }, { juce::AudioChannelSet::stereo() } },
        { { juce::AudioChannelSet::mono() }, { juce::AudioChannelSet::mono() } },
    };

    for (const auto& layout : candidateLayouts) {
        if (instance.checkBusesLayoutSupported(layout)) {
            return true;
        }
    }

    return false;
}

ScanResult probeVst3Plugin(const juce::String& rawPath)
{
    ScanResult result;

    if (rawPath.trim().isEmpty()) {
        result.error = "Plugin path is empty.";
        return result;
    }

    const juce::File pluginFile = juce::File::isAbsolutePath(rawPath)
        ? juce::File(rawPath)
        : juce::File::getCurrentWorkingDirectory().getChildFile(rawPath);

    if (!pluginFile.exists()) {
        result.error = "Plugin path does not exist.";
        return result;
    }

    if (!pluginFile.hasFileExtension(".vst3")) {
        result.error = "Unsupported plugin format: expected a .vst3 file or bundle.";
        return result;
    }

    const juce::String pluginPath = pluginFile.getFullPathName();

    try {
        const ScopedStdoutSilence silencePluginStdout;
        const juce::ScopedJuceInitialiser_GUI juceInit;

#if CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT
        juce::VST3PluginFormat format;
#else
        juce::VST3PluginFormatHeadless format;
#endif

        if (!format.fileMightContainThisPluginType(pluginPath)) {
            result.error = "Unsupported plugin format: expected a .vst3 file or bundle.";
            return result;
        }

        juce::OwnedArray<juce::PluginDescription> descriptions;
        format.findAllTypesForFile(descriptions, pluginPath);

        if (descriptions.isEmpty()) {
            result.error = "No loadable VST3 plugin found at path.";
            return result;
        }

        // Reject any bundle containing Choralim itself before attempting instantiation.
        for (const auto* desc : descriptions) {
            if (desc != nullptr && isChoralimPlugin(*desc)) {
                result.name = desc->name.trim().toStdString();
                result.manufacturer = desc->manufacturerName.trim().toStdString();
                result.error = "Cannot load Choralim inside Choralim (self-load is not allowed).";
                return result;
            }
        }

        constexpr double kProbeSampleRate = 48000.0;
        constexpr int kProbeBlockSize = 512;

        ScanResult fallbackRejection;

        for (const auto* desc : descriptions) {
            if (desc == nullptr) {
                continue;
            }

            if (!desc->pluginFormatName.equalsIgnoreCase("VST3")) {
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = desc->name.trim().toStdString();
                    fallbackRejection.manufacturer = desc->manufacturerName.trim().toStdString();
                    fallbackRejection.error = "Unsupported plugin format: expected VST3.";
                }
                continue;
            }

            if (desc->isInstrument) {
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = desc->name.trim().toStdString();
                    fallbackRejection.manufacturer = desc->manufacturerName.trim().toStdString();
                    fallbackRejection.error = "Plugin is an instrument, not an audio effect.";
                }
                continue;
            }

            juce::String loadError;
            auto instance = format.createInstanceFromDescription(*desc, kProbeSampleRate, kProbeBlockSize, loadError);
            if (instance == nullptr) {
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = desc->name.trim().toStdString();
                    fallbackRejection.manufacturer = desc->manufacturerName.trim().toStdString();
                    fallbackRejection.error = loadError.trim().isNotEmpty()
                        ? loadError.trim().toStdString()
                        : "Failed to load VST3 plugin binary.";
                }
                continue;
            }

            juce::PluginDescription verified = *desc;
            instance->fillInPluginDescription(verified);

            const juce::String resolvedName = verified.name.trim().isNotEmpty()
                ? verified.name.trim()
                : (verified.descriptiveName.trim().isNotEmpty()
                       ? verified.descriptiveName.trim()
                       : pluginFile.getFileNameWithoutExtension());
            const juce::String resolvedManufacturer = verified.manufacturerName.trim();

            if (isChoralimPlugin(verified)) {
                instance.reset();
                result.name = resolvedName.toStdString();
                result.manufacturer = resolvedManufacturer.toStdString();
                result.error = "Cannot load Choralim inside Choralim (self-load is not allowed).";
                return result;
            }

            if (!verified.pluginFormatName.equalsIgnoreCase("VST3")) {
                instance.reset();
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = resolvedName.toStdString();
                    fallbackRejection.manufacturer = resolvedManufacturer.toStdString();
                    fallbackRejection.error = "Unsupported plugin format: expected VST3.";
                }
                continue;
            }

            if (verified.isInstrument) {
                instance.reset();
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = resolvedName.toStdString();
                    fallbackRejection.manufacturer = resolvedManufacturer.toStdString();
                    fallbackRejection.error = "Plugin is an instrument, not an audio effect.";
                }
                continue;
            }

            if (instance->isMidiEffect()) {
                instance.reset();
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = resolvedName.toStdString();
                    fallbackRejection.manufacturer = resolvedManufacturer.toStdString();
                    fallbackRejection.error = "Plugin is a MIDI effect without audio processing.";
                }
                continue;
            }

            if (!supportsAudioEffectBusLayout(*instance)) {
                instance.reset();
                if (fallbackRejection.error.empty()) {
                    fallbackRejection.name = resolvedName.toStdString();
                    fallbackRejection.manufacturer = resolvedManufacturer.toStdString();
                    fallbackRejection.error = "Plugin does not provide both audio input and audio output.";
                }
                continue;
            }

            instance.reset();
            result.ok = true;
            result.name = resolvedName.toStdString();
            result.manufacturer = resolvedManufacturer.toStdString();
            result.error.clear();
            return result;
        }

        if (!fallbackRejection.error.empty()) {
            return fallbackRejection;
        }

        result.error = "No compatible VST3 audio effect found at path.";
        return result;
    } catch (const std::exception& exc) {
        result.error = std::string("Exception while scanning VST3 plugin: ") + exc.what();
        return result;
    } catch (...) {
        result.error = "Unknown exception while scanning VST3 plugin.";
        return result;
    }
}

#else

ScanResult probeVst3Stub(std::string_view rawPath)
{
    ScanResult result;
    if (rawPath.empty()) {
        result.error = "Plugin path is empty.";
        return result;
    }
    result.error = "VST3 scanning is not enabled in this build.";
    return result;
}

#endif

} // namespace

#if defined(_WIN32) && defined(_MSC_VER)
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
#if defined(_WIN32)
    // Suppress Windows Error Reporting / missing-DLL modal popups so a broken
    // third-party module fails cleanly instead of blocking the parent studio app.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif

    if (argc < 2) {
        printUsage(stderr);
        return kExitUsage;
    }

#if defined(_WIN32) && defined(_MSC_VER)
    const std::string arg1 = wideToUtf8(argv[1] != nullptr ? std::wstring_view { argv[1] } : std::wstring_view {});
#else
    const std::string arg1 = argv[1] != nullptr ? std::string(argv[1]) : std::string {};
#endif

    if (arg1 == "--scan") {
        if (argc != 3) {
            ScanResult usageError;
            usageError.error = "Usage: choralim-scanner --scan <path>";
            printScanResult(usageError);
            return kExitUsage;
        }

#if defined(JUCE_PLUGINHOST_VST3) && JUCE_PLUGINHOST_VST3
#if defined(_WIN32) && defined(_MSC_VER)
        const juce::String rawPath(argv[2] != nullptr ? argv[2] : L"");
#else
        const juce::String rawPath = juce::String::fromUTF8(argv[2] != nullptr ? argv[2] : "");
#endif
        const ScanResult result = probeVst3Plugin(rawPath);
#else
#if defined(_WIN32) && defined(_MSC_VER)
        const std::string rawPath = wideToUtf8(argv[2] != nullptr ? std::wstring_view { argv[2] } : std::wstring_view {});
#else
        const std::string rawPath = argv[2] != nullptr ? std::string(argv[2]) : std::string {};
#endif
        const ScanResult result = probeVst3Stub(rawPath);
#endif
        printScanResult(result);
        return result.ok ? kExitOk : kExitScanFailed;
    }

    if (argc != 2) {
        printUsage(stderr);
        return kExitUsage;
    }

    if (arg1 == "--version" || arg1 == "-v") {
        printVersion();
        return kExitOk;
    }

    if (arg1 == "--protocol") {
        printProtocol();
        return kExitOk;
    }

    if (arg1 == "--help" || arg1 == "-h") {
        printUsage(stdout);
        return kExitOk;
    }

    std::fprintf(stderr,
                 "%.*s: unknown argument '%.*s'\n\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data(),
                 static_cast<int>(arg1.size()),
                 arg1.data());
    printUsage(stderr);
    return kExitUsage;
}
