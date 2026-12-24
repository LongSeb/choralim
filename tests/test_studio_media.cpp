// SPDX-License-Identifier: GPL-3.0-or-later
#include "StudioMedia.h"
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
