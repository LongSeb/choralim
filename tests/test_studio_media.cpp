// SPDX-License-Identifier: GPL-3.0-or-later
#include "StudioMedia.h"
#include "TestChooser.h"
#include "AudioImport.h"
#include <thread>
#include <functional>
#include <filesystem>
// Substitute only the native dialog. The real command validation, async
// decoder, camera state and take attachment run in this translation unit.
#define FileChooser TestChooser
#include "../app/src/StudioMedia.cpp"
#undef FileChooser
#include "StudioCamera.h"
#include "TakeTransport.h"
#include <catch2/catch_test_macros.hpp>

namespace {
namespace ca = choralim::app;
namespace cc = choralim::core;

struct MediaSession {
    ca::TakeTransport transport{1.0};
    ca::TakeSession take{transport};
    ca::StudioMedia media{take};
    cc::CalibrationSnapshot tuning;

    MediaSession() { tuning.profile = cc::makeDefaultGuitarProfile(cc::Tuning{}); }

    juce::var send(const char* json)
    {
        int count = 0;
        juce::var reply;
        media.command(juce::JSON::parse(json), tuning, 48000, [&](juce::var v) {
            ++count;
            reply = v;
        });
        REQUIRE(count == 1);
        REQUIRE_FALSE(media.busy());
        return reply;
    }
};

TEST_CASE("Offline media bridge exposes only local analysis and starts with no camera", "[media]")
{
    MediaSession session;
    const auto caps = ca::StudioMedia::capabilities();
    REQUIRE(static_cast<bool>(caps["ok"]));
    CHECK(static_cast<bool>(caps["video"]));
    CHECK(static_cast<bool>(caps["localAnnotations"]));
    CHECK_FALSE(caps.hasProperty("openAIKeyPrompt"));
#ifdef CHORALIM_ENABLE_ONNX
    CHECK(static_cast<bool>(caps["tracking"]));
    CHECK(static_cast<bool>(caps["guitarIsolation"]));
#else
    CHECK_FALSE(static_cast<bool>(caps["tracking"]));
#endif
    const auto idle = session.send(R"({"action":"preview"})");
    REQUIRE(static_cast<bool>(idle["ok"]));
    CHECK_FALSE(static_cast<bool>(idle["ready"]));
    CHECK(idle["jpeg"].toString().isEmpty());
    const auto failed = session.media.takeCommand(
        juce::JSON::parse(R"({"action":"record","camera":true})"), session.tuning, 48000, true);
    CHECK(failed["error"].toString().contains("camera"));
    CHECK_FALSE(session.take.hasTake());
    CHECK(static_cast<bool>(session.send(R"({"action":"disable"})")["ok"]));
    session.media.tick();
}

TEST_CASE("Web requests cannot substitute file paths or stale take IDs for a native selection", "[media]")
{
    MediaSession session;
    for (const char* message : {
        R"({"action":"import","path":"/tmp/movie.mov"})", R"({"action":"chunk","offset":0})",
        R"({"action":"chunk","takeId":9,"offset":0})", R"({"action":"info","takeId":4})",
        R"({"action":"saveVideo","takeId":0})", R"({"action":"reviewKey"})", R"({})"}) {
        CAPTURE(message);
        const auto response = session.send(message);
        CHECK_FALSE(static_cast<bool>(response["ok"]));
        CHECK_FALSE(static_cast<bool>(response["cancelled"]));
        CHECK(response["error"].toString().isNotEmpty());
        CHECK_FALSE(response.hasProperty("data"));
    }
    CHECK(static_cast<bool>(session.send(R"({"action":"discard"})")["ok"]));
    CHECK_FALSE(session.take.hasTake());
    const auto started = session.media.takeCommand(
        juce::JSON::parse(R"({"action":"record"})"), session.tuning, 48000, true);
    REQUIRE(started["error"].toString().isEmpty());
    REQUIRE(session.take.recording());
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"enable"})")["ok"]));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"choose"})")["ok"]));
    CHECK(session.take.recording());
}

TEST_CASE("Camera lifecycle calls before setup cannot create a movie or leave capture pending", "[media]")
{
    ca::StudioCamera camera;
    juce::TemporaryFile movie(".mov");
    CHECK_FALSE(camera.ready());
    CHECK(camera.error().isEmpty());
    CHECK(camera.preview().isEmpty());
    CHECK(camera.offsetSeconds() == 0.);
    REQUIRE_THROWS_AS(camera.start(movie.getFile()), std::runtime_error);
    camera.stop();
    camera.disable();
    camera.disable();
    CHECK_FALSE(movie.getFile().exists());
    CHECK_FALSE(camera.writing());
}
} // namespace

TEST_CASE("Only a picked movie can serve bounded chunks, and discard revokes access", "[media]")
{
    MediaSession session;
    auto pick = [&](const juce::File& file) {
        juce::TestChooser::next = file;
        return session.send(R"({"action":"choose"})");
    };
    CHECK(static_cast<bool>(pick({})["cancelled"]));
    juce::TemporaryFile temp(".mov");
    const auto file = temp.getFile();
    REQUIRE(file.create().wasOk());
    CHECK_FALSE(static_cast<bool>(pick(file)["ok"]));
    std::vector<unsigned char> bytes(768 * 1024 + 3, 0x61);
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
    const auto info = pick(file);
    REQUIRE(static_cast<bool>(info["ok"]));
    CHECK(info["name"].toString() == file.getFileName());
    CHECK(info["mime"].toString() == "video/quicktime");
    CHECK(static_cast<bool>(info["video"]));
    CHECK(session.send(R"({"action":"chunk","offset":0})")["data"].toString().length() == 1024 * 1024);
    CHECK(session.send(R"({"action":"chunk","offset":786432})")["data"].toString() == "YWFh");
    for (const auto* invalid : {R"({"action":"chunk","offset":786435})",
                                R"({"action":"chunk","offset":"0"})", R"({"action":"chunk","offset":-1})"})
        CHECK_FALSE(static_cast<bool>(session.send(invalid)["ok"]));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"reviewKey"})")["available"]));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"import","openAI":true})")["ok"]));
    REQUIRE(static_cast<bool>(session.send(R"({"action":"discard"})")["ok"]));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"chunk","offset":0})")["ok"]));
}

TEST_CASE("Asynchronous import rejects overlapping commands and recovers after a decode error", "[media]")
{
    MediaSession session;
    juce::TemporaryFile input(".wav");
    const auto file = input.getFile();
    auto attempt = [&](bool valid) {
        juce::TestChooser::next = file;
        REQUIRE(static_cast<bool>(session.send(R"({"action":"choose"})")["ok"]));
        auto response = std::make_shared<juce::var>();
        session.media.command(juce::JSON::parse(R"({"action":"import"})"), session.tuning, 0,
                              [response](juce::var r) { *response = r; });
        REQUIRE(session.media.busy());
        bool denied = false;
        session.media.command(juce::JSON::parse(R"({"action":"discard"})"), session.tuning, 48000,
                              [&](juce::var r) { denied = !static_cast<bool>(r["ok"]); });
        CHECK(denied);
        for (int i = 0; i < 1000 && session.media.busy(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            session.media.tick();
        }
        REQUIRE_FALSE(session.media.busy());
        CHECK(static_cast<bool>((*response)["ok"]) == valid);
        CHECK(session.take.hasTake() == valid);
    };
    REQUIRE(file.replaceWithText("bad header"));
    attempt(false);
    REQUIRE(file.deleteFile());
    {
        std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
        auto options = juce::AudioFormatWriterOptions{}.withSampleRate(44100)
            .withNumChannels(1).withBitsPerSample(16);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(stream, options);
        REQUIRE(writer);
        juce::AudioBuffer<float> silence(1, 4410);
        silence.clear();
        REQUIRE(writer->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples()));
    }
    attempt(true);
    CHECK(session.transport.sampleRate() == 48000.);
    CHECK(session.transport.copySamples().size() == 4800);
    for (int i = 0; i < 1000 && !session.take.ready(); ++i) {
        session.take.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(session.take.ready());
    const auto id = juce::String(session.take.activeId());
    const auto info = session.send(("{\"action\":\"info\",\"takeId\":" + id + "}").toRawUTF8());
    CHECK_FALSE(static_cast<bool>(info["ok"]));
    CHECK(info["error"].toString().contains("Video"));
}

TEST_CASE("Movie metadata belongs only to the active take and camera clips are temporary", "[media]")
{
    MediaSession session;
    juce::TemporaryFile movie(".mov");
    const auto path = movie.getFile();
    REQUIRE(path.replaceWithText("abc"));
    auto clip = std::make_shared<ca::Clip>(path, std::nullopt);
    clip->offset = .125;
    clip->tracked.hints = {{.04, 6, .8}};
    session.take.importAudio(std::vector<float>(4800), 48000, session.tuning, 0, "sample", clip);
    for (int i = 0; i < 1000 && !session.take.ready(); ++i) {
        session.take.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(session.take.ready());
    const auto id = juce::String(session.take.activeId());
    const auto info = session.send(("{\"action\":\"info\",\"takeId\":" + id + "}").toRawUTF8());
    REQUIRE(static_cast<bool>(info["ok"]));
    CHECK(info["hints"].size() == 1);
    CHECK(static_cast<double>(info["offsetSeconds"]) == .125);
    CHECK_FALSE(static_cast<bool>(session.send(("{\"action\":\"saveVideo\",\"takeId\":" + id + "}").toRawUTF8())["ok"]));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"info","takeId":-1})")["ok"]));
    CHECK(path.existsAsFile());
    juce::TemporaryFile scratch(".mov");
    REQUIRE(scratch.getFile().replaceWithText("camera placeholder"));
    {
        ca::Clip capture(scratch.getFile(), std::nullopt, true);
        capture.cancel.store(true);
        capture.finalized.set_value();
        CHECK(capture.analyzeHand().empty());
    }
    CHECK_FALSE(scratch.getFile().exists());
}

TEST_CASE("Only a finalized camera movie can be copied to a new destination", "[media]")
{
    MediaSession session;
    juce::TemporaryFile scratch(".mov");
    const auto source = scratch.getFile();
    REQUIRE(source.replaceWithText("silent movie placeholder"));
    auto clip = std::make_shared<ca::Clip>(source, std::nullopt, true);
    clip->finalized.set_value();
    session.take.importAudio(std::vector<float>(4800), 48000, session.tuning, 0, "camera", clip);
    for (int i = 0; i < 1000 && !session.take.ready(); ++i) {
        session.take.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(session.take.ready());
    const auto save = "{\"action\":\"saveVideo\",\"takeId\":" + juce::String(session.take.activeId()) + "}";
    juce::TestChooser::next = source;
    CHECK_FALSE(static_cast<bool>(session.send(save.toRawUTF8())["ok"]));
    juce::TemporaryFile dest(".mov");
    juce::TestChooser::next = dest.getFile().withFileExtension("");
    auto reply = std::make_shared<juce::var>();
    session.media.command(juce::JSON::parse(save), session.tuning, 48000,
                          [reply](juce::var v) { *reply = v; });
    for (int i = 0; i < 1000 && session.media.busy(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        session.media.tick();
    }
    REQUIRE(static_cast<bool>((*reply)["ok"]));
    CHECK(dest.getFile().loadFileAsString() == source.loadFileAsString());

    // A removed temporary source must not erase an existing destination.
    REQUIRE(source.deleteFile());
    juce::TestChooser::next = dest.getFile();
    *reply = juce::var{};
    session.media.command(juce::JSON::parse(save), session.tuning, 48000,
                          [reply](juce::var v) { *reply = v; });
    for (int i = 0; i < 1000 && session.media.busy(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        session.media.tick();
    }
    REQUIRE_FALSE(session.media.busy());
    CHECK((*reply)["error"].toString().contains("save the camera movie"));
    CHECK(dest.getFile().loadFileAsString() == "silent movie placeholder");
}

namespace choralim::tests {
void withSilentMovie(const std::function<void(const juce::File&)>& inspect);
}

TEST_CASE("Camera offsets apply once to both annotations and overlay frames", "[media][media-edge]")
{
    choralim::tests::withSilentMovie([](const juce::File& file) {
        MediaSession session;
        auto clip = std::make_shared<ca::Clip>(file, ca::NeckLine{.1, .5, .8, .5});
        clip->offset = .125;
        clip->annotations = {{.01, 14, .99}};
        session.take.importAudio(std::vector<float>(24000), 48000, session.tuning, 0, "camera", clip);
        for (int i = 0; i < 1000 && !session.take.ready(); ++i) {
            session.take.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(session.take.ready());
        REQUIRE_FALSE(clip->tracked.hints.empty());
        CHECK(clip->tracked.hints.front().timeSec == .125 + .01);
        CHECK(clip->annotations.front().timeSec == .01);
        const auto id = juce::String(session.take.activeId());
        const auto info = session.send(("{\"action\":\"info\",\"takeId\":" + id + "}").toRawUTF8());
        REQUIRE(static_cast<bool>(info["ok"]));
        CHECK(info["warning"].toString().isEmpty());
        REQUIRE(info["hints"].size() > 0);
        const auto& first = info["hints"][0];
        CHECK(static_cast<double>(first["fret"]) == 14);
#ifdef CHORALIM_ENABLE_ONNX
        CHECK(first["points"].size() == 42);
        CHECK(static_cast<double>(first["timeSec"]) == .125);
#else
        CHECK(static_cast<double>(first["timeSec"]) == .125 + .01);
#endif
    });
}

TEST_CASE("Movie decode failures leave the take empty and hand failures preserve audio fallback", "[media][media-edge]")
{
    choralim::tests::withSilentMovie([](const juce::File& file) {
        MediaSession session;
        juce::TestChooser::next = file;
        REQUIRE(static_cast<bool>(session.send(R"({"action":"choose"})")["ok"]));
        auto reply = std::make_shared<juce::var>();
        session.media.command(juce::JSON::parse(R"({"action":"import"})"), session.tuning, 48000,
                              [reply](juce::var r) { *reply = r; });
        for (int i = 0; i < 1000 && session.media.busy(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            session.media.tick();
        }
        REQUIRE_FALSE(session.media.busy());
        CHECK((*reply)["error"].toString().contains("no readable audio"));
        CHECK_FALSE(session.take.hasTake());
        ca::Clip blank(file, std::nullopt);
        blank.sendFrames = true;
        CHECK(blank.analyzeHand().empty());
        CHECK(blank.warning.contains("No clear fretting hand"));
        CHECK_FALSE(blank.sendFrames);
        ca::Clip missing(file.getSiblingFile(juce::Uuid().toString() + ".mov"), ca::NeckLine{.1, .5, .8, .5});
        CHECK(missing.analyzeHand().empty());
        CHECK(missing.warning.contains("Used audio alone"));
    });
}

TEST_CASE("A sparse oversized movie cannot be selected or decoded", "[media][media-edge]")
{
    juce::TemporaryFile movie(".mov");
    const auto file = movie.getFile();
    REQUIRE(file.create().wasOk());
    std::filesystem::resize_file(file.getFullPathName().toStdString(), 256u * 1024u * 1024u + 1u);
    MediaSession session;
    juce::TestChooser::next = file;
    CHECK(session.send(R"({"action":"choose"})")["error"].toString().contains("256 MiB"));
    CHECK_FALSE(static_cast<bool>(session.send(R"({"action":"chunk","offset":0})")["ok"]));
}
