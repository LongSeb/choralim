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

TEST_CASE("Edited wires follow the neck through perspective and camera motion", "[video]")
{
    const auto map = juce::JSON::parse(R"({"firstFret":3,"lastFret":6,"timeSec":2,
        "points":[{"x":0.9,"y":0.6},{"x":0.9,"y":0.4},{"x":0.1,"y":0.7},{"x":0.1,"y":0.3}],
        "wires":[0,0.2,0.5,1]})");
    const auto line = readLine(juce::JSON::parse(juce::JSON::toString(neckData(*readLine(map))))).value();
    REQUIRE(line.wires == std::vector<double>{0, .2, .5, 1});
    // The far end is twice as wide as the near end. Forward-project
    // independent positions along string 3 of 7 onto the mirrored image.
    const auto tip = [](double u) {
        const double t = u / (2 - u);
        return HandPoint{static_cast<float>(.9 - .8*t), static_cast<float>(.5 + .1*(1+t)/3)};
    };
    for (int i = 0; i <= 3; ++i) {
        const auto p = tip(line.wires[static_cast<std::size_t>(i)]);
        const auto contact = projectTip(line,p,720,1280,{},7);
        CHECK(std::abs(contact.fret - (3.38 + i)) < .001);
        CHECK(std::abs(contact.stringNumber - 3) < .001);
    }
    const auto p = tip(.35);
    const NeckMotion::Motion m{.96,.1,40,-32,1};
    const HandPoint moved{static_cast<float>((m.a*p.x*720-m.b*p.y*1280+m.tx)/720),
                          static_cast<float>((m.b*p.x*720+m.a*p.y*1280+m.ty)/1280)};
    const auto contact = projectTip(line,moved,720,1280,m,7);
    const auto expected = 4.38 - 12*std::log2((1 + std::exp2(-1./12))/2);
    CHECK(std::abs(contact.fret - expected) < .001);
    CHECK(std::abs(contact.stringNumber - 3) < .001);
}

TEST_CASE("Default wire positions match the original continuous fret map", "[video]")
{
    auto data = juce::JSON::parse(R"({"firstFret":4,"lastFret":20,
        "points":[{"x":0.2,"y":0.6},{"x":0.2,"y":0.4},{"x":0.8,"y":0.6},{"x":0.8,"y":0.4}]})");
    const auto original = readLine(data).value();
    CHECK_FALSE(neckData(original).hasProperty("wires"));
    juce::Array<juce::var> wires;
    for (int i = 0; i <= 16; ++i)
        wires.add((1 - std::exp2(-i/12.)) / (1 - std::exp2(-16./12.)));
    data.getDynamicObject()->setProperty("wires", std::move(wires));
    const auto adjusted = readLine(data).value();
    // Include both ends outside the marked region of this cropped neck.
    for (int i = 10; i <= 90; ++i) {
        const HandPoint p{static_cast<float>(i/100.), .5f};
        const auto before = projectTip(original,p,960,540,{},6);
        const auto after = projectTip(adjusted,p,960,540,{},6);
        CHECK(std::abs(before.fret - after.fret) < .00001);
    }
}

TEST_CASE("Hand search uses the projected location of a measured twelfth wire", "[video]")
{
    auto map = juce::JSON::parse(R"({"firstFret":11,"lastFret":13,
        "points":[{"x":0.1,"y":0.6},{"x":0.1,"y":0.4},{"x":0.9,"y":0.7},{"x":0.9,"y":0.3}],
        "wires":[0,0.4,1]})");
    const auto line = readLine(map).value();
    CHECK(std::abs(line.x12 - .3) < .00001);
    CHECK(std::abs(line.y12 - .5) < .00001);
}

TEST_CASE("Only complete, ordered wire arrays can override fret spacing", "[video]")
{
    auto map = juce::JSON::parse(R"({"firstFret":0,"lastFret":3,
        "points":[{"x":0.1,"y":0.6},{"x":0.1,"y":0.4},{"x":0.9,"y":0.6},{"x":0.9,"y":0.4}]})");
    for (const auto* bad : {"[]", "[0,0.4,1]", "[0,0.4,0.6,0.8,1]", "[0,0.8,0.2,1]",
                            "[0,0.2,0.2,1]", "[0.1,0.4,0.8,1]", "[0,0.4,0.8,0.9]",
                            "[0,-0.1,0.4,1]", "[0,0.4,1.1,1]", "[0,null,0.8,1]",
                            R"([0,"0.4",0.8,1])", "[0,false,0.8,1]", "{}"}) {
        CAPTURE(bad);
        map.getDynamicObject()->setProperty("wires", juce::JSON::parse(bad));
        CHECK_THROWS_AS(readLine(map), std::invalid_argument);
    }
    auto legacy = juce::JSON::parse(R"({"x0":0,"y0":0.5,"x12":0.8,"y12":0.5})");
    REQUIRE(readLine(legacy).has_value());
    CHECK_FALSE(neckData(*readLine(legacy)).hasProperty("wires"));
    legacy.getDynamicObject()->setProperty("wires", juce::JSON::parse("[0,1]"));
    CHECK_THROWS_AS(readLine(legacy), std::invalid_argument);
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
