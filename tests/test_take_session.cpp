// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeSession.h"
#include "TakeTransport.h"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <numbers>
#include <thread>
#include <utility>
#include <vector>

namespace ca = choralim::app;
namespace cc = choralim::core;

namespace {
juce::var request(const char* action)
{
    juce::var value(new juce::DynamicObject());
    value.getDynamicObject()->setProperty("action", action);
    return value;
}

juce::var finishAnalysis(ca::TakeSession& session)
{
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < limit) {
        const auto event = session.tick();
        if (event.getProperty("phase", {}).toString() == "ready" ||
            event.getProperty("phase", {}).toString() == "error")
            return event;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Take analysis timed out");
}
}

TEST_CASE("Standalone capture transcribes with frozen tuning and exports audio separately from edits")
{
    constexpr int rate = 44100;
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
    auto send = [&](const char* action) { return session.command(request(action), snapshot, rate, true); };
    CHECK(session.command(request("record"), snapshot, 0, true)["phase"].toString() == "empty");
    snapshot.active = true;
    CHECK(send("record")["phase"].toString() == "empty");
    snapshot.active = false;
    CHECK(send("record")["phase"].toString() == "recording");
    CHECK(send("clear")["phase"].toString() == "recording");
    std::vector<float> waveform(rate);
    for (int i = rate / 5; i < rate; ++i) {
        const double t = static_cast<double>(i - rate / 5) / rate;
        for (int k = 1; k <= 8; ++k)
            waveform[static_cast<std::size_t>(i)] += static_cast<float>(
                0.25 * std::sin(2.0 * std::numbers::pi * 55.0 * k * t) * std::exp(-1.8 * t) / k);
    }
    transport.processCapture(waveform.data(), waveform.size(), rate);
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    CHECK(send("stop")["phase"].toString() == "transcribing");
    const auto ready = finishAnalysis(session);
    INFO(ready["error"].toString().toStdString());
    REQUIRE(ready["phase"].toString() == "ready");
    REQUIRE(ready["strings"].size() == 7);
    CHECK(ready["waveform"].size() == 1024);
    REQUIRE(ready["notes"].size() == 1);
    const auto& note = ready["notes"][0];
    CHECK(static_cast<int>(note["stringNumber"]) == 7);
    CHECK(static_cast<int>(note["fret"]) == 0);
    CHECK(send("record")["phase"].toString() == "ready");
    CHECK_FALSE(static_cast<bool>(session.command(request("play"), snapshot, rate, false)["playing"]));
    CHECK(static_cast<bool>(send("play")["playing"]));
    std::vector<float> out(rate / 2);
    transport.processPlayback(out.data(), nullptr, out.size(), rate);
    CHECK(out[rate / 3] == waveform[rate / 3]);
    session.tick();
    const auto moving = session.tick();
    CHECK(!moving.hasProperty("notes"));
    CHECK(static_cast<double>(moving["positionSec"]) == 0.5);
    send("pause");
    auto edit = request("edit");
    edit.getDynamicObject()->setProperty("id", note["id"]);
    edit.getDynamicObject()->setProperty("stringNumber", 7);
    edit.getDynamicObject()->setProperty("fret", 12);
    const auto changed = session.command(edit, snapshot, rate, true);
    CHECK(changed["ascii"].toString().contains("7|-12-"));
    CHECK(static_cast<bool>(changed["canUndo"]));
    CHECK(send("undo")["ascii"] == ready["ascii"]);
    CHECK(send("redo")["ascii"] == changed["ascii"]);

    const auto wav = session.snapshotForExport("wav");
    const auto midi = session.snapshotForExport("midi");
    const auto pdf = session.snapshotForExport("pdf");
    send("clear");
    CHECK(send("get")["notes"].size() == 0);
    CHECK_THROWS(session.snapshotForExport("wav"));
    CHECK_THROWS(session.snapshotForExport("pdf"));
    REQUIRE(pdf.score.has_value());
    REQUIRE(pdf.score->openMidi.size() == 7);
    CHECK(pdf.score->openMidi.back() == 33);
    REQUIRE(pdf.score->notes.size() == 1);
    REQUIRE(pdf.score->notes.front().position.has_value());
    CHECK(pdf.score->notes.front().position->fret == 12);
    juce::TemporaryFile printed(".pdf");
    REQUIRE(pdf.write(printed.getFile()).wasOk());
    juce::MemoryBlock document;
    REQUIRE(printed.getFile().loadFileAsData(document));
    REQUIRE(document.getSize() > 5);
    CHECK(std::memcmp(document.getData(), "%PDF-", 5) == 0);

    juce::TemporaryFile recorded(".wav");
    REQUIRE(wav.write(recorded.getFile()).wasOk());
    auto input = recorded.getFile().createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader(juce::WavAudioFormat{}.createReaderFor(input.release(), true));
    REQUIRE(reader != nullptr);
    CHECK(reader->sampleRate == rate);
    CHECK(reader->lengthInSamples == rate);
    CHECK(reader->usesFloatingPointData);
    juce::AudioBuffer<float> decoded(1, rate);
    REQUIRE(reader->read(&decoded, 0, rate, 0, true, false));
    CHECK(std::equal(waveform.begin(), waveform.end(), decoded.getReadPointer(0)));
    juce::TemporaryFile exported(".mid");
    REQUIRE(midi.write(exported.getFile()).wasOk());
    auto stream = exported.getFile().createInputStream();
    REQUIRE(stream != nullptr);
    juce::MidiFile file;
    REQUIRE(file.readFrom(*stream));
    REQUIRE(file.getNumTracks() == 8);
    file.convertTimestampTicksToSeconds();
    const auto* track = file.getTrack(7);
    REQUIRE(track->getNumEvents() >= 2);
    const auto& attack = track->getEventPointer(0)->message;
    CHECK(attack.isNoteOn());
    CHECK(attack.getNoteNumber() == 45);
    CHECK(attack.getChannel() == 7);
    CHECK(std::abs(attack.getTimeStamp() - static_cast<double>(note["onsetSec"])) < 0.001);
    CHECK(track->getEventPointer(1)->message.isNoteOff());
}

TEST_CASE("A single-string recording keeps the requested string through analysis and resets on discard")
{
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto record = request("record");
    record.getDynamicObject()->setProperty("singleString", 7);
    REQUIRE(session.command(record, snapshot, 48000, true)["phase"].toString() == "empty");
    CHECK_FALSE(transport.isRecording());
    record.getDynamicObject()->setProperty("singleString", 3);
    REQUIRE(static_cast<int>(session.command(record, snapshot, 48000, true)["singleString"]) == 3);
    std::vector<float> waveform(72000);
    for (int start : {9600, 38400}) {
        for (int i = 0; i < 24000; ++i) {
            const double t = i / 48000.0;
            for (int k = 1; k <= 8; ++k)
                waveform[static_cast<std::size_t>(start + i)] += static_cast<float>(
                    0.2 * std::sin(2.0 * std::numbers::pi * 415.305 * k * t) * std::exp(-3.0 * t) / k);
        }
    }
    transport.processCapture(waveform.data(), waveform.size(), 48000);
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
    session.command(request("stop"), snapshot, 48000, true);
    const auto ready = finishAnalysis(session);
    REQUIRE(ready["notes"].size() == 2);
    for (int i = 0; i < 2; ++i) {
        CHECK(static_cast<int>(ready["notes"][i]["stringNumber"]) == 3);
        CHECK(static_cast<int>(ready["notes"][i]["fret"]) == 13);
    }
    CHECK(static_cast<int>(ready["singleString"]) == 3);
    CHECK(static_cast<int>(session.command(request("clear"), snapshot, 48000, true)["singleString"]) == 0);
}

TEST_CASE("A bounded take stops and transcribes without a stop command")
{
    ca::TakeTransport transport(0.25);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    session.command(request("record"), snapshot, 48000, true);
    std::vector<float> silence(48000);
    transport.processCapture(silence.data(), silence.size(), 48000);
    REQUIRE_FALSE(transport.isRecording());
    CHECK(session.tick(false).isVoid());
    const auto ready = finishAnalysis(session);
    CHECK(ready["phase"].toString() == "ready");
    CHECK(ready["notes"].size() == 0);
    CHECK_THROWS(session.snapshotForExport("midi"));
    CHECK_FALSE(session.snapshotForExport("wav").audio.empty());
}

TEST_CASE("Per-string MIDI retains tuning offsets and releases a ringing note before a re-strike")
{
    cc::Tuning tuning;
    REQUIRE(tuning.setStringHz(1, 333.0));
    const auto guitar = cc::makeDefaultGuitarProfile(tuning);
    cc::TranscribedNote a, b;
    a.position = {1, 0, 0.9};
    a.note.onsetSec = 0.125;
    a.note.offsetSec = 1.5;
    a.note.velocity = 0.8;
    b = a;
    b.note.onsetSec = 0.75;
    b.position.fret = 2;
    const auto bytes = cc::TabDocument(6, {a, b}).midi(guitar);
    juce::MemoryInputStream input(bytes.data(), bytes.size(), false);
    juce::MidiFile file;
    REQUIRE(file.readFrom(input));
    file.convertTimestampTicksToSeconds();
    const auto* track = file.getTrack(1);
    std::vector<juce::MidiMessage> notes;
    std::vector<int> bends;
    for (int i = 0; i < track->getNumEvents(); ++i) {
        const auto& message = track->getEventPointer(i)->message;
        if (message.isPitchWheel())
            bends.push_back(message.getPitchWheelValue());
        if (message.isNoteOnOrOff())
            notes.push_back(message);
    }
    REQUIRE(bends.size() == 2);
    CHECK(bends.front() > 8192);
    CHECK(bends.back() == 8192);
    REQUIRE(notes.size() == 4);
    CHECK(notes[0].getNoteNumber() == 64);
    CHECK(notes[0].getVelocity() == 102);
    CHECK(notes[1].isNoteOff());
    CHECK(notes[1].getTimeStamp() == notes[2].getTimeStamp());
    CHECK(notes[2].getNoteNumber() == 66);
    CHECK(std::abs(notes[2].getTimeStamp() - 0.75) < 0.001);
    CHECK(std::abs(notes[3].getTimeStamp() - 1.5) < 0.001);
}
