// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VideoAnalysis.h"
#include "NeckMotion.h"
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace choralim::app {
inline double triangle(HandPoint a, HandPoint b, HandPoint c)
{
    return (b.x-a.x)*(c.y-a.y) - (b.y-a.y)*(c.x-a.x);
}

inline std::optional<NeckLine> readLine(const juce::var& value)
{
    if (!value.isObject()) return {};
    const auto number = [](const juce::var& n, double low, double high) {
        const double x = static_cast<double>(n);
        if (!(n.isDouble() || n.isInt() || n.isInt64()) || !(x >= low && x <= high))
            throw std::invalid_argument("Check the fretboard coordinates.");
        return x;
    };
    if (!value.hasProperty("points")) {
        NeckLine line{number(value["x0"], -2, 3), number(value["y0"], -2, 3),
                      number(value["x12"], -2, 3), number(value["y12"], -2, 3)};
        if (std::hypot(line.x0 - line.x12, line.y0 - line.y12) < 0.05)
            throw std::invalid_argument("Move the guitar closer and mark the neck again.");
        return line;
    }
    NeckLine line{};
    auto* points = value["points"].getArray();
    const auto first = number(value["firstFret"], 0, 23);
    const auto last = number(value["lastFret"], 1, 24);
    if (!points || points->size() != 4 || first >= last || std::floor(first) != first || std::floor(last) != last)
        throw std::invalid_argument("Select two different fret wires and mark both outer strings.");
    for (int i = 0; i < 4; ++i) {
        const auto& p = points->getReference(i);
        line.points[static_cast<std::size_t>(i)] = {static_cast<float>(number(p["x"], 0, 1)),
                                                     static_cast<float>(number(p["y"], 0, 1))};
    }
    const auto [a,b,c,d] = line.points;
    const auto sign = triangle(a,b,c);
    for (auto w : {sign, triangle(b,d,c), triangle(a,d,c), triangle(a,b,d)})
        if (std::abs(w) <= 0.00001 || w*sign <= 0)
            throw std::invalid_argument("Mark high then low strings on both wires without crossing.");
    line.mapped = true;
    line.firstFret = static_cast<int>(first);
    line.lastFret = static_cast<int>(last);
    line.timeSec = number(value.getProperty("timeSec", 0), 0, 300);
    const auto start = std::exp2(-first/12);
    const auto scale = 1 / (start - std::exp2(-last/12));
    auto extrapolate = [&](double left, double right, double ratio) {
        return left + (right-left)*(start-ratio)*scale;
    };
    line.x0 = extrapolate((a.x+b.x)/2, (c.x+d.x)/2, 1);
    line.y0 = extrapolate((a.y+b.y)/2, (c.y+d.y)/2, 1);
    line.x12 = extrapolate((a.x+b.x)/2, (c.x+d.x)/2, .5);
    line.y12 = extrapolate((a.y+b.y)/2, (c.y+d.y)/2, .5);
    return line;
}

inline juce::var neckData(const NeckLine& line)
{
    auto* data = new juce::DynamicObject;
    juce::var result(data);
    data->setProperty("x0", line.x0);
    data->setProperty("y0", line.y0);
    data->setProperty("x12", line.x12);
    data->setProperty("y12", line.y12);
    if (line.mapped) {
        data->setProperty("firstFret", line.firstFret);
        data->setProperty("lastFret", line.lastFret);
        data->setProperty("timeSec", line.timeSec);
        juce::Array<juce::var> points;
        for (auto p : line.points) {
            auto* point = new juce::DynamicObject;
            points.add(juce::var(point));
            point->setProperty("x", static_cast<double>(p.x));
            point->setProperty("y", static_cast<double>(p.y));
        }
        data->setProperty("points", std::move(points));
    }
    return result;
}

// Undo frame motion in pixels, then solve the inverse perspective transform
// in the same homogeneous coordinates as the calibration grid in performance.js.
inline core::FretContact projectTip(const NeckLine& line, HandPoint tip, double width, double height,
                                    const NeckMotion::Motion& m, int strings)
{
    if (!(tip.x >= 0 && tip.x <= 1 && tip.y >= 0 && tip.y <= 1)) return {};
    const double x = tip.x*width-m.tx, y = tip.y*height-m.ty;
    const double norm = m.a*m.a+m.b*m.b;
    const double px = (m.a*x+m.b*y)/norm, py = (m.a*y-m.b*x)/norm;
    double u, v;
    if (line.mapped) {
        const auto [a,b,c,d] = line.points;
        const HandPoint p{static_cast<float>(px/width), static_cast<float>(py/height)};
        const double along = triangle(a,b,p)/triangle(a,b,d);
        const double across = triangle(a,p,c)/triangle(a,d,c);
        const double scale = along + across + triangle(p,b,c)/triangle(b,d,c);
        if (!(scale > .1)) return {};
        u = along/scale;
        v = across/scale;
    } else {
        const double dx = (line.x12-line.x0)*width, dy = (line.y12-line.y0)*height;
        const double ax = px-line.x0*width, ay = py-line.y0*height;
        u = (ax*dx+ay*dy)/(dx*dx+dy*dy);
        v = .5 + (ax*dy-ay*dx)/(.2*(dx*dx+dy*dy));
    }
    if (!(v >= -.16 && v <= 1.16 && u >= -.5 && u <= 1.65)) return {};
    const double remaining = std::lerp(std::exp2(-line.firstFret/12.), std::exp2(-line.lastFret/12.), u);
    // The fingertip normally sits just behind the sounding wire.
    const double fret = -12*std::log2(remaining)+.38;
    if (!(fret >= .45 && fret <= 24.5)) return {};
    const bool onNeck = v >= 0 && v <= 1 && line.mapped;
    return {std::clamp(fret,1.,24.), onNeck ? .78 : .52, onNeck ? 1+v*(strings-1) : 0,
            onNeck ? .45 : 0};
}

inline juce::var handData(const core::FretHint& hint, const HandPose* pose = nullptr)
{
    auto* data = new juce::DynamicObject;
    juce::var result(data);
    data->setProperty("timeSec", hint.timeSec);
    data->setProperty("fret", hint.fret);
    data->setProperty("confidence", hint.confidence);
    juce::Array<juce::var> contacts;
    int finger = 0;
    for (auto c : hint.contacts) {
        ++finger;
        if (!c.confidence) continue;
        auto* contact = new juce::DynamicObject;
        contacts.add(juce::var(contact));
        contact->setProperty("finger", finger);
        contact->setProperty("fret", c.fret);
        contact->setProperty("confidence", c.confidence);
        contact->setProperty("stringNumber", c.stringNumber);
        contact->setProperty("stringConfidence", c.stringConfidence);
    }
    data->setProperty("contacts", std::move(contacts));
    if (pose) {
        juce::Array<juce::var> points;
        for (auto p : pose->points)
            for (auto value : {p.x,p.y})
                points.add(std::round(std::clamp(value,0.f,1.f)*10000.)/10000.);
        data->setProperty("points", std::move(points));
    }
    return result;
}
} // namespace choralim::app
