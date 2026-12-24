// SPDX-License-Identifier: GPL-3.0-or-later
#include "PracticePlayback.h"
#include "PracticeSpeed.h"
#include "TabGuitar.h"
#include "TabPluginRender.h"
#include <choralim/core/calibration_session.hpp>
#include <chrono>
#include <stdexcept>

namespace choralim::app {
namespace {
std::vector<TabVoice> voicesFor(const core::TabDocument& tab, const core::GuitarProfile& profile)
{
    std::vector<TabVoice> voices;
    const auto tuning = 12.0 * std::log2(profile.instrument.referenceA4Hz / 440.0);
    for (const auto& note : tab.notes()) {
        if (!note.position || note.technique == "x") continue;
        const auto pos = *note.position;
        const auto* string = profile.findString(static_cast<std::uint8_t>(pos.stringNumber));
        if (!string) continue;
        auto& v = voices.emplace_back();
        v.startSec = note.onsetSec;
        v.endSec = note.offsetSec;
        v.midiNote = string->midiNote + pos.fret + tuning;
        v.stringNumber = pos.stringNumber;
        v.velocity = note.velocity > 0 ? std::min(note.velocity, 1.0) : .8;
        v.palmMuted = note.technique == "PM";
        if (note.technique != "b") continue;
        const bool measured = !note.inserted && pos.stringNumber == note.original.stringNumber &&
                              pos.fret == note.original.fret && note.bendSemitones > 0;
        v.bendSemitones = measured ? note.bendSemitones : 2;
        if (measured && note.bendTrace) {
            v.bendStepSec = core::BendTrace::stepSec;
            for (const auto& cents : note.bendTrace->cents)
                v.bendCents.push_back(cents ? static_cast<float>(*cents) : std::numeric_limits<float>::quiet_NaN());
        }
    }
    return voices;
}
} // namespace

void PracticePlayback::setMix()
{
    transport.setPlaybackMix(mode == "synthesized" ? 0.f : static_cast<float>(originalGain),
                             mode == "original" ? 0.f : static_cast<float>(synthGain), speed);
}

void PracticePlayback::configure(const juce::var& request)
{
    const auto number = [&](const char* name, double fallback, double low, double high) {
        const auto v = request.getProperty(name, fallback);
        const auto x = static_cast<double>(v);
        if (!(v.isDouble() || v.isInt() || v.isInt64()) || !(x >= low && x <= high))
            throw std::invalid_argument("Check playback levels, speed and loop points.");
        return x;
    };
    const auto next = request.getProperty("mode", mode).toString();
    if (next != "original" && next != "synthesized" && next != "both")
        throw std::invalid_argument("Choose Original, Synthesized or Both.");
    const double original = number("originalGain", originalGain, 0, 1);
    const double synth = number("synthGain", synthGain, 0, 1);
    const double rate = number("speed", speed, .5, 1.5);
    const double a = number("loopStart", loopStart, 0, transport.durationSeconds());
    const double b = number("loopEnd", loopEnd, 0, transport.durationSeconds());
    if (!transport.setPlaybackLoop(a, b))
        throw std::invalid_argument("Choose an end point after the start of the loop.");
    if (rate != speed || next != mode) {
        pause();
        discard = true;
    }
    if (rate != speed) {
        practiceReady = guitarReady = false;
        transport.setPracticePlayback({});
        transport.setTabPlayback({});
    }
    mode = next;
    originalGain = original;
    synthGain = synth;
    speed = rate;
    loopStart = a;
    loopEnd = b;
    error.clear();
    setMix();
}

void PracticePlayback::selectPlugin(bool isInstrument, const juce::File& file)
{
    if (file != juce::File{} && (!file.hasFileExtension("vst3") || !file.exists()))
        throw std::invalid_argument("Select an installed VST3 plug-in.");
    (isInstrument ? instrument : effect) = file;
    pause();
    invalidate(false);
}

void PracticePlayback::invalidate(bool timeline)
{
    discard = true;
    error.clear();
    guitarReady = false;
    if (mode != "original") pause();
    if (timeline) {
        practiceReady = false;
        loopStart = loopEnd = 0;
        transport.setPlaybackLoop(0, 0);
    }
}

void PracticePlayback::reset()
{
    invalidate(true);
    mode = "original";
    speed = 1;
    setMix();
}

void PracticePlayback::start()
{
    const double position = transport.positionSeconds();
    if (!transport.play(position >= transport.durationSeconds() ? 0.0 : position)) {
        const auto problem = transport.error();
        throw std::runtime_error(problem.empty() ? "Check the selected audio output." : problem);
    }
}

void PracticePlayback::pause()
{
    autoplay = false;
    transport.pause();
}

void PracticePlayback::play(const core::TabDocument* tab, const core::GuitarProfile& profile)
{
    error.clear();
    const bool guitar = mode != "original" && !guitarReady;
    const bool practice = mode != "synthesized" && speed != 1 && !practiceReady;
    if (!guitar && !practice) return start();
    if (pending.valid()) {
        if (discard) throw std::logic_error("The previous sound is still rendering. Try Play again shortly.");
        autoplay = true;
        return;
    }
    auto voices = guitar && tab ? voicesFor(*tab, profile) : std::vector<TabVoice>{};
    if (guitar && voices.empty() && mode == "synthesized")
        throw std::logic_error("Add a sounding note before playing the tab.");
    const auto frames = transport.sampleCount();
    const auto rate = transport.sampleRate();
    const auto maxFrames = (512u * 1024u * 1024u) / (2 * sizeof(float));
    if (frames > maxFrames / (mode == "both" && speed != 1 ? 2u : 1u))
        throw std::length_error("This take is too large for the requested playback layers. Trim it first.");
    auto original = practice ? transport.copyPlaybackStereo() : TakeTransport::Stereo{};
    pending = std::async(std::launch::async,
        [voices = std::move(voices), original = std::move(original), rate, frames, guitar,
         tempo = speed, inst = instrument.getFullPathName(), fx = effect.getFullPathName()]() mutable {
            Layers layers;
            if (!original[0].empty()) {
                compensatePlaybackSpeed(original, rate, tempo);
                layers.practice = std::move(original);
            }
            if (guitar) {
                if (inst.isEmpty()) layers.guitar = renderTabGuitar(voices, rate, frames, tempo);
                else for (auto& channel : layers.guitar) channel.resize(frames);
                if (inst.isNotEmpty() || fx.isNotEmpty())
                    renderTabPlugins(voices, layers.guitar, rate, tempo, inst, fx);
            }
            return layers;
        });
    discard = false;
    autoplay = true;
}

bool PracticePlayback::advance()
{
    if (!pending.valid() || pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    try {
        auto layers = pending.get();
        if (discard) return false;
        if (!layers.practice[0].empty()) {
            practiceReady = transport.setPracticePlayback(std::move(layers.practice));
            if (!practiceReady) throw std::runtime_error("Could not prepare the recording for practice.");
        }
        if (!layers.guitar[0].empty()) {
            guitarReady = transport.setTabPlayback(std::move(layers.guitar));
            if (!guitarReady) throw std::runtime_error("Could not prepare the guitar sound.");
        }
        if (autoplay) start();
    } catch (const std::exception& e) {
        if (discard) return false;
        error = juce::String::fromUTF8(e.what());
    }
    return true;
}

juce::var PracticePlayback::state() const
{
    juce::var value(new juce::DynamicObject());
    auto& obj = *value.getDynamicObject();
    obj.setProperty("mode", mode);
    obj.setProperty("originalGain", originalGain);
    obj.setProperty("synthGain", synthGain);
    obj.setProperty("speed", speed);
    obj.setProperty("loopStart", loopStart);
    obj.setProperty("loopEnd", loopEnd);
    obj.setProperty("instrument", instrument.getFileNameWithoutExtension());
    obj.setProperty("effect", effect.getFileNameWithoutExtension());
    obj.setProperty("rendering", rendering());
    return value;
}
} // namespace choralim::app
