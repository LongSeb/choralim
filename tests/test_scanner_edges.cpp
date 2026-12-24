// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_processors/juce_audio_processors.h>
#include <stdexcept>
#include <vector>

// Only the scanner's discovery boundary is synthetic. Keep JUCE metadata,
// layouts, paths and the production scanner's selection and error handling.
namespace juce {
namespace scanner_test {
enum class Kind {
    effect, badFile, emptyEntry, otherFormat, instrument, self, loadError, unnamedError,
    verifiedFormat, verifiedInstrument, verifiedSelf, midi, disconnected, mono,
    namedByDescription, unnamed, throws, unknown
};

struct Bundle {
    std::vector<Kind> entries;
    int loads = 0;
    double rate = 0;
    int blockSize = 0;
};
thread_local Bundle bundle;

struct Instance {
    Kind kind;
    void fillInPluginDescription(PluginDescription& desc) const
    {
        desc.name = "  Verified  ";
        if (kind == Kind::verifiedFormat) desc.pluginFormatName = "AudioUnit";
        if (kind == Kind::verifiedInstrument) desc.isInstrument = true;
        if (kind == Kind::verifiedSelf) desc.descriptiveName = " Choralim Capture ";
        if (kind == Kind::namedByDescription || kind == Kind::unnamed) desc.name.clear();
        if (kind == Kind::namedByDescription) desc.descriptiveName = "  Alternate  ";
    }
    bool isMidiEffect() const { return kind == Kind::midi; }
    int getMainBusNumInputChannels() const { return kind == Kind::effect ? 2 : 0; }
    int getMainBusNumOutputChannels() const { return 2; }
    bool checkBusesLayoutSupported(const AudioProcessor::BusesLayout& layout) const
    {
        return kind != Kind::disconnected && layout.inputBuses[0] == AudioChannelSet::mono()
            && layout.outputBuses[0] == AudioChannelSet::mono();
    }
};

struct Format {
    bool fileMightContainThisPluginType(const String&) const
    {
        return bundle.entries.empty() || bundle.entries.front() != Kind::badFile;
    }

    void findAllTypesForFile(OwnedArray<PluginDescription>& entries, const String&) const
    {
        for (auto kind : bundle.entries) {
            if (kind == Kind::emptyEntry) {
                entries.add(nullptr);
                continue;
            }
            auto* entry = entries.add(new PluginDescription());
            entry->uniqueId = static_cast<int>(kind);
            entry->pluginFormatName = kind == Kind::otherFormat ? "AU" : "vst3";
            entry->name = kind == Kind::self ? " Choralim Studio " : " Advertised ";
            entry->manufacturerName = kind == Kind::self ? " ChOrALiM " : " Acme ";
            entry->isInstrument = kind == Kind::instrument;
        }
    }

    std::unique_ptr<Instance> createInstanceFromDescription(const PluginDescription& desc,
                                                           double rate, int frames, String& error) const
    {
        ++bundle.loads;
        bundle.rate = rate;
        bundle.blockSize = frames;
        const auto kind = static_cast<Kind>(desc.uniqueId);
        if (kind == Kind::throws) throw std::runtime_error("fixture");
        if (kind == Kind::unknown) throw 42;
        if (kind == Kind::loadError) error = "  loader rejected module  ";
        if (kind == Kind::loadError || kind == Kind::unnamedError) return {};
        return std::make_unique<Instance>(Instance{kind});
    }
};

struct NoGui { ~NoGui() {} };
} // namespace scanner_test
} // namespace juce

// The insert target consumes JUCE without its VST3 host implementation.
// Use the production scanner branch here without loading a module or GUI.
#pragma push_macro("JUCE_PLUGINHOST_VST3")
#undef JUCE_PLUGINHOST_VST3
#define JUCE_PLUGINHOST_VST3 1
#define VST3PluginFormat scanner_test::Format
#define AudioPluginInstance scanner_test::Instance
#define ScopedJuceInitialiser_GUI scanner_test::NoGui
#define main scannerFixtureEntry
#include "../host/scanner/main.cpp"
#undef main
#undef ScopedJuceInitialiser_GUI
#undef AudioPluginInstance
#undef VST3PluginFormat
#undef CHORALIM_SCANNER_HAS_GUI_VST3_FORMAT
#pragma pop_macro("JUCE_PLUGINHOST_VST3")

namespace {
using juce::scanner_test::Kind;
using juce::scanner_test::bundle;

struct ScanFixture {
    juce::TemporaryFile file{".vst3"};
    ScanFixture() { REQUIRE(file.getFile().create().wasOk()); }
    ScanResult scan(std::initializer_list<Kind> entries)
    {
        bundle = {entries};
        return probeVst3Plugin(file.getFile().getFullPathName());
    }
};

TEST_CASE_METHOD(ScanFixture, "Scanner rejects unusable descriptors before instantiating a bundle", "[scanner]")
{
    CHECK(scan({Kind::badFile}).error.find(".vst3 file") != std::string::npos);
    CHECK(scan({}).error.find("No loadable") != std::string::npos);
    CHECK(scan({Kind::emptyEntry}).error.find("No compatible") != std::string::npos);
    const auto rejected = scan({Kind::otherFormat, Kind::instrument});
    CHECK_FALSE(rejected.ok);
    CHECK(rejected.error.find("expected VST3") != std::string::npos);
    CHECK(rejected.name == "Advertised");
    CHECK(rejected.manufacturer == "Acme");
    CHECK(bundle.loads == 0);
    CHECK(scan({Kind::instrument}).error.find("instrument") != std::string::npos);
    CHECK(bundle.loads == 0);
    CHECK(scan({Kind::effect, Kind::self}).error.find("self-load") != std::string::npos);
    CHECK(bundle.loads == 0);
}

TEST_CASE_METHOD(ScanFixture, "Scanner rechecks the loaded processor before accepting its audio buses", "[scanner]")
{
    for (const auto& [kind, reason] : std::initializer_list<std::pair<Kind, const char*>>{
             {Kind::verifiedFormat, "expected VST3"}, {Kind::verifiedInstrument, "instrument"},
             {Kind::midi, "MIDI effect"}, {Kind::disconnected, "audio input and audio output"}}) {
        CAPTURE(reason);
        const auto rejected = scan({kind});
        CHECK_FALSE(rejected.ok);
        CHECK(rejected.name == "Verified");
        CHECK(rejected.manufacturer == "Acme");
        CHECK(rejected.error.find(reason) != std::string::npos);
        CHECK(bundle.loads == 1);
    }
    CHECK(scan({Kind::verifiedSelf, Kind::effect}).error.find("self-load") != std::string::npos);
    CHECK(bundle.loads == 1);
    const auto mono = scan({Kind::instrument, Kind::disconnected, Kind::mono});
    CHECK(mono.ok);
    CHECK(mono.error.empty());
    CHECK(bundle.loads == 2);
    CHECK(bundle.rate == 48000.);
    CHECK(bundle.blockSize == 512);
    CHECK(scan({Kind::effect}).ok);
    CHECK(scan({Kind::namedByDescription}).name == "Alternate");
    CHECK(scan({Kind::unnamed}).name == file.getFile().getFileNameWithoutExtension().toStdString());
}

TEST_CASE_METHOD(ScanFixture, "Scanner reports the first useful error but accepts a later working effect", "[scanner]")
{
    CHECK(scan({Kind::loadError, Kind::midi}).error == "loader rejected module");
    CHECK(scan({Kind::unnamedError}).error.find("Failed to load") != std::string::npos);
    CHECK(scan({Kind::throws}).error.find("fixture") != std::string::npos);
    CHECK(scan({Kind::unknown}).error.find("Unknown exception") != std::string::npos);
    CHECK(scan({Kind::loadError, Kind::effect}).ok);
}

TEST_CASE("Scanner JSON keeps quotes, Unicode and control characters inside one field", "[scanner]")
{
    std::string encoded;
    appendJsonString(encoded, "a\"\\\b\f\n\r\t\x01\xc3\xb1");
    CHECK(encoded == "\"a\\\"\\\\\\b\\f\\n\\r\\t\\u0001\xc3\xb1\"");
}
} // namespace
