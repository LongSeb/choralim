// SPDX-License-Identifier: GPL-3.0-or-later
#include "TabPluginRender.h"

#include <stdexcept>

#if CHORALIM_WITH_MONITOR
#include "../../host/worker/TabRenderIpc.h"

namespace choralim::app {
namespace {
using host::tab::Event;
using host::tab::Result;

// Use one MIDI channel per string for independent bends and unisons. An
// unassigned note gets a spare channel. A re-strike ends the old voice first.
std::vector<Event> schedule(std::span<const TabVoice> notes, double rate, std::uint32_t frames)
{
    struct Voice {
        const TabVoice* note;
        std::uint32_t start, end;
    };
    std::vector<Voice> voices;
    for (const auto& n : notes) {
        if (!std::isfinite(n.startSec) || !std::isfinite(n.endSec) || n.startSec < 0 ||
            n.endSec <= n.startSec || n.startSec * rate >= frames ||
            !(n.midiNote >= 0 && n.midiNote <= 127) || !std::isfinite(n.velocity) || n.velocity <= 0)
            continue;
        const auto start = static_cast<std::uint32_t>(std::ceil(n.startSec * rate));
        const auto end = static_cast<std::uint32_t>(std::min<double>(frames, std::ceil(n.endSec * rate)));
        if (end > start)
            voices.push_back({ &n, start, end });
    }
    std::stable_sort(voices.begin(), voices.end(), [](const Voice& a, const Voice& b) {
        return a.start < b.start;
    });

    std::array<std::vector<Voice>, 16> channels;
    for (const auto& v : voices) {
        const int s = v.note->stringNumber;
        std::size_t ch = s >= 1 && s <= 7 ? static_cast<std::size_t>(s - 1) : 7;
        while (ch >= 7 && ch < 15 && !channels[ch].empty() && channels[ch].back().end > v.start)
            ++ch;
        auto& channel = channels[ch];
        if (!channel.empty())
            channel.back().end = std::min(channel.back().end, v.start);
        channel.push_back(v);
    }

    std::vector<Event> events;
    for (std::size_t ch = 0; ch < channels.size(); ++ch) {
        const auto add = [&](std::uint32_t frame, int status, int key, int value) {
            if (events.size() >= host::tab::maxEvents)
                throw std::runtime_error("Too many MIDI events for tab playback.");
            events.push_back({frame, {static_cast<std::uint8_t>(status + static_cast<int>(ch)),
                                      static_cast<std::uint8_t>(key), static_cast<std::uint8_t>(value)}});
        };
        int lastWheel = 8192;
        for (const auto& v : channels[ch]) {
            if (v.start >= v.end) continue;
            const auto& n = *v.note;
            const auto key = static_cast<int>(std::round(n.midiNote));
            tab_guitar::Bend bend(n);
            // MIDI's default +/- two semitone range. Match the built-in
            // renderer's interpolation and skip redundant wheel updates.
            const auto step = static_cast<std::uint32_t>(rate * 0.004);
            for (auto at = v.start; at < v.end; at += step) {
                const double delta = n.midiNote - key + bend.semitones((at - v.start) / rate);
                const auto wheel = std::clamp(8192 + static_cast<int>(std::round(delta * 4096)), 0, 16383);
                if (lastWheel != wheel)
                    add(at, 0xe0, wheel & 127, wheel >> 7);
                lastWheel = wheel;
                if (at == v.start)
                    add(at, 0x90, key, std::max(1, static_cast<int>(std::round(std::min(1.0, n.velocity) * 127))));
                if (n.bendCents.empty() && n.bendSemitones == 0)
                    break;
            }
            add(v.end, 0x80, key, 0);
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        return a.frame < b.frame;
    });
    return events;
}

template <std::size_t N>
void copyPath(char (&dest)[N], const juce::String& path)
{
    if (path.isEmpty()) return;
    if (!juce::File::isAbsolutePath(path) || !path.endsWithIgnoreCase(".vst3") ||
        !juce::File(path).exists() || path.getNumBytesAsUTF8() >= N)
        throw std::runtime_error("Choose an installed VST3 plug-in for tab playback.");
    path.copyToUTF8(dest, N);
}

void runWorker(const juce::String& token, const host::tab::Header& request)
{
#if JUCE_WINDOWS
    constexpr auto name = "choralim-plugin-host.exe";
#else
    constexpr auto name = "choralim-plugin-host";
#endif
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile(name);
    juce::ChildProcess worker;
    if (!executable.existsAsFile() ||
        !worker.start(juce::StringArray{executable.getFullPathName(), "--render-tab", token}, 0))
        throw std::runtime_error("Could not start the tab playback host.");
    if (!worker.waitForProcessToFinish(60000)) {
        worker.kill();
        worker.waitForProcessToFinish(1500);
        throw std::runtime_error("The tab playback plug-in took too long to render.");
    }

    switch (request.result.load(std::memory_order_acquire)) {
        case Result::complete:
            if (worker.getExitCode() == 0) return;
            break;
        case Result::instrument: throw std::runtime_error("Could not open this VST3 as a MIDI instrument.");
        case Result::effect: throw std::runtime_error("Could not open this VST3 as an audio effect.");
        case Result::layout: throw std::runtime_error("This plug-in does not support mono or stereo tab playback.");
        case Result::latency: throw std::runtime_error("The plug-in reported unsupported playback latency.");
        case Result::processing: throw std::runtime_error("The plug-in failed while rendering the tab.");
        case Result::invalid: throw std::runtime_error("The tab playback host rejected the render request.");
        default: break;
    }
    throw std::runtime_error("The tab playback host stopped unexpectedly.");
}
} // namespace
} // namespace choralim::app
#endif

namespace choralim::app {
void renderTabPlugins(std::span<const TabVoice> notes, std::array<std::vector<float>, 2>& stereo,
                      double rate, double speed, const juce::String& instrumentPath,
                      const juce::String& effectPath)
{
    if (instrumentPath.isEmpty() && effectPath.isEmpty()) return;
#if CHORALIM_WITH_MONITOR
    const auto frames = stereo[0].size();
    if (!frames || frames > host::tab::maxFrames || frames != stereo[1].size() ||
        !(rate >= 8000 && rate <= 384000) || !(speed >= 0.5 && speed <= 1.5))
        throw std::runtime_error("Invalid tab playback format.");
    const auto events = instrumentPath.isEmpty() ? std::vector<Event>{}
                                                : schedule(notes, rate, static_cast<std::uint32_t>(frames));
    const auto size = host::tab::mappingSize(frames, events.size());
    const auto token = juce::Uuid().toString().substring(0, 24) + "_" + juce::String(static_cast<int>(size));
    host::tab::Mapping mapping;
    mapping.attach(token.toStdString(), true);
    auto& request = *mapping.header;
    copyPath(request.instrument, instrumentPath);
    copyPath(request.effect, effectPath);
    request.frames = static_cast<std::uint32_t>(frames);
    request.eventCount = static_cast<std::uint32_t>(events.size());
    // Timeline positions stay fixed. The transport consumes rate * speed
    // samples per audible second, including each effect's time constants.
    request.rate = rate * speed;
    std::copy(events.begin(), events.end(), mapping.events());
    auto* const left = mapping.left(events.size());
    if (instrumentPath.isEmpty()) {
        std::copy_n(stereo[0].data(), frames, left);
        std::copy_n(stereo[1].data(), frames, left + frames);
    }
    request.result.store(Result::ready, std::memory_order_release);
    runWorker(token, request);
    // Treat all plugin memory as untrusted. Check both channels before
    // publishing either, using only the studio's original bounds.
    if (!std::all_of(left, left + frames * 2, [](float x) { return std::isfinite(x); }))
        throw std::runtime_error("The plug-in returned invalid audio.");
    for (std::size_t ch = 0; ch < 2; ++ch)
        std::transform(left + ch * frames, left + (ch + 1) * frames, stereo[ch].begin(),
                       [](float x) { return std::clamp(x, -1.0f, 1.0f); });
#else
    juce::ignoreUnused(notes, stereo, rate, speed);
    throw std::runtime_error("This build does not include VST3 tab playback.");
#endif
}
} // namespace choralim::app
