// SPDX-License-Identifier: Apache-2.0
#include "NeckMotion.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

using choralim::app::NeckMotion;

constexpr int width = 640, height = 360, stride = width * 4 + 28;
constexpr int neckWidth = 52;
using Frame = std::vector<std::uint8_t>;

NeckMotion::Motion motion(double angle, double scale, double dx, double dy)
{
    const double a = scale * std::cos(angle), b = scale * std::sin(angle);
    return {a, b, dx + (1 - a) * 320 + b * 180, dy + (1 - a) * 180 - b * 320};
}

// Render the same sloping board over a stationary patterned background.
// The hand moves independently, including on the calibration frame.
Frame render(NeckMotion::Motion pose, int hand, bool brighten = false)
{
    Frame frame(stride * height, 255);
    constexpr std::array wires{100, 148, 193, 235, 275, 313, 349, 383, 415, 445, 473, 499, 523, 546};
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double u = x - pose.tx, v = y - pose.ty;
            const double scale2 = pose.a * pose.a + pose.b * pose.b;
            const double along = (pose.a * u + pose.b * v) / scale2;
            const double across = (pose.a * v - pose.b * u) / scale2 - 180 + (along - 320) / 8;
            int value = ((x / 13 + y / 17) % 2) ? 95 : 140;
            if (along > 84 && along < 560 && std::abs(across) < neckWidth / 2) {
                value = 40;
                for (int wire : wires)
                    if (std::abs(along - wire) < 1.6)
                        value = 210;
                for (int dot : {214, 294, 366, 430, 511})
                    if ((along - dot) * (along - dot) + across * across < 22)
                        value = 240;
                for (int string = -20; string <= 20; string += 8)
                    if (std::abs(across - string) < 0.6)
                        value += 15;
            }
            if (std::abs(x - hand) < 69 && y > 89 && y < 275)
                value = 165 + (x - hand + 69) % 32;
            const auto i = y * stride + 4 * x;
            frame[i] = frame[i + 1] = frame[i + 2] =
                static_cast<std::uint8_t>(brighten ? (value * 3 / 4 + 55) : value);
        }
    }
    return frame;
}

void calibrate(NeckMotion& tracker, const Frame& reference)
{
    tracker.setReference(reference.data(), width, height, stride,
                         100. / width, 207.5 / height, 546. / width, 151.75 / height, neckWidth);
}

NeckMotion::Motion track(const NeckMotion& tracker, const Frame& frame)
{
    return tracker.estimate(frame.data(), width, height, stride);
}

void checkAlignment(NeckMotion::Motion actual, NeckMotion::Motion expected)
{
    CAPTURE(actual.a, actual.b, actual.tx, actual.ty, actual.confidence);
    REQUIRE(actual.confidence > 0);
    CHECK(actual.confidence <= 1);
    for (double x : {100., 320., 546.}) {
        const double y = 180 - (x - 320) / 8;
        const double dx = (actual.a - expected.a) * x - (actual.b - expected.b) * y + actual.tx - expected.tx;
        const double dy = (actual.b - expected.b) * x + (actual.a - expected.a) * y + actual.ty - expected.ty;
        CAPTURE(x);
        CHECK(std::hypot(dx, dy) < 3);
    }
}

void checkFallback(NeckMotion::Motion result)
{
    CHECK(result.confidence == 0);
    CHECK(result.a == 1);
    CHECK(result.b == 0);
    CHECK(result.tx == 0);
    CHECK(result.ty == 0);
}

} // namespace

TEST_CASE("Neck motion follows frets through changing hand occlusion and exposure", "[neck-motion]")
{
    NeckMotion tracker;
    calibrate(tracker, render({}, 254));
    for (auto pose : {motion(0, 1, 53, -21), motion(0.12, 1.04, -32, 17), motion(-0.16, 0.94, 17, -32)}) {
        CAPTURE(pose.a, pose.b, pose.tx, pose.ty);
        checkAlignment(track(tracker, render(pose, 373, true)), pose);
    }
}

TEST_CASE("Neck motion is anchored to calibration across seeks and dropouts", "[neck-motion]")
{
    NeckMotion tracker;
    const auto reference = render({}, 334);
    calibrate(tracker, reference);
    const auto pose = motion(-0.045, 1, -16, 19);
    const auto moved = render(pose, 195);
    const auto before = track(tracker, moved);
    checkAlignment(before, pose);
    checkFallback(track(tracker, Frame(stride * height, 0)));
    checkAlignment(track(tracker, reference), {});
    const auto after = track(tracker, moved);
    CHECK(before.a == after.a);
    CHECK(before.b == after.b);
    CHECK(before.tx == after.tx);
    CHECK(before.ty == after.ty);
    CHECK(before.confidence == after.confidence);
}

TEST_CASE("Neck motion supports either wire order and different row padding", "[neck-motion]")
{
    NeckMotion tracker;
    const auto reference = render({}, 448);
    tracker.setReference(reference.data(), width, height, stride,
                         546. / width, 151.75 / height, 100. / width, 207.5 / height, neckWidth);
    const auto pose = motion(0.12, 1.04, -32, 17);
    const auto padded = render(pose, 490, true);
    Frame packed(width * height * 4);
    for (int y = 0; y < height; ++y)
        std::copy_n(padded.data() + y * stride, width * 4, packed.data() + y * width * 4);
    checkAlignment(tracker.estimate(packed.data(), width, height, width * 4), pose);
}

TEST_CASE("Partial occlusion does not shift the fit onto an adjacent string", "[neck-motion]")
{
    NeckMotion tracker;
    calibrate(tracker, render({}, 448));
    const auto pose = motion(-0.07, 1.04, 17, -32);
    for (int hand : {185, 373})
        checkAlignment(track(tracker, render(pose, hand, true)), pose);
}

TEST_CASE("Unusable neck calibrations and incompatible frames fail closed", "[neck-motion]")
{
    NeckMotion tracker;
    const auto reference = render({}, 310);
    checkFallback(track(tracker, reference));
    calibrate(tracker, reference);
    checkFallback(tracker.estimate(nullptr, width, height, stride));
    checkFallback(tracker.estimate(reference.data(), width, height - 1, stride));
    checkFallback(tracker.estimate(reference.data(), width, height, width * 4 - 1));
    calibrate(tracker, Frame(stride * height, 100));
    checkFallback(track(tracker, reference));
    Frame stripes(stride * height);
    for (int y = 0; y < height; ++y)
        std::fill_n(stripes.data() + y * stride, stride, (y / 8) % 2 ? 200 : 50);
    calibrate(tracker, stripes);
    checkFallback(track(tracker, stripes));
    for (double length : {0., std::numeric_limits<double>::quiet_NaN()}) {
        calibrate(tracker, reference);
        tracker.setReference(reference.data(), width, height, stride, 0.4, 0.5, 0.4 + length, 0.5, neckWidth);
        checkFallback(track(tracker, reference));
    }
}
