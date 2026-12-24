// SPDX-License-Identifier: GPL-3.0-or-later
#include "choralim/shell/CalibrationBridge.h"
#include "choralim/shell/TapAWorker.h"
#include "choralim/shell/WebUiResources.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <string_view>

namespace {
namespace shell = choralim::shell;
namespace profiles = shell::profiles;
namespace cc = choralim::core;

// Redirect all profile I/O before the bridge sees its host, including scans
// on failed requests. Each CTest process owns a separate nonexistent folder.
struct ProfileFolder {
    const juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("choralim-shell-" + juce::Uuid().toDashedString());
    juce::ScopedValueSetter<juce::File> redirect { profiles::profilesDirectoryOverride(), root };
    ~ProfileFolder() { root.deleteRecursively(); }
};

struct TestHost final : shell::CalibrationHost {
    cc::CalibrationSession session;
    shell::CalibrationOptions options;
    juce::String active;
    bool busy = false;

    cc::CalibrationSession& calibrationSession() override { return session; }
    bool canStartCalibration() const override { return !busy; }
    juce::String getActiveProfileId() const override { return active; }
    void setActiveProfileId(const juce::String& id) override { active = id; }
    shell::CalibrationOptions getCalibrationOptions() const override { return options; }
    void setCalibrationOptions(const shell::CalibrationOptions& value) override { options = value; }
};
} // namespace

TEST_CASE("Profile slugs keep file names local and distinguish international names", "[shell]")
{
    const ProfileFolder folder;
    CHECK(profiles::listProfiles().isEmpty());
    CHECK_FALSE(profiles::profileExists("    "));
    CHECK(profiles::sanitiseProfileId("  ../../   ") == "guitar-profile");
    CHECK(profiles::sanitiseProfileId("../A_7 // test!!") == "a_7-test");
    CHECK(profiles::profileFileForId("../../escape").getParentDirectory() == folder.root);
    CHECK(profiles::makeProfileIdBase("", "", "") == "guitar-custom-bridge");
    const auto first = shell::toJuceString(std::string_view{"\xe7\x99\xbd"});
    const auto second = shell::toJuceString(std::string_view{"\xe9\xbb\x92"});
    CHECK(profiles::makeProfileIdBase(first, {}, {}) != profiles::makeProfileIdBase(second, {}, {}));

    REQUIRE(folder.root.createDirectory().wasOk());
    const auto base = juce::String::repeatedString("x", profiles::kMaxProfileIdLength);
    CHECK(profiles::makeUniqueProfileId(base + "more") == base);
    REQUIRE(profiles::profileFileForId(base).create().wasOk());
    const auto copy = profiles::makeUniqueProfileId(base);
    REQUIRE(copy == base.dropLastCharacters(2) + "-2");
    REQUIRE(profiles::profileFileForId(copy).create().wasOk());
    CHECK(profiles::makeUniqueProfileId(base) == base.dropLastCharacters(2) + "-3");
}

TEST_CASE("Profile store rejects invalid files without listing them", "[shell]")
{
    const ProfileFolder folder;
    juce::String error;
    CHECK_FALSE(profiles::loadProfile("  ", &error));
    CHECK(error == "No profile id given.");
    const auto bad = profiles::profileFileForId("bad");
    CHECK_FALSE(profiles::loadProfile("bad", &error));
    CHECK(error == "Profile not found.");
    REQUIRE(folder.root.createDirectory().wasOk());
    REQUIRE(bad.create().wasOk());
    CHECK_FALSE(profiles::loadProfileFile(bad, &error));
    CHECK(error == "Profile file is empty.");
    REQUIRE(bad.replaceWithText("{broken"));
    CHECK_FALSE(profiles::loadProfileFile(bad, &error));
    CHECK(error.startsWith("Profile file is invalid:"));
    {
        juce::FileOutputStream output(bad);
        REQUIRE(output.openedOk());
        REQUIRE(output.setPosition(profiles::kMaxProfileFileBytes));
        REQUIRE(output.writeByte(0));
    }
    CHECK_FALSE(profiles::loadProfileFile(bad, &error));
    CHECK(error == "Profile file is too large.");
    CHECK(profiles::listProfiles().isEmpty());
}

TEST_CASE("Profile library sorts by modification time then natural file order and uses renamed ids", "[shell]")
{
    const ProfileFolder folder;
    auto guitar = cc::makeDefaultGuitarProfile(cc::Tuning{}, "Test guitar");
    guitar.profileId.clear();
    REQUIRE(profiles::saveProfile(guitar).isEmpty());
    const auto source = profiles::profileFileForId("test-guitar");
    REQUIRE(source.existsAsFile());
    for (const auto* id : { "copy-10", "copy-2" }) {
        const auto dest = profiles::profileFileForId(id);
        REQUIRE(source.copyFileTo(dest));
        REQUIRE(dest.setLastModificationTime(juce::Time(1600000000000LL)));
    }
    REQUIRE(source.setLastModificationTime(juce::Time(1610000000000LL)));
    REQUIRE(profiles::profileFileForId("incomplete").create().wasOk());
    const auto library = profiles::listProfiles();
    REQUIRE(library.size() == 3);
    CHECK(library[0]["profileId"].toString() == "test-guitar");
    CHECK(library[1]["profileId"].toString() == "copy-2");
    CHECK(library[2]["profileId"].toString() == "copy-10");
    CHECK(library[1]["name"].toString() == "Test guitar");
    CHECK(static_cast<int>(library[1]["stringCount"]) == 6);
    CHECK_FALSE(static_cast<bool>(library[1]["calibrated"]));
    const auto renamed = profiles::loadProfile(" Copy 2 ");
    REQUIRE(renamed.has_value());
    CHECK(renamed->profileId == "copy-2");

    guitar.instrument.name.clear();
    guitar.profileId = "unnamed";
    REQUIRE(profiles::saveProfile(guitar).isEmpty());
    REQUIRE(profiles::profileFileForId("unnamed").setLastModificationTime(juce::Time(1620000000000LL)));
    const auto updated = profiles::listProfiles();
    REQUIRE(updated.size() == 4);
    CHECK(updated[0]["name"].toString() == "unnamed");
}

TEST_CASE("Bridge updates the active profile but preserves namesakes on reconfiguration", "[shell]")
{
    const ProfileFolder folder;
    TestHost host;
    int callbacks = 0;
    shell::CalibrationBridge bridge(host, [&] { ++callbacks; });
    CHECK_FALSE(bridge.consumeSummaryChange());
    const auto request = juce::JSON::parse(R"({"instrumentName":"Seven","stringCount":7,
        "strings":[{"stringNumber":7,"targetHz":62.75}],"plucksPerString":3,"includeFret12Pass":true})");
    bridge.configure(request);
    const auto initial = bridge.saveProfile(" ");
    REQUIRE(static_cast<bool>(initial["ok"]));
    const auto id = initial["profileId"].toString();
    REQUIRE(id.isNotEmpty());
    CHECK(id.contains("-custom-"));
    CHECK(host.active == id);
    CHECK(callbacks == 2);
    CHECK_FALSE(bridge.consumeSummaryChange());
    CHECK_FALSE(bridge.createEventPayload().hasProperty("savedProfiles"));
    const auto repeat = bridge.saveProfile("Seven");
    CHECK(repeat["profileId"].toString() == id);
    CHECK(repeat["savedProfiles"].size() == 1);
    bridge.configure(request);
    CHECK(host.active.isEmpty());
    const auto duplicate = bridge.saveProfile("Seven");
    CHECK(duplicate["profileId"].toString() == id + "-2");
    CHECK(duplicate["savedProfiles"].size() == 2);

    bridge.configure(juce::JSON::parse(R"({"stringCount":6,"plucksPerString":1})"));
    const auto loaded = bridge.loadProfile(id);
    REQUIRE(static_cast<bool>(loaded["ok"]));
    CHECK(host.active == id);
    CHECK(static_cast<int>(loaded["calibration"]["plucksPerString"]) == 1);
    CHECK(static_cast<bool>(loaded["calibration"]["enableFret12Pass"]));
    const auto snapshot = host.session.getSnapshot();
    REQUIRE(snapshot.profile.findString(7) != nullptr);
    CHECK(snapshot.profile.findString(7)->targetHz == 62.75);
    const auto missing = bridge.loadProfile("gone");
    CHECK_FALSE(static_cast<bool>(missing["ok"]));
    CHECK(missing["error"].toString().isNotEmpty());
    CHECK(host.active == id);

    shell::restoreSession(host.session, {}, nullptr);
    CHECK(bridge.consumeSummaryChange());
    CHECK_FALSE(bridge.consumeSummaryChange());
}

TEST_CASE("A failed save leaves the active profile and instrument untouched", "[shell]")
{
    const ProfileFolder folder;
    REQUIRE(folder.root.create().wasOk()); // a file blocks creation of the directory
    TestHost host;
    host.active = "previous";
    const auto before = host.session.getSnapshot().profile.instrument.name;
    shell::CalibrationBridge bridge(host, {});
    const auto result = bridge.saveProfile("New instrument");
    CHECK_FALSE(static_cast<bool>(result["ok"]));
    CHECK(result["error"].toString().isNotEmpty());
    CHECK(result["profileId"].toString().isEmpty());
    CHECK(host.active == "previous");
    CHECK(host.session.getSnapshot().profile.instrument.name == before);
}

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE
TEST_CASE("The registered calibration commands respect transport and active capture", "[shell]")
{
    const ProfileFolder folder;
    TestHost host;
    shell::CalibrationBridge bridge(host, {});
    const auto options = bridge.addNativeFunctions({});
    const auto call = [&](const char* name, juce::Array<juce::var> args = {}) {
        const auto& functions = options.getNativeFunctions();
        const auto entry = functions.find(juce::Identifier(name));
        REQUIRE(entry != functions.end());
        juce::var response;
        int completions = 0;
        entry->second(args, [&](juce::var result) { response = result; ++completions; });
        REQUIRE(completions == 1);
        return response;
    };
    CHECK(call("getCalibrationState")["phase"].toString() == "idle");
    CHECK(call("configureCalibration")["savedProfiles"].size() == 0);
    host.busy = true;
    const auto blocked = call("startCalibration");
    CHECK_FALSE(static_cast<bool>(blocked["active"]));
    CHECK(blocked["statusMessage"].toString().contains("playback"));
    host.busy = false;
    CHECK(call("startCalibration")["phase"].toString() == "noise_floor");
    CHECK(call("skipNoiseFloor")["phase"].toString() == "open_pluck");
    CHECK(static_cast<int>(call("selectCalibrationString", { "3" })["activeStringNumber"]) == 3);
    CHECK(static_cast<int>(call("retryCalibrationString")["activeStringNumber"]) == 3);
    const auto save = call("saveCalibrationProfile", { "In progress" });
    REQUIRE(static_cast<bool>(save["ok"]));
    CHECK(static_cast<bool>(save["calibration"]["active"]));
    CHECK(call("cancelCalibration")["phase"].toString() == "idle");
    CHECK(call("listCalibrationProfiles").size() == 1);
    CHECK(static_cast<bool>(call("loadCalibrationProfile", { save["profileId"] })["ok"]));
}

TEST_CASE("Embedded web resources resolve versioned paths and use appropriate media types", "[shell]")
{
    const auto index = shell::serveWebUiResource("/");
    REQUIRE(index.has_value());
    CHECK(index->mimeType == "text/html");
    CHECK_FALSE(index->data.empty());
    const auto alias = shell::serveWebUiResource("juce://studio/index.html?build=2#view");
    REQUIRE(alias.has_value());
    CHECK(alias->data == index->data);
    const auto script = shell::serveWebUiResource("/src/playback.js?v=1");
    REQUIRE(script.has_value());
    CHECK(script->mimeType == "application/javascript");
    CHECK_FALSE(shell::serveWebUiResource("/missing.html"));
    CHECK_FALSE(shell::serveWebUiResource("../../profile.json"));
    CHECK(std::string_view(shell::mimeTypeForFile("theme.CSS")) == "text/css");
    CHECK(std::string_view(shell::mimeTypeForFile("data.json")) == "application/json");
    CHECK(std::string_view(shell::mimeTypeForFile("mark.svg")) == "image/svg+xml");
    CHECK(std::string_view(shell::mimeTypeForFile("image.png")) == "image/png");
    CHECK(std::string_view(shell::mimeTypeForFile("image.jpeg")) == "image/jpeg");
    CHECK(std::string_view(shell::mimeTypeForFile("font.woff2")) == "font/woff2");
    CHECK(std::string_view(shell::mimeTypeForFile("font.woff")) == "font/woff");
    CHECK(std::string_view(shell::mimeTypeForFile("x.bin")) == "application/octet-stream");
}
#endif

TEST_CASE("Bridge value conversions distinguish false, absent and non-finite fields", "[shell]")
{
    CHECK(shell::numberFromVar(juce::int64{12345678901LL}) == 12345678901.);
    CHECK(shell::numberFromVar(" 1.25e+2 ") == 125.);
    CHECK_FALSE(shell::numberFromVar(" "));
    CHECK_FALSE(shell::numberFromVar("44.1k"));
    CHECK_FALSE(shell::numberFromVar(true));
    CHECK_FALSE(shell::numberFromVar(std::numeric_limits<double>::infinity()));
    CHECK_FALSE(shell::numberFromVar(std::numeric_limits<double>::quiet_NaN()));
    CHECK(shell::boolFromVar(" TrUe ") == true);
    CHECK(shell::boolFromVar("1") == true);
    CHECK(shell::boolFromVar("false") == false);
    CHECK(shell::boolFromVar("0") == false);
    CHECK(shell::boolFromVar(0) == false);
    CHECK_FALSE(shell::boolFromVar("unavailable").has_value());
}

TEST_CASE("Legacy tuning layouts converge on high-string-first order and explicit targets win", "[shell]")
{
    cc::CalibrationSnapshot state;
    state.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const auto parse = [&](const char* data) {
        return shell::parseCalibrationConfig(juce::JSON::parse(data), state, {}).first.tuning;
    };
    for (const auto* data : {
            R"({"midiNotes":[63,59,55,50,45,38]})",
            R"({"customMidis":[38,45,50,55,59,63]})",
            R"({"customMidis":[63,59,55,50,45,38]})",
            R"({"customMidis":{"1":63,"6":38,"9":45}})",
            R"({"customMidis":[{"stringIndex":1,"midiNote":63},{"stringNumber":6,"midiNote":38}]})" }) {
        CAPTURE(data);
        const auto tuning = parse(data);
        CHECK(tuning.stringSpec(1).midiNote == 63);
        CHECK(tuning.stringSpec(3).midiNote == 55);
        CHECK(tuning.stringSpec(6).midiNote == 38);
    }
    CHECK_FALSE(parse(R"({"customMidis":[63,null,55,50,45,38]})").isCustom());
    const auto tuning = parse(R"({"midiNotes":[63,59,55,50,45,38],"customMidis":{"1":62},
        "strings":[{"stringIndex":1,"targetHz":333.5},{"stringNumber":2,"targetHz":1500},
                   {"stringNumber":6,"targetHz":1}]})");
    CHECK(tuning.stringSpec(1).targetHz == 333.5);
    CHECK(tuning.stringSpec(1).midiNote == 64);
    CHECK(tuning.stringSpec(2).targetHz == 1400);
    CHECK(tuning.stringSpec(6).targetHz == 20);
}

TEST_CASE("Partial configuration retains exact frequencies and sanitizes instrument limits", "[shell]")
{
    cc::CalibrationSnapshot state;
    auto tuning = cc::Tuning::fromPreset("drop-d");
    REQUIRE(tuning.setStringHz(1, 331.5));
    state.profile = cc::makeDefaultGuitarProfile(tuning, "Original", 650, "Neck");
    const auto request = juce::JSON::parse(R"({
        "presetId":"custom","pickupPositionLabel":" Bridge ","instrumentName":"  ",
        "referenceA4Hz":500,"scaleLengthMm":-5,"plucksPerString":"6","includeFret12Pass":"TRUE"
    })");
    const auto [config, options] = shell::parseCalibrationConfig(request, state, {});
    CHECK(config.instrumentName == "Original");
    CHECK(config.pickupLabel == "Bridge");
    CHECK(config.scaleLengthMm == 450);
    CHECK(config.tuning.referenceA4Hz() == 466);
    CHECK(config.tuning.stringSpec(1).targetHz == 331.5);
    CHECK(config.tuning.stringSpec(6).midiNote == 38);
    CHECK_FALSE(config.tuning.hasStringHzOverride(6));
    CHECK(config.plucksPerString == 3);
    CHECK(options.enableFret12Pass);
    const auto reset = shell::parseCalibrationConfig(
        juce::JSON::parse(R"({"presetId":"e-standard","stringCount":12})"), state, options).first;
    CHECK(reset.tuning.presetId() == "b-standard-7");
    CHECK(reset.tuning.stringCount() == 7);
    CHECK(reset.includeFret12Pass);
    CHECK(reset.plucksPerString == 3);
}

TEST_CASE("WebView snapshots infer missing harmonics and filter invalid measurements", "[shell]")
{
    cc::CalibrationSnapshot state;
    state.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    state.phase = cc::CalibrationPhase::Fret12Pluck;
    auto& string = state.profile.strings.front();
    string.label.clear();
    string.targetHz = 0;
    string.f0Hz = 100;
    string.fletcherB0 = 0;
    string.partialFrequenciesHz = { 100, -1, 400 };
    string.partialAmplitudesRelDb = { -3 };
    string.partialDecayDbPerS = { -1 };
    state.lastPartials.push_back({ 4, 400, 400, 0, -8, 25, -2 });
    // A new measurement of the same harmonics still needs a UI update.
    const auto signature = shell::detail::partialsSignature(state.lastPartials);
    auto changed = state.lastPartials;
    changed.front().amplitudeRelDb -= 1;
    CHECK(shell::detail::partialsSignature(changed) != signature);
    changed = state.lastPartials;
    changed.front().measuredHz += 0.5;
    CHECK(shell::detail::partialsSignature(changed) != signature);
    state.liveTuner.frequencyHz = std::numeric_limits<double>::quiet_NaN();
    const auto snapshot = shell::serializeCalibrationSnapshot(state, {});
    CHECK(snapshot["phase"].toString() == "fret12_pluck");
    CHECK(static_cast<double>(snapshot["liveTuner"]["frequencyHz"]) == 0);
    CHECK(static_cast<double>(snapshot["lastPartials"][0]["snrDb"]) == 25);
    const auto& line = snapshot["profile"]["strings"][0];
    CHECK(line["label"].toString().isNotEmpty());
    CHECK(static_cast<double>(line["targetHz"]) == cc::Tuning::midiToHz(string.midiNote));
    const auto& partials = line["partials"];
    REQUIRE(partials.size() == 2);
    CHECK(static_cast<int>(partials[1]["n"]) == 4);
    CHECK(static_cast<double>(partials[0]["amplitudeRelDb"]) == -3);
    CHECK(static_cast<double>(partials[1]["amplitudeRelDb"]) == -120);
    CHECK(static_cast<double>(partials[1]["decayDbPerS"]) == 0);
    CHECK(shell::inferHarmonicNumber(700 * std::sqrt(1.49), 100, .01) == 7);
    CHECK(std::string_view(shell::phaseToString(cc::CalibrationPhase::Completed)) == "completed");
    CHECK(juce::JSON::parse(juce::JSON::toString(snapshot)).isObject());
}

TEST_CASE("Tap A drains multiple chunks of silence and reports the latest transport on shutdown", "[shell]")
{
    cc::DualPathRouter router;
    cc::CalibrationSession session;
    const std::atomic<double> rate { 0.0 };
    shell::TapAWorker worker("Test dry input", router, session, rate);
    CHECK_FALSE(worker.getStats().running);
    cc::AudioBlockMetadata block;
    block.sampleRate = 0;
    router.processBlock(nullptr, nullptr, nullptr, 4096, block);
    block.isPlaying = block.isRecording = true;
    block.bpm = 112;
    router.processBlock(nullptr, nullptr, nullptr, 512, block);
    worker.start(juce::Thread::Priority::normal);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (worker.getStats().consumedSamples < 4608 && std::chrono::steady_clock::now() < until)
        juce::Thread::sleep(1);
    worker.stop();
    const auto stats = worker.getStats();
    CHECK_FALSE(stats.running);
    CHECK(stats.consumedSamples == 4608);
    CHECK(stats.consumedBlocks == 2);
    CHECK(stats.sampleRate == shell::TapAWorker::kFallbackSampleRate);
    CHECK(stats.hostBpm == 112);
    CHECK(stats.hostIsPlaying);
    CHECK(stats.hostIsRecording);
    CHECK(router.tapAAvailableSamples() == 0);
}
