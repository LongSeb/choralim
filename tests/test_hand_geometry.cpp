// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>
#include "HandGeometry.h"
#include "ReviewSampling.h"
#include "HandAnnotations.h"

using namespace choralim::app;

TEST_CASE("Four-wire corners map a mirrored neck in perspective", "[video]")
{
    auto map = juce::JSON::parse(R"({"firstFret":3,"lastFret":15,"timeSec":2,
        "points":[{"x":0.9,"y":0.6},{"x":0.9,"y":0.4},{"x":0.1,"y":0.7},{"x":0.1,"y":0.3}]})");
    const auto line = readLine(map).value();
    REQUIRE(readLine(neckData(line))->timeSec == 2);
    // Width doubles, so the halfway point lies a third of the way along the image.
    const auto contact = projectTip(line, {.6333333f,.5f}, 720,1280,{},7);
    REQUIRE(std::abs(contact.stringNumber-4) < .001);
    REQUIRE(std::abs(contact.fret-(3.38-12*std::log2(.75))) < .001);
    const auto moved = projectTip(line,{.7333333f,.55f},720,1280,{1,0,72,64,1},7);
    REQUIRE(std::abs(moved.fret-contact.fret) < .001);
    REQUIRE(projectTip(line,{.51f,.08f},720,1280,{},6).confidence == 0);
    map.getDynamicObject()->setProperty("firstFret", 15);
    REQUIRE_THROWS_AS(readLine(map), std::invalid_argument);
    map.getDynamicObject()->setProperty("firstFret", 3);
    map["points"].getArray()->swap(0,1);
    REQUIRE_THROWS_AS(readLine(map), std::invalid_argument);
}

TEST_CASE("Serialized finger evidence preserves unknown strings and distinct fingers", "[video]")
{
    choralim::core::FretHint sample{2.0,6,.9};
    sample.contacts[0] = {5,.8,2,.6};
    sample.contacts[2] = {7,.7,0,0};
    juce::Array<juce::var> list;
    list.add(handData(sample));
    auto observations = parseHandAnnotations(juce::var(list));
    REQUIRE(observations.size() == 1);
    REQUIRE(observations[0].contacts[0].stringNumber == 2);
    REQUIRE(observations[0].contacts[2].stringConfidence == 0);
    REQUIRE(observations[0].contacts[2].fret == 7);
}

TEST_CASE("Image review spends a bounded frame budget on local attacks", "[video]")
{
    std::vector<float> samples(8000 * 40);
    std::fill_n(samples.begin() + 800, 400, .75f);
    std::fill_n(samples.begin() + 5600, 400, .1f);
    std::fill_n(samples.begin() + 12000, 400, .55f);
    const auto times = reviewTimes(samples,8000);
    REQUIRE(times.size() == 32);
    CHECK(std::abs(times[0] - .115) < .001);
    CHECK(std::abs(times[1] - 1.515) < .001);
    CHECK(std::ranges::is_sorted(times));
    CHECK(times.back() < 40);
    CHECK(reviewTimes({},8000).empty());
}
