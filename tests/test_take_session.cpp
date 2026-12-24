// SPDX-License-Identifier: GPL-3.0-or-later
#include "TakeSession.h"
#include "TakeTransport.h"

#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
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

TEST_CASE("Live recording shows completed dry peak bins without reading a partial block", "[capture]")
{
    ca::TakeTransport transport(1.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    constexpr int rate = 44100;
    const auto started = session.command(request("record"), snapshot, rate, true);
    REQUIRE(started["livePeaks"].isArray());
    CHECK(started["livePeaks"].size() == 0);
    std::vector<float> samples(rate / 10);
    samples[rate / 20 - 1] = -0.375f;
    samples.back() = 1.25f;
    transport.processCapture(samples.data(), samples.size() - 1, rate);
    const auto first = session.state(false);
    REQUIRE(first["livePeaks"].size() == 1);
    CHECK(static_cast<double>(first["livePeaks"][0]) == 0.375);
    CHECK(!session.state(false).hasProperty("livePeaks"));
    transport.processCapture(&samples.back(), 1, rate);
    const auto second = session.state(false);
    REQUIRE(second["livePeaks"].size() == 2);
    CHECK(static_cast<double>(second["livePeaks"][1]) == 1.0);
    CHECK(session.state()["livePeaks"].size() == 2);
    CHECK(transport.copySamples().empty());
    transport.stopRecording();
    CHECK(transport.copySamples() == samples);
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

TEST_CASE("Invalid separation requests leave the recorder and take list untouched")
{
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto record = request("record");
    record.getDynamicObject()->setProperty("part", "unknown");
    REQUIRE(session.command(record, snapshot, 48000, true)["phase"].toString() == "empty");
    record.getDynamicObject()->setProperty("part", "lead");
    record.getDynamicObject()->setProperty("singleString", 2);
    REQUIRE(session.command(record, snapshot, 48000, true)["phase"].toString() == "empty");
    CHECK_FALSE(transport.isRecording());
    CHECK_THROWS(session.importAudio({0.0f, 1.0f}, 48000, snapshot, 0, "bad", {}, "lead", {0.0f}));
    CHECK_FALSE(session.hasTake());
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

namespace {
juce::var timelineRequest(const char* action, std::initializer_list<std::pair<const char*, double>> fields)
{
    auto value = request(action);
    for (const auto& [name, number] : fields)
        value.getDynamicObject()->setProperty(name, number);
    return value;
}

std::vector<double> noteOnsets(const juce::var& state)
{
    std::vector<double> out;
    for (int i = 0; i < state["notes"].size(); ++i)
        out.push_back(static_cast<double>(state["notes"][i]["onsetSec"]));
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<float> decodeWav(const ca::TakeExport& wav)
{
    juce::TemporaryFile file(".wav");
    REQUIRE(wav.write(file.getFile()).wasOk());
    auto input = file.getFile().createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader(juce::WavAudioFormat{}.createReaderFor(input.release(), true));
    REQUIRE(reader != nullptr);
    const auto length = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> decoded(1, length);
    REQUIRE(reader->read(&decoded, 0, length, 0, true, false));
    return {decoded.getReadPointer(0), decoded.getReadPointer(0) + length};
}
}

TEST_CASE("Timeline edits keep audio, waveform, playhead, notes and exports in sync through undo and redo")
{
    constexpr int rate = 48000;
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto send = [&](const juce::var& r) { return session.command(r, snapshot, rate, true); };
    auto record = request("record");
    record.getDynamicObject()->setProperty("singleString", 3);
    REQUIRE(send(record)["phase"].toString() == "recording");
    std::vector<float> take(72000);
    for (int start : {9600, 38400}) {
        for (int i = 0; i < 24000; ++i) {
            const double t = i / 48000.0;
            for (int k = 1; k <= 8; ++k)
                take[static_cast<std::size_t>(start + i)] += static_cast<float>(
                    0.2 * std::sin(2.0 * std::numbers::pi * 415.305 * k * t) * std::exp(-3.0 * t) / k);
        }
    }
    transport.processCapture(take.data(), take.size(), rate);
    send(request("stop"));
    const auto ready = finishAnalysis(session);
    REQUIRE(ready["phase"].toString() == "ready");
    REQUIRE(ready["notes"].size() == 2);
    CHECK(ready["splits"].size() == 0);
    CHECK(static_cast<double>(ready["clipboardSeconds"]) == 0.0);
    CHECK_FALSE(static_cast<bool>(ready["canUndo"]));
    const auto original = noteOnsets(ready);
    REQUIRE(std::abs(original[0] - 0.2) < 0.03);
    REQUIRE(std::abs(original[1] - 0.8) < 0.03);

    // A split adds a boundary without touching audio or notes.
    auto state = send(timelineRequest("split", {{"seconds", 0.5}}));
    REQUIRE(state["splits"].size() == 1);
    CHECK(static_cast<double>(state["splits"][0]) == 0.5);
    CHECK(static_cast<double>(state["durationSec"]) == 1.5);
    CHECK(static_cast<bool>(state["canUndo"]));
    CHECK(static_cast<int>(state["revision"]) > static_cast<int>(ready["revision"]));
    CHECK(decodeWav(session.snapshotForExport("wav")) == take);

    // Edits are refused during playback and leave the take untouched.
    REQUIRE(static_cast<bool>(send(request("play"))["playing"]));
    state = send(timelineRequest("deleteRange", {{"startSec", 0.1}, {"endSec", 0.7}}));
    CHECK(state["error"].toString().contains("Pause"));
    CHECK(static_cast<double>(state["durationSec"]) == 1.5);
    CHECK(static_cast<bool>(state["playing"]));
    send(request("pause"));

    // Removing the whole take is never allowed.
    state = send(timelineRequest("deleteRange", {{"startSec", 0.0}, {"endSec", 1.5}}));
    CHECK(state["error"].toString().isNotEmpty());
    CHECK(static_cast<double>(state["durationSec"]) == 1.5);

    // Delete the first note: later audio and the second note move 0.6 s earlier together.
    send(timelineRequest("seek", {{"seconds", 1.0}}));
    state = send(timelineRequest("deleteRange", {{"startSec", 0.1}, {"endSec", 0.7}}));
    INFO(state["error"].toString().toStdString());
    REQUIRE(state["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(state["durationSec"]) - 0.9) < 1e-9);
    CHECK(std::abs(static_cast<double>(state["positionSec"]) - 0.4) < 1e-9);
    REQUIRE(state["notes"].size() == 1);
    CHECK(std::abs(noteOnsets(state)[0] - (original[1] - 0.6)) < 1e-9);
    REQUIRE(state["splits"].size() == 1);
    CHECK(std::abs(static_cast<double>(state["splits"][0]) - 0.1) < 1e-9);
    CHECK(state["waveform"].size() == 1024);
    CHECK(state["waveform"] != ready["waveform"]);

    const auto edited = decodeWav(session.snapshotForExport("wav"));
    REQUIRE(edited.size() == 43200);
    CHECK(std::equal(take.begin(), take.begin() + 4800, edited.begin()));        // before the join
    CHECK(std::equal(take.begin() + 33600 + 480, take.end(), edited.begin() + 4800 + 480)); // after the fade
    std::vector<float> played(edited.size());
    send(timelineRequest("seek", {{"seconds", 0.0}}));
    REQUIRE(static_cast<bool>(send(request("play"))["playing"]));
    transport.processPlayback(played.data(), nullptr, played.size(), rate);
    CHECK(played == edited);
    CHECK_FALSE(transport.isPlaying());

    const auto midiOf = [&] {
        const auto midi = session.snapshotForExport("midi");
        juce::MemoryInputStream input(midi.midi.data(), midi.midi.size(), false);
        juce::MidiFile file;
        REQUIRE(file.readFrom(input));
        file.convertTimestampTicksToSeconds();
        const auto* track = file.getTrack(3);
        REQUIRE(track->getNumEvents() >= 2);
        return track->getEventPointer(0)->message.getTimeStamp();
    };
    CHECK(std::abs(midiOf() - noteOnsets(state)[0]) < 0.001);
    const auto pdf = session.snapshotForExport("pdf");
    REQUIRE(pdf.score);
    REQUIRE(std::count_if(pdf.score->notes.begin(), pdf.score->notes.end(),
                          [](const auto& n) { return n.position.has_value(); }) == 1);

    // A tab correction after the timeline edit joins the same history.
    auto fix = request("edit");
    fix.getDynamicObject()->setProperty("id", state["notes"][0]["id"]);
    fix.getDynamicObject()->setProperty("stringNumber", 2);
    fix.getDynamicObject()->setProperty("fret", 18);
    const auto corrected = send(fix);
    REQUIRE(corrected["error"].toString().isEmpty());
    CHECK(corrected["ascii"].toString().contains("2|-18-"));

    state = send(request("undo"));
    CHECK(static_cast<double>(state["durationSec"]) == static_cast<double>(corrected["durationSec"]));
    CHECK_FALSE(state["ascii"].toString().contains("2|-18-"));
    state = send(request("undo"));
    CHECK(static_cast<double>(state["durationSec"]) == 1.5);
    CHECK(noteOnsets(state) == original);
    CHECK(state["waveform"] == ready["waveform"]);
    CHECK(decodeWav(session.snapshotForExport("wav")) == take); // bit-identical original
    state = send(request("undo"));
    CHECK(state["splits"].size() == 0);
    CHECK_FALSE(static_cast<bool>(state["canUndo"]));

    send(request("redo"));
    send(request("redo"));
    state = send(request("redo"));
    CHECK_FALSE(static_cast<bool>(state["canRedo"]));
    CHECK(state["ascii"] == corrected["ascii"]);
    CHECK(std::abs(static_cast<double>(state["durationSec"]) - 0.9) < 1e-9);
    CHECK(decodeWav(session.snapshotForExport("wav")) == edited);

    // Copy, paste and the two-second capture cap.
    state = send(timelineRequest("copy", {{"startSec", 0.0}, {"endSec", 0.9}}));
    CHECK(std::abs(static_cast<double>(state["clipboardSeconds"]) - 0.9) < 1e-9);
    state = send(timelineRequest("paste", {{"seconds", 0.9}}));
    REQUIRE(state["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(state["durationSec"]) - 1.8) < 1e-9);
    CHECK(state["notes"].size() == 2);
    CHECK(decodeWav(session.snapshotForExport("wav")).size() == 86400);
    state = send(timelineRequest("paste", {{"seconds", 0.0}}));
    CHECK(state["error"].toString().isNotEmpty());
    CHECK(std::abs(static_cast<double>(state["durationSec"]) - 1.8) < 1e-9);

    // Move the pasted copy to the front, then trim to it.
    state = send(timelineRequest("move", {{"startSec", 0.9}, {"endSec", 1.8}, {"seconds", 0.0}}));
    REQUIRE(state["error"].toString().isEmpty());
    CHECK(state["notes"].size() == 2);
    state = send(timelineRequest("trim", {{"startSec", 0.0}, {"endSec", 0.9}}));
    REQUIRE(state["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(state["durationSec"]) - 0.9) < 1e-9);
    REQUIRE(state["notes"].size() == 1);
    CHECK(decodeWav(session.snapshotForExport("wav")).size() == 43200);

    // Discarding the take releases the timeline; a new take starts unedited.
    send(request("clear"));
    CHECK_FALSE(transport.timelineEdited());
    state = send(request("get"));
    CHECK(state["splits"].size() == 0);
    CHECK_FALSE(static_cast<bool>(state["canUndo"]));
}

TEST_CASE("Blank takes accept new guitar notes, recompute voicings and export the edited score")
{
    constexpr int rate = 48000;
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto send = [&](const juce::var& r) { return session.command(r, snapshot, rate, true); };
    auto rhythm = request("rhythm");
    rhythm.getDynamicObject()->setProperty("bpm", 137);
    rhythm.getDynamicObject()->setProperty("enabled", true);
    rhythm.getDynamicObject()->setProperty("beatsPerBar", 3);
    CHECK(session.command(rhythm, snapshot, rate, false)["error"].toString().isNotEmpty());
    CHECK_FALSE(transport.metronomeEnabled());
    REQUIRE(send(request("record"))["phase"].toString() == "recording");
    CHECK(static_cast<bool>(send(rhythm)["metronome"]));
    std::vector<float> silence(rate);
    transport.processCapture(silence.data(), silence.size(), rate);
    send(request("stop"));
    const auto ready = finishAnalysis(session);
    REQUIRE(ready["phase"].toString() == "ready");
    REQUIRE(ready["notes"].size() == 0);

    auto add = request("insert");
    add.getDynamicObject()->setProperty("onsetSec", 0.25);
    add.getDynamicObject()->setProperty("offsetSec", 0.375);
    add.getDynamicObject()->setProperty("stringNumber", 2);
    add.getDynamicObject()->setProperty("fret", 5);
    const auto first = send(add);
    REQUIRE(first["notes"].size() == 1);
    REQUIRE(first["insertedId"] == first["notes"][0]["id"]);
    CHECK(static_cast<bool>(first["notes"][0]["inserted"]));
    const auto checkOptions = [&](const juce::var& row, int midi, int count) {
        const auto alternatives = row["alternatives"];
        REQUIRE(alternatives.size() == count);
        for (int i = 0; i < count; ++i) {
            const auto number = static_cast<int>(alternatives[i]["stringNumber"]);
            const auto fret = static_cast<int>(alternatives[i]["fret"]);
            CHECK(number != 2);
            REQUIRE(number >= 1);
            REQUIRE(number <= 6);
            CHECK(fret + snapshot.profile.findString(static_cast<std::uint8_t>(number))->midiNote == midi);
        }
    };
    checkOptions(first["notes"][0], 64, 5);
    auto change = request("edit");
    change.getDynamicObject()->setProperty("id", first["insertedId"]);
    change.getDynamicObject()->setProperty("stringNumber", 2);
    change.getDynamicObject()->setProperty("fret", 8);
    const auto edited = send(change);
    checkOptions(edited["notes"][0], 67, 4);
    checkOptions(send(request("undo"))["notes"][0], 64, 5);
    checkOptions(send(request("redo"))["notes"][0], 67, 4);

    auto mark = request("technique");
    mark.getDynamicObject()->setProperty("id", first["insertedId"]);
    mark.getDynamicObject()->setProperty("technique", "h");
    const auto annotated = send(mark);
    CHECK(annotated["ascii"].toString().contains("8h"));
    CHECK(annotated["ascii"].toString().contains("137 BPM | 3/4"));
    mark.getDynamicObject()->setProperty("technique", "invalid");
    CHECK(send(mark)["error"].toString().isNotEmpty());
    CHECK(send(request("undo"))["notes"][0]["technique"].toString().isEmpty());
    CHECK(send(request("redo"))["notes"][0]["technique"].toString() == "h");
    const auto pdf = session.snapshotForExport("pdf");
    REQUIRE(pdf.score);
    CHECK(pdf.score->bpm == 137);
    CHECK(pdf.score->beatsPerBar == 3);
    REQUIRE(pdf.score->notes.size() == 1);
    CHECK(pdf.score->notes.front().technique == "h");

    add.getDynamicObject()->setProperty("stringNumber", 1);
    const auto chord = send(add);
    REQUIRE(chord["notes"].size() == 2);
    const auto row = chord["notes"][0]["id"] == first["insertedId"] ? chord["notes"][0] : chord["notes"][1];
    checkOptions(row, 67, 3);
    for (int i = 0; i < 3; ++i)
        CHECK(static_cast<int>(row["alternatives"][i]["stringNumber"]) != 1);
    CHECK(transport.copySamples() == silence);
}

TEST_CASE("A saved project reopens offline with the edited audio, voicings, timing and marks")
{
    constexpr int rate = 48000;
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
    auto send = [&](const juce::var& r) { return session.command(r, snapshot, rate, true); };
    auto record = request("record");
    record.getDynamicObject()->setProperty("singleString", 3);
    REQUIRE(send(record)["phase"].toString() == "recording");
    REQUIRE(session.projectDirty());
    REQUIRE_THROWS(session.snapshotForProject());
    std::vector<float> take(rate);
    // Attack on the G string, fret 13. No calibration file or hardware needed.
    for (int i = 0; i < rate / 2; ++i) {
        const double t = i / static_cast<double>(rate);
        for (int k = 1; k <= 8; ++k)
            take[static_cast<std::size_t>(i + 9600)] += static_cast<float>(
                0.2 * std::sin(2.0 * std::numbers::pi * 415.305 * k * t) * std::exp(-3.0 * t) / k);
    }
    transport.processCapture(take.data(), take.size(), rate);
    send(request("stop"));
    const auto original = finishAnalysis(session);
    REQUIRE(original["phase"].toString() == "ready");
    REQUIRE(original["notes"].size() == 1);
    REQUIRE(send(timelineRequest("trim", {{"startSec", 0.1}, {"endSec", 0.95}}))["error"].toString().isEmpty());
    auto mark = [&](const char* value) {
        auto r = request("technique");
        r.getDynamicObject()->setProperty("id", original["notes"][0]["id"]);
        r.getDynamicObject()->setProperty("technique", value);
        return send(r);
    };
    REQUIRE(mark("~")["error"].toString().isEmpty());
    auto add = request("insert");
    add.getDynamicObject()->setProperty("onsetSec", 0.7);
    add.getDynamicObject()->setProperty("offsetSec", 0.8);
    add.getDynamicObject()->setProperty("stringNumber", 2);
    add.getDynamicObject()->setProperty("fret", 8);
    REQUIRE(send(add)["notes"].size() == 2);
    auto rhythm = request("rhythm");
    rhythm.getDynamicObject()->setProperty("bpm", 137);
    rhythm.getDynamicObject()->setProperty("beatsPerBar", 3);
    rhythm.getDynamicObject()->setProperty("enabled", true);
    const auto before = send(rhythm);
    const auto midi = session.snapshotForExport("midi").midi;
    const auto samples = transport.copySamples();

    juce::TemporaryFile file(".choralim");
    const auto saved = session.snapshotForProject().write(file.getFile());
    INFO(saved.getErrorMessage().toStdString());
    REQUIRE(saved.wasOk());
    session.markProjectSaved("Demo.choralim");
    CHECK_FALSE(session.projectDirty());
    session.openProject(ca::TakeProject::read(file.getFile()), "Other.choralim");
    CHECK(session.state()["takes"].size() == 2);
    CHECK(session.state()["projectName"].toString() == "Other.choralim");
    auto select = request("selectTake");
    select.getDynamicObject()->setProperty("takeId", before["takeId"]);
    CHECK(send(select)["projectName"].toString() == "Demo.choralim");
    CHECK(transport.copySamples() == samples);
    CHECK(mark("b")["error"].toString().isEmpty());
    CHECK(session.projectDirty());

    ca::TakeTransport offline(2.0);
    offline.onDeviceStopped();
    ca::TakeSession reopened(offline);
    auto invalid = ca::TakeProject::read(file.getFile());
    invalid.notes.front().position->fret = 25;
    REQUIRE_THROWS(reopened.openProject(std::move(invalid), "Invalid.choralim"));
    CHECK_FALSE(reopened.hasTake());
    CHECK(offline.copySamples().empty());
    reopened.openProject(ca::TakeProject::read(file.getFile()), "Demo.choralim");
    const auto after = reopened.state();
    CHECK(after["phase"].toString() == "ready");
    CHECK(after["projectName"].toString() == "Demo.choralim");
    CHECK_FALSE(reopened.projectDirty());
    CHECK_FALSE(static_cast<bool>(after["metronome"]));
    CHECK_FALSE(static_cast<bool>(after["playing"]));
    CHECK_FALSE(static_cast<bool>(after["canUndo"]));
    CHECK(after["ascii"] == before["ascii"]);
    CHECK(after["bpm"] == before["bpm"]);
    CHECK(after["beatsPerBar"] == before["beatsPerBar"]);
    CHECK(after["singleString"] == before["singleString"]);
    CHECK(offline.copySamples() == samples);
    CHECK(reopened.snapshotForExport("midi").midi == midi);
    REQUIRE(after["notes"].size() == 2);
    CHECK(after["notes"][0]["technique"].toString() == "~");
    CHECK(static_cast<bool>(after["notes"][1]["inserted"]));
    CHECK(after["notes"][1]["alternatives"].size() == before["notes"][1]["alternatives"].size());
    auto erase = request("delete");
    erase.getDynamicObject()->setProperty("id", after["notes"][1]["id"]);
    const auto removed = reopened.command(erase, {}, 0, false);
    REQUIRE(removed["notes"].size() == 1);
    CHECK(reopened.projectDirty());
    CHECK(reopened.command(request("undo"), {}, 0, false)["ascii"] == before["ascii"]);
}

TEST_CASE("Alternate takes keep audio, positions, tuning, tempo and edit history independent", "[take][session]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
    };
    auto make = [](int rate, bool seven) {
        ca::TakeProject take;
        take.sampleRate = rate;
        take.profile = cc::makeDefaultGuitarProfile(seven ? cc::Tuning::fromPreset("drop-a-7") : cc::Tuning{});
        take.samples.assign(static_cast<std::size_t>(rate * 2), seven ? -0.1f : 0.3f);
        return take;
    };
    session.openProject(make(48000, true), "Verse.choralim");
    REQUIRE(send(R"({"action":"insert","onsetSec":0.3,"offsetSec":0.5,"stringNumber":7,"fret":2})")["notes"].size() == 1);
    send(R"({"action":"rhythm","beatsPerBar":3,"bpm":96,"enabled":false})");
    send(R"({"action":"trim","startSec":0.2,"endSec":1.5})");
    const auto edited = transport.copySamples();
    REQUIRE(edited.size() == 62400);
    auto seek = send(R"({"action":"seek","seconds":0.6})");
    CHECK_FALSE(seek.hasProperty("notes"));
    CHECK_FALSE(seek.hasProperty("waveform"));
    REQUIRE(static_cast<bool>(send(R"({"action":"play"})")["playing"]));
    auto broken = make(44100, false);
    broken.samples[9] = std::numeric_limits<float>::quiet_NaN();
    REQUIRE_THROWS(session.openProject(std::move(broken), "Bad.choralim"));
    CHECK(transport.isPlaying());
    CHECK(transport.copySamples() == edited);
    CHECK(session.state()["takes"].size() == 1);
    CHECK(session.projectDirty());
    session.openProject(make(44100, false), "Second.choralim");
    REQUIRE_FALSE(transport.isPlaying());
    CHECK(session.hasUnsavedTakes());
    CHECK_FALSE(session.projectDirty());
    CHECK(session.state()["takes"].size() == 2);
    send(R"({"action":"clear"})");
    send(R"({"action":"selectTake","takeId":1})");
    CHECK(session.projectDirty());
    CHECK(transport.copySamples() == edited);
    CHECK(transport.positionSample() == 28800);
    REQUIRE(static_cast<bool>(send(R"({"action":"play"})")["playing"]));
    const auto blank = send(R"({"action":"selectTake","takeId":0})");
    CHECK_FALSE(transport.isPlaying());
    CHECK(transport.sampleCount() == 0);
    CHECK(blank["takes"].size() == 1);
    CHECK(blank["phase"].toString() == "empty");
    CHECK(session.hasUnsavedTakes());
    CHECK_FALSE(session.projectDirty());
    CHECK(transport.bpm() == 96);

    session.openProject(make(44100, false), "Chorus.choralim");
    const auto chorus = transport.copySamples();
    CHECK_FALSE(session.projectDirty());
    CHECK(session.hasUnsavedTakes());
    CHECK_FALSE(static_cast<bool>(session.state()["canUndo"]));
    CHECK(send(R"({"action":"selectTake","takeId":1234})")["error"].toString().isNotEmpty());
    CHECK(transport.copySamples() == chorus);
    for (int i = 0; i < 3; ++i) {
        const auto verse = send(R"({"action":"selectTake","takeId":1})");
        CHECK(verse["notes"].size() == 1);
        CHECK(verse["strings"].size() == 7);
        CHECK(verse["projectName"].toString() == "Verse.choralim");
        CHECK(static_cast<bool>(verse["canUndo"]));
        CHECK(transport.copySamples() == edited);
        CHECK(transport.positionSample() == 28800);
        CHECK(transport.bpm() == 96);
        CHECK(transport.beatsPerBar() == 3);
        CHECK(session.projectDirty());
        CHECK(send(R"({"action":"clear","expectedTakeId":3})")["error"].toString().isNotEmpty());
        CHECK(session.hasTake());
        const auto next = send(R"({"action":"selectTake","takeId":3})");
        CHECK(next["strings"].size() == 6);
        CHECK(next["notes"].size() == 0);
        CHECK(transport.copySamples() == chorus);
        CHECK(transport.sampleRate() == 44100);
        CHECK(transport.bpm() == 120);
        CHECK_FALSE(session.projectDirty());
    }
    send(R"({"action":"clear"})");
    CHECK(session.hasUnsavedTakes());
    send(R"({"action":"selectTake","takeId":1})");
    send(R"({"action":"undo"})");
    CHECK(transport.copySamples() == make(48000, true).samples);
    session.markProjectSaved("Verse 2.choralim");
    CHECK_FALSE(session.hasUnsavedTakes());
    send(R"({"action":"redo"})");
    CHECK(transport.copySamples() == edited);
    CHECK(session.hasUnsavedTakes());
}

TEST_CASE("Save all reopens edited takes in picker order at their own playheads", "[take][session]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    auto send = [&](const char* json) {
        auto response = session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
        REQUIRE(response["error"].toString().isEmpty());
        return response;
    };
    ca::TakeProject take;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning::fromPreset("drop-a-7"));
    take.sampleRate = 48000;
    take.samples.assign(96000, 0.125f);
    session.openProject(take, "First.choralim");
    REQUIRE_FALSE(session.canSaveAll());
    REQUIRE_THROWS(session.snapshotForSet());
    send(R"({"action":"insert","onsetSec":0.4,"offsetSec":0.5,"stringNumber":7,"fret":2})");
    send(R"({"action":"trim","startSec":0.2,"endSec":1.5})");
    send(R"({"action":"section","bar":1,"name":"Intro"})");
    send(R"({"action":"rhythm","beatsPerBar":3,"bpm":105,"enabled":false})");
    send(R"({"action":"seek","seconds":0.6})");
    const auto rendered = transport.copySamples();
    REQUIRE(rendered.size() == 62400);

    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.sampleRate = 44100;
    take.samples.assign(44100, -0.25f);
    session.openProject(take, "Middle.choralim");
    send(R"({"action":"insert","onsetSec":0.2,"offsetSec":0.4,"stringNumber":2,"fret":8})");
    send(R"({"action":"seek","seconds":0.75})");
    send(R"({"action":"section","bar":1,"name":"Chorus"})");
    session.openProject(take, {});
    REQUIRE(session.snapshotForSet().activeIndex == 2);
    send(R"({"action":"selectTake","takeId":2})");
    REQUIRE(static_cast<bool>(session.state()["canSaveAll"]));
    auto set = session.snapshotForSet();
    REQUIRE(set.takes.size() == 3);
    REQUIRE(set.activeIndex == 1);
    REQUIRE(set.takes[0].project.samples == rendered);
    CHECK(set.takes[2].name.isEmpty());
    CHECK(session.hasUnsavedTakes());
    CHECK(transport.positionSample() == 33075);
    juce::TemporaryFile file(".choralimset");
    auto saved = set.write(file.getFile());
    INFO(saved.getErrorMessage().toStdString());
    REQUIRE(saved.wasOk());
    session.markSetSaved();
    CHECK_FALSE(session.hasUnsavedTakes());
    CHECK(static_cast<bool>(session.state()["canUndo"]));
    CHECK(send(R"({"action":"undo"})")["notes"].size() == 0);
    CHECK(session.hasUnsavedTakes());

    ca::TakeTransport offline;
    ca::TakeSession reopened(offline);
    reopened.openSet(ca::TakeSet::read(file.getFile()));
    const auto state = reopened.state();
    REQUIRE(state["takes"].size() == 3);
    CHECK(state["projectName"].toString() == "Middle.choralim");
    REQUIRE(state["notes"].size() == 1);
    CHECK(static_cast<int>(state["notes"][0]["fret"]) == 8);
    CHECK(state["sections"][0]["name"].toString() == "Chorus");
    CHECK_FALSE(static_cast<bool>(state["canUndo"]));
    CHECK_FALSE(reopened.hasUnsavedTakes());
    CHECK(offline.copySamples() == take.samples);
    CHECK(offline.positionSample() == 33075);
    CHECK_FALSE(offline.isPlaying());
    auto select = request("selectTake");
    select.getDynamicObject()->setProperty("takeId", 1);
    auto first = reopened.command(select, calibration, 0, false);
    CHECK(first["projectName"].toString() == "First.choralim");
    REQUIRE(first["notes"].size() == 1);
    CHECK(static_cast<int>(first["notes"][0]["stringNumber"]) == 7);
    CHECK(first["sections"][0]["name"].toString() == "Intro");
    CHECK(offline.bpm() == 105);
    CHECK(offline.beatsPerBar() == 3);
    CHECK(offline.positionSample() == 28800);
    CHECK(offline.copySamples() == rendered);
    CHECK(reopened.snapshotForSet().activeIndex == 0);
}

TEST_CASE("Opening a set is atomic even when its final take fails to load", "[take][session]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    ca::TakeProject take;
    take.sampleRate = 48000;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.samples.assign(48000, 0.1f);
    session.openProject(take, "Original.choralim");
    cc::CalibrationSnapshot calibration;
    session.command(juce::JSON::parse(R"({"action":"section","bar":1,"name":"Keep me"})"), calibration, 48000, true);
    REQUIRE(session.projectDirty());
    REQUIRE(transport.play(0.25));
    ca::TakeSet set;
    set.takes.push_back({take, "New", 0.125});
    set.takes.push_back({take, "Last", 0.5});
    set.activeIndex = 2;
    REQUIRE_THROWS(session.openSet(set));
    set.activeIndex = 1;
    set.takes.back().project.samples.back() = std::numeric_limits<float>::quiet_NaN();
    REQUIRE_THROWS(session.openSet(set));
    CHECK(transport.isPlaying());
    CHECK(session.state()["takes"].size() == 1);
    CHECK(session.projectDirty());
    CHECK(transport.positionSample() == 12000);
    set.takes.back().project = take;
    session.openSet(set);
    CHECK_FALSE(transport.isPlaying());
    CHECK(session.state()["takes"].size() == 3);
    CHECK(static_cast<int>(session.state()["takeId"]) == 3);
    CHECK(session.hasUnsavedTakes());
    CHECK_FALSE(session.projectDirty());
    CHECK(session.snapshotForSet().takes.front().project.sections.at(1) == "Keep me");
    session.openSet(set);
    REQUIRE_THROWS(session.openSet(set));
    CHECK(session.state()["takes"].size() == 5);
    CHECK(session.hasUnsavedTakes());
}

TEST_CASE("Three-minute scores retain the last bar and enforce the session take limit", "[take][session]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
    };
    ca::TakeProject take;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.sampleRate = 8000;
    take.samples.assign(180 * 8000, 0.0f);
    take.samples.back() = 0.75f;
    session.openProject(take, "Long song");
    CHECK(session.state()["waveform"].size() == 7200);
    CHECK(send(R"({"action":"section","bar":91,"name":"Past end"})")["error"].toString().isNotEmpty());
    CHECK(send(R"({"action":"section","bar":90,"name":"Outro"})")["sections"].size() == 1);
    auto renamed = send(R"({"action":"section","bar":90,"name":"End"})");
    CHECK(renamed["sections"][0]["name"].toString() == "End");
    CHECK(session.projectDirty());
    send(R"({"action":"trim","startSec":0,"endSec":42})");
    CHECK(session.snapshotForProject().sections.at(90) == "End");
    send(R"({"action":"undo"})");
    const auto result = send(R"({"action":"insert","onsetSec":179.5,"offsetSec":180,"stringNumber":2,"fret":13})");
    REQUIRE(result["notes"].size() == 1);
    const auto saved = session.snapshotForProject();
    CHECK(saved.samples == take.samples);
    CHECK(saved.notes.front().offsetSec == 180.0);
    for (int n = 1; n < 6; ++n) {
        REQUIRE(send(R"({"action":"selectTake","takeId":0})")["phase"].toString() == "empty");
        session.openProject(take, "Another take");
    }
    CHECK_FALSE(static_cast<bool>(session.state()["canAddTake"]));
    CHECK_FALSE(session.canOpenProject());
    REQUIRE_THROWS(session.openProject(take, "Seventh.choralim"));
    CHECK(send(R"({"action":"selectTake","takeId":0})")["error"].toString().isNotEmpty());
    REQUIRE(send(R"({"action":"selectTake","takeId":1})")["takes"].size() == 6);
    CHECK(session.snapshotForProject().samples == saved.samples);
    CHECK(session.state()["notes"].size() == 1);
    CHECK(session.snapshotForProject().sections.at(90) == "End");
    CHECK(send(R"({"action":"section","bar":90,"name":""})")["sections"].size() == 0);
}

TEST_CASE("Duration commands update note length, dirty state, undo/redo and survive save and restore", "[take][session]")
{
    ca::TakeTransport transport(4.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
    };

    ca::TakeProject take;
    take.sampleRate = 48000.0;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.samples.assign(96000u, 0.1f); // 2.0 s
    cc::TabNote n1;
    n1.id = 1;
    n1.chord = 1;
    n1.onsetSec = 0.2;
    n1.offsetSec = 0.4;
    n1.velocity = 0.8;
    n1.original = {2, 5, 0.92};
    n1.position = cc::TabPosition{2, 5};
    cc::TabNote n2;
    n2.id = 2;
    n2.chord = 2;
    n2.onsetSec = 1.0;
    n2.offsetSec = 1.2;
    n2.velocity = 0.75;
    n2.original = {3, 7, 0.9};
    n2.position = cc::TabPosition{3, 7};
    take.notes = {n1, n2};

    session.openProject(take, "Riff.choralim");
    REQUIRE_FALSE(session.projectDirty());
    REQUIRE_FALSE(static_cast<bool>(session.state()["canUndo"]));

    // Invalid duration commands and empty undo/redo leave a clean project clean.
    for (const char* bad : {
             R"({"action":"duration","id":1})",
             R"({"action":"duration","id":1,"durationSec":"quarter"})",
             R"({"action":"duration","id":1,"durationSec":0})",
             R"({"action":"duration","id":1,"durationSec":-0.25})",
             R"({"action":"duration","id":99,"durationSec":0.5})",
             R"({"action":"duration","id":-1,"durationSec":0.5})",
         }) {
        const auto rejected = send(bad);
        CHECK(rejected["error"].toString().isNotEmpty());
        CHECK_FALSE(session.projectDirty());
        CHECK(std::abs(static_cast<double>(rejected["notes"][0]["offsetSec"]) - 0.4) < 1e-9);
    }
    CHECK(send(R"({"action":"undo"})")["error"].toString().isEmpty());
    CHECK_FALSE(session.projectDirty());
    CHECK(send(R"({"action":"redo"})")["error"].toString().isEmpty());
    CHECK_FALSE(session.projectDirty());

    const int revBefore = static_cast<int>(session.state()["revision"]);
    const auto stretched = send(R"({"action":"duration","id":1,"durationSec":0.75})");
    INFO(stretched["error"].toString().toStdString());
    REQUIRE(stretched["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(stretched["notes"][0]["offsetSec"]) - 0.95) < 1e-9);
    CHECK(session.projectDirty());
    CHECK(static_cast<bool>(stretched["projectDirty"]));
    CHECK(static_cast<bool>(stretched["canUndo"]));
    CHECK(static_cast<int>(stretched["revision"]) > revBefore);

    session.markProjectSaved("Riff.choralim");
    CHECK_FALSE(session.projectDirty());

    // Setting the same duration again is a no-op and keeps the saved take clean.
    const auto unchanged = send(R"({"action":"duration","id":1,"durationSec":0.75})");
    CHECK(unchanged["error"].toString().isEmpty());
    CHECK_FALSE(session.projectDirty());

    // Undo and redo step through duration edits and mark the session dirty again.
    const auto undone = send(R"({"action":"undo"})");
    CHECK(undone["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(undone["notes"][0]["offsetSec"]) - 0.4) < 1e-9);
    CHECK(session.projectDirty());
    CHECK(static_cast<bool>(undone["canRedo"]));

    const auto redone = send(R"({"action":"redo"})");
    CHECK(redone["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(redone["notes"][0]["offsetSec"]) - 0.95) < 1e-9);
    CHECK(session.projectDirty());

    // Single-project save and restore preserves the edited duration cleanly.
    juce::TemporaryFile projectFile(".choralim");
    REQUIRE(session.snapshotForProject().write(projectFile.getFile()).wasOk());
    ca::TakeTransport reopenedTransport(4.0);
    ca::TakeSession reopened(reopenedTransport);
    reopened.openProject(ca::TakeProject::read(projectFile.getFile()), "Riff.choralim");
    const auto restoredState = reopened.state();
    REQUIRE(restoredState["notes"].size() == 2);
    CHECK(std::abs(static_cast<double>(restoredState["notes"][0]["offsetSec"]) - 0.95) < 1e-9);
    CHECK_FALSE(reopened.projectDirty());
    CHECK_FALSE(static_cast<bool>(restoredState["canUndo"]));

    // Multi-take set save and restore preserves duration and technique edits per take.
    session.openProject(take, "Alt.choralim");
    REQUIRE(send(R"({"action":"duration","id":2,"durationSec":0.125})")["error"].toString().isEmpty());
    REQUIRE(send(R"({"action":"technique","id":2,"technique":"h"})")["error"].toString().isEmpty());
    juce::TemporaryFile setFile(".choralimset");
    REQUIRE(session.snapshotForSet().write(setFile.getFile()).wasOk());
    session.markSetSaved();
    CHECK_FALSE(session.hasUnsavedTakes());

    ca::TakeTransport setTransport(4.0);
    ca::TakeSession reopenedSet(setTransport);
    reopenedSet.openSet(ca::TakeSet::read(setFile.getFile()));
    const auto activeSetState = reopenedSet.state();
    REQUIRE(activeSetState["notes"].size() == 2);
    CHECK(std::abs(static_cast<double>(activeSetState["notes"][1]["offsetSec"]) - 1.125) < 1e-9);
    CHECK(activeSetState["notes"][1]["technique"].toString() == "h");
    auto pickFirst = request("selectTake");
    pickFirst.getDynamicObject()->setProperty("takeId", 1);
    const auto firstTakeState = reopenedSet.command(pickFirst, calibration, 0, false);
    REQUIRE(firstTakeState["notes"].size() == 2);
    CHECK(std::abs(static_cast<double>(firstTakeState["notes"][0]["offsetSec"]) - 0.95) < 1e-9);
}

TEST_CASE("Dead notes ('x') suppress pitched alternatives and low-confidence warnings while retaining underlying fret", "[take][session]")
{
    ca::TakeTransport transport(4.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
    };

    ca::TakeProject take;
    take.sampleRate = 48000.0;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.samples.assign(96000u, 0.1f); // 2.0 s

    // Low-confidence transcribed note on string 2 fret 5 (E4), sharing a chord with string 1 fret 5 (A4).
    cc::TabNote mutedCandidate;
    mutedCandidate.id = 1;
    mutedCandidate.chord = 1;
    mutedCandidate.onsetSec = 0.25;
    mutedCandidate.offsetSec = 0.50;
    mutedCandidate.velocity = 0.7;
    mutedCandidate.original = {2, 5, 0.42};
    mutedCandidate.alternatives = {{3, 9, 0.35}, {4, 14, 0.23}};
    mutedCandidate.position = cc::TabPosition{2, 5};

    cc::TabNote chordPartner;
    chordPartner.id = 2;
    chordPartner.chord = 1;
    chordPartner.onsetSec = 0.25;
    chordPartner.offsetSec = 0.50;
    chordPartner.velocity = 0.85;
    chordPartner.original = {1, 5, 0.95};
    chordPartner.position = cc::TabPosition{1, 5};

    take.notes = {mutedCandidate, chordPartner};
    session.openProject(take, "Mute.choralim");

    const auto initial = session.state();
    REQUIRE(initial["notes"].size() == 2);
    const auto initialNote = initial["notes"][0];
    CHECK(static_cast<int>(initialNote["fret"]) == 5);
    CHECK(initialNote["technique"].toString().isEmpty());
    CHECK_FALSE(static_cast<bool>(initialNote["edited"]));
    CHECK(static_cast<double>(initialNote["confidence"]) == 0.42);
    const int initialAltCount = initialNote["alternatives"].size();
    REQUIRE(initialAltCount > 0);

    // Mark as dead note ('x'): retain fret 5, drop pitched alternatives, suppress low-confidence warning.
    const auto dead = send(R"({"action":"technique","id":1,"technique":"x"})");
    INFO(dead["error"].toString().toStdString());
    REQUIRE(dead["error"].toString().isEmpty());
    CHECK(session.projectDirty());
    CHECK(static_cast<bool>(dead["canUndo"]));
    const auto deadNote = dead["notes"][0];
    CHECK(deadNote["technique"].toString() == "x");
    CHECK(static_cast<int>(deadNote["fret"]) == 5);
    CHECK(static_cast<bool>(deadNote["edited"]));
    CHECK(static_cast<double>(deadNote["confidence"]) >= 0.85);
    CHECK(deadNote["alternatives"].size() == 0);

    // Chord partner still treats string 2 as occupied by the dead note.
    const auto partnerAlts = dead["notes"][1]["alternatives"];
    for (int i = 0; i < partnerAlts.size(); ++i)
        CHECK(static_cast<int>(partnerAlts[i]["stringNumber"]) != 2);

    // Undo restores the pitched note, original confidence, and ranked alternatives.
    const auto undone = send(R"({"action":"undo"})");
    REQUIRE(undone["error"].toString().isEmpty());
    CHECK(undone["notes"][0]["technique"].toString().isEmpty());
    CHECK(static_cast<int>(undone["notes"][0]["fret"]) == 5);
    CHECK_FALSE(static_cast<bool>(undone["notes"][0]["edited"]));
    CHECK(static_cast<double>(undone["notes"][0]["confidence"]) == 0.42);
    CHECK(undone["notes"][0]["alternatives"].size() == initialAltCount);

    // Redo reapplies dead note state, then adjust its duration too.
    const auto redone = send(R"({"action":"redo"})");
    REQUIRE(redone["error"].toString().isEmpty());
    CHECK(redone["notes"][0]["technique"].toString() == "x");
    CHECK(redone["notes"][0]["alternatives"].size() == 0);
    CHECK(static_cast<double>(redone["notes"][0]["confidence"]) >= 0.85);

    const auto timed = send(R"({"action":"duration","id":1,"durationSec":0.35})");
    REQUIRE(timed["error"].toString().isEmpty());
    CHECK(std::abs(static_cast<double>(timed["notes"][0]["offsetSec"]) - 0.60) < 1e-9);
    CHECK(timed["notes"][0]["technique"].toString() == "x");
    CHECK(static_cast<int>(timed["notes"][0]["fret"]) == 5);
    CHECK(timed["notes"][0]["alternatives"].size() == 0);

    // Inserted note marked 'x' also suppresses alternatives and low-confidence warnings and reverts cleanly.
    const auto inserted = send(R"({"action":"insert","onsetSec":1.0,"offsetSec":1.2,"stringNumber":3,"fret":9})");
    REQUIRE(inserted["error"].toString().isEmpty());
    const int insertedId = static_cast<int>(inserted["insertedId"]);
    auto markInserted = request("technique");
    markInserted.getDynamicObject()->setProperty("id", insertedId);
    markInserted.getDynamicObject()->setProperty("technique", "x");
    const auto insertedDead = session.command(markInserted, calibration, 48000, true);
    REQUIRE(insertedDead["error"].toString().isEmpty());
    const auto insRow = insertedDead["notes"][2];
    CHECK(insRow["technique"].toString() == "x");
    CHECK(static_cast<int>(insRow["fret"]) == 9);
    CHECK(insRow["alternatives"].size() == 0);
    CHECK(static_cast<double>(insRow["confidence"]) >= 0.85);

    // Save and restore through both .choralim and .choralimset, then revert 'x' back to pitched.
    juce::TemporaryFile projectFile(".choralim");
    REQUIRE(session.snapshotForProject().write(projectFile.getFile()).wasOk());
    session.markProjectSaved("Mute.choralim");
    CHECK_FALSE(session.projectDirty());

    // No-op re-setting 'x' keeps the saved project clean.
    CHECK(send(R"({"action":"technique","id":1,"technique":"x"})")["error"].toString().isEmpty());
    CHECK_FALSE(session.projectDirty());

    // Save a take set containing this dead-note take and a second take.
    session.openProject(take, "Clean.choralim");
    juce::TemporaryFile setFile(".choralimset");
    REQUIRE(session.snapshotForSet().write(setFile.getFile()).wasOk());

    auto verifyReopenedAndRevert = [&](ca::TakeSession& reopened) {
        const auto after = reopened.state();
        REQUIRE(after["notes"].size() == 3);
        const auto restoredDead = after["notes"][0];
        CHECK(restoredDead["technique"].toString() == "x");
        CHECK(static_cast<int>(restoredDead["fret"]) == 5);
        CHECK(std::abs(static_cast<double>(restoredDead["offsetSec"]) - 0.60) < 1e-9);
        CHECK(restoredDead["alternatives"].size() == 0);
        CHECK(static_cast<double>(restoredDead["confidence"]) >= 0.85);
        CHECK(static_cast<bool>(restoredDead["edited"]));
        CHECK_FALSE(reopened.projectDirty());

        // Reverting 'x' -> '' after restore recovers original fret, confidence, and pitched alternatives.
        const auto reverted = reopened.command(
            juce::JSON::parse(R"({"action":"technique","id":1,"technique":""})"), calibration, 0, false);
        REQUIRE(reverted["error"].toString().isEmpty());
        CHECK(reopened.projectDirty());
        CHECK(static_cast<bool>(reverted["canUndo"]));
        const auto pitched = reverted["notes"][0];
        CHECK(pitched["technique"].toString().isEmpty());
        CHECK(static_cast<int>(pitched["fret"]) == 5);
        CHECK(std::abs(static_cast<double>(pitched["offsetSec"]) - 0.60) < 1e-9);
        CHECK(static_cast<double>(pitched["confidence"]) == 0.42);
        CHECK(pitched["alternatives"].size() == initialAltCount);

        // Undoing the revert restores dead-note suppression again.
        const auto backToDead = reopened.command(request("undo"), calibration, 0, false);
        CHECK(backToDead["notes"][0]["technique"].toString() == "x");
        CHECK(static_cast<int>(backToDead["notes"][0]["fret"]) == 5);
        CHECK(backToDead["notes"][0]["alternatives"].size() == 0);
        CHECK(static_cast<double>(backToDead["notes"][0]["confidence"]) >= 0.85);
    };

    {
        ca::TakeTransport offline(4.0);
        ca::TakeSession reopened(offline);
        reopened.openProject(ca::TakeProject::read(projectFile.getFile()), "Mute.choralim");
        verifyReopenedAndRevert(reopened);
    }
    {
        ca::TakeTransport offline(4.0);
        ca::TakeSession reopened(offline);
        reopened.openSet(ca::TakeSet::read(setFile.getFile()));
        auto pick = request("selectTake");
        pick.getDynamicObject()->setProperty("takeId", 1);
        REQUIRE(reopened.command(pick, calibration, 0, false)["error"].toString().isEmpty());
        verifyReopenedAndRevert(reopened);
    }
}

TEST_CASE("Imported performances retain their video clock through trims, undo and take changes", "[capture][video]")
{
    struct Video final : ca::TakeSession::Video {
        bool analyzed = false;
        std::vector<cc::FretHint> analyzeHand() override
        {
            analyzed = true;
            return {{0.15, 6, 0.9}};
        }
    };
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot snapshot;
    snapshot.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    auto clip = std::make_shared<Video>();
    auto send = [&](const juce::var& req) { return session.command(req, snapshot, 0, false); };
    auto audio = std::vector<float>(48000);
    REQUIRE_THROWS(session.importAudio({}, 48000, snapshot, 0, "Bad"));
    REQUIRE_THROWS(session.importAudio(audio, 48000, snapshot, 7, "Bad"));
    REQUIRE_FALSE(session.hasTake());
    session.importAudio(audio, 48000, snapshot, 0, "Performance", clip);
    CHECK(session.hasUnsavedTakes());
    REQUIRE_THROWS(session.importAudio(audio, 48000, snapshot, 0, "Replacement"));
    REQUIRE(finishAnalysis(session)["phase"].toString() == "ready");
    CHECK(clip->analyzed);
    CHECK(session.video() == clip);
    auto trim = request("trim");
    trim.getDynamicObject()->setProperty("startSec", 0.25);
    trim.getDynamicObject()->setProperty("endSec", 0.75);
    REQUIRE(send(trim)["error"].toString().isEmpty());
    auto seek = request("seek");
    seek.getDynamicObject()->setProperty("seconds", 0.125);
    CHECK(static_cast<double>(send(seek)["sourceSec"]) == 0.375);
    REQUIRE(send(request("undo"))["error"].toString().isEmpty());
    CHECK(static_cast<double>(send(seek)["sourceSec"]) == 0.125);
    const auto id = session.activeId();
    auto select = request("selectTake");
    select.getDynamicObject()->setProperty("takeId", 0);
    REQUIRE(send(select)["phase"].toString() == "empty");
    CHECK_FALSE(session.video());
    select.getDynamicObject()->setProperty("takeId", id);
    REQUIRE(static_cast<bool>(send(select)["hasVideo"]));
    CHECK(session.video() == clip);
    send(request("clear"));
    CHECK_FALSE(session.video());
    CHECK(clip.use_count() == 1);
}

TEST_CASE("Video labels follow the inferred position through edits and undo", "[take][session]")
{
    ca::TakeTransport transport(2.0);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    ca::TakeProject take;
    take.sampleRate = 48000.0;
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    take.samples.assign(48000u, 0.0f);
    cc::TabNote note;
    note.id = note.chord = 1;
    note.onsetSec = 0.1;
    note.offsetSec = 0.7;
    note.original = {1, 15, .92};
    note.position = cc::TabPosition{1, 15};
    note.technique = "b";
    note.finger = 3;
    note.bendSemitones = 2;
    take.notes.push_back(note);
    session.openProject(take, "Bend.choralim");
    const auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), calibration, 48000, true);
    };
    REQUIRE(static_cast<int>(session.state()["notes"][0]["finger"]) == 3);
    const auto moved = send(R"({"action":"edit","id":1,"stringNumber":2,"fret":20})");
    CHECK_FALSE(moved["notes"][0].hasProperty("finger"));
    CHECK_FALSE(moved["notes"][0].hasProperty("bendSemitones"));
    const auto original = send(R"({"action":"undo"})");
    CHECK(static_cast<int>(original["notes"][0]["finger"]) == 3);
    CHECK(static_cast<double>(original["notes"][0]["bendSemitones"]) == 2);
    const auto plain = send(R"({"action":"technique","id":1,"technique":""})");
    CHECK_FALSE(plain["notes"][0].hasProperty("bendSemitones"));
    const auto muted = send(R"({"action":"technique","id":1,"technique":"x"})");
    CHECK_FALSE(muted["notes"][0].hasProperty("finger"));
}

TEST_CASE("Practice playback keeps the original project clock across modes and edits", "[take][practice]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    transport.setDeviceSampleRate(48000);
    ca::TakeProject take;
    take.sampleRate = 44100;
    take.samples.assign(44100, .25f);
    take.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    session.openProject(take, "Practice");
    const auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(juce::String(json)), {}, 48000, true);
    };
    const auto wait = [&] {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (session.rendering() && std::chrono::steady_clock::now() < limit) {
            session.tick(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE_FALSE(session.rendering());
        REQUIRE(session.state()["error"].toString().isEmpty());
    };
    CHECK(session.state()["playback"]["mode"].toString() == "original");
    CHECK(send(R"({"action":"playback","mode":"invalid"})")["error"].toString().isNotEmpty());
    CHECK(send(R"({"action":"playback","speed":2})")["error"].toString().isNotEmpty());
    CHECK(send(R"({"action":"playback","synthGain":-1})")["error"].toString().isNotEmpty());
    CHECK(send(R"({"action":"playback","loopStart":0.9,"loopEnd":0.2})")["error"].toString().isNotEmpty());
    REQUIRE(send(R"({"action":"playback","mode":"synthesized"})")["error"].toString().isEmpty());
    CHECK(send(R"({"action":"play"})")["error"].toString().isNotEmpty());
    REQUIRE(send(R"({"action":"insert","onsetSec":0,"offsetSec":0.4,"stringNumber":1,"fret":0})")["notes"].size() == 1);
    const auto play = send(R"({"action":"play"})");
    REQUIRE(static_cast<bool>(play["playback"]["rendering"]));
    wait();
    REQUIRE(transport.isPlaying());
    std::vector<float> left(4800), right(4800);
    const auto read = [&] {
        std::fill(left.begin(), left.end(), 0.f);
        std::fill(right.begin(), right.end(), 0.f);
        transport.processPlayback(left.data(), right.data(), left.size(), 48000);
    };
    read();
    REQUIRE(std::ranges::any_of(left, [](float v) { return std::abs(v) > .001f; }));
    CHECK(std::abs(transport.positionSeconds() - .1) < .0001);
    auto edit = request("edit");
    auto& fields = *edit.getDynamicObject();
    fields.setProperty("id", session.state()["notes"][0]["id"]);
    fields.setProperty("stringNumber", 1);
    fields.setProperty("fret", 3);
    send(R"({"action":"pause"})");
    REQUIRE(session.command(edit, {}, 48000, true)["error"].toString().isEmpty());
    REQUIRE(static_cast<bool>(send(R"({"action":"play"})")["playback"]["rendering"]));
    wait();
    send(R"({"action":"pause"})");
    REQUIRE(send(R"({"action":"playback","mode":"both","originalGain":0.4,"synthGain":0,"speed":0.75,"loopStart":0.1,"loopEnd":0.2})")["error"].toString().isEmpty());
    send(R"({"action":"play"})");
    wait();
    read();
    CHECK(std::abs(left[2400] - .1f) < .001f);
    read();
    CHECK(std::abs(transport.positionSeconds() - .15) < .0001);
    send(R"({"action":"pause"})");
    const auto saved = session.snapshotForProject();
    CHECK(saved.samples == take.samples);
    CHECK(saved.sampleRate == take.sampleRate);
    REQUIRE(send(R"({"action":"playback","mode":"original","speed":1,"loopStart":0,"loopEnd":0,"originalGain":1})")["error"].toString().isEmpty());
    REQUIRE(static_cast<bool>(send(R"({"action":"play"})")["playing"]));
    read();
    CHECK(left[2400] == .25f);
    CHECK_FALSE(session.rendering());
}

TEST_CASE("A 171-event project keeps every timestamp after playback on a different device clock", "[take][practice]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    ca::TakeProject input;
    input.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    input.sampleRate = 44100;
    input.samples.resize(44100 * 10);
    for (int i = 0; i < 171; ++i) {
        auto& marker = input.notes.emplace_back();
        marker.id = i + 1;
        marker.position = cc::TabPosition{1, 0};
        marker.original = {1, 0, 1.0};
        marker.technique = "x";
        marker.onsetSec = (i * 2441.0 + 1) / input.sampleRate;
        marker.offsetSec = marker.onsetSec + .04;
    }
    juce::TemporaryFile temp(".choralim");
    REQUIRE(input.write(temp.getFile()).wasOk());
    transport.setDeviceSampleRate(48000);
    session.openProject(ca::TakeProject::read(temp.getFile()), "Timing");
    REQUIRE(static_cast<bool>(session.command(request("play"), {}, 48000, true)["playing"]));
    std::array<float, 480> buffer{};
    for (int i = 0; i < 1000; ++i)
        transport.processPlayback(buffer.data(), nullptr, buffer.size(), 48000);
    CHECK_FALSE(transport.isPlaying());
    CHECK_FALSE(session.projectDirty());
    const auto saved = session.snapshotForProject();
    CHECK(saved.sampleRate == 44100);
    REQUIRE(saved.notes.size() == input.notes.size());
    for (std::size_t i = 0; i < saved.notes.size(); ++i) {
        CHECK(saved.notes[i].id == input.notes[i].id);
        CHECK(saved.notes[i].onsetSec == input.notes[i].onsetSec);
        CHECK(saved.notes[i].offsetSec == input.notes[i].offsetSec);
    }
}

TEST_CASE("Session retries a failed camera analysis without losing captured samples", "[take-edge]")
{
    struct Camera final : ca::TakeSession::Video {
        int attempts = 0;
        std::vector<cc::FretHint> analyzeHand() override
        {
            if (++attempts == 1) throw std::runtime_error("Frame unavailable");
            return {};
        }
    };
    auto camera = std::make_shared<Camera>();
    ca::TakeTransport transport(1);
    ca::TakeSession session(transport);
    cc::CalibrationSnapshot calibration;
    calibration.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    const auto send = [&](const char* action) {
        return session.command(request(action), calibration, 48000, true);
    };
    REQUIRE_THROWS_AS(session.attachCamera(camera), std::logic_error);
    CHECK(send("play")["error"].toString().isNotEmpty());
    transport.onDeviceStopped();
    CHECK(send("record")["error"].toString().isNotEmpty());
    transport.onDeviceAboutToStart(48000);
    REQUIRE(send("record")["phase"].toString() == "recording");
    CHECK(send("stop")["phase"].toString() == "error");
    CHECK(send("retry")["phase"].toString() == "error");
    REQUIRE(send("clear")["phase"].toString() == "empty");
    REQUIRE(send("record")["phase"].toString() == "recording");
    session.attachCamera(camera);
    REQUIRE_THROWS_AS(session.attachCamera(camera), std::logic_error);
    const std::vector<float> silence(4800);
    transport.processCapture(silence.data(), silence.size(), 48000);
    send("stop");
    REQUIRE(finishAnalysis(session)["error"].toString() == "Frame unavailable");
    CHECK(send("undo")["error"].toString().contains("Retry"));
    CHECK(session.command(timelineRequest("selectTake", {{"takeId", 0}}), calibration, 48000, true)
          ["error"].toString().isNotEmpty());
    send("retry");
    REQUIRE(finishAnalysis(session)["phase"].toString() == "ready");
    CHECK(session.video() == camera);
    CHECK(camera->attempts == 2);
    CHECK(transport.copySamples() == silence);
    calibration.active = true;
    CHECK(send("play")["error"].toString().contains("calibration"));
    CHECK_FALSE(session.playing());
}

TEST_CASE("A rejected clip edit restores both undo and redo stacks", "[take-edge]")
{
    ca::TakeTransport transport;
    ca::TakeSession session(transport);
    ca::TakeProject project;
    project.sampleRate = 8000;
    project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    project.samples.resize(8000);
    session.openProject(project, "Editing");
    const auto send = [&](const char* action) {
        return session.command(timelineRequest(action, {{"startSec", .25}, {"endSec", .5}}), {}, 8000, true);
    };
    // Park the audio to model the transport being unavailable at commit.
    // Restore it before the next valid operation, without replacing the tab.
    ca::TakeTransport::StoredTake audio;
    const auto refuse = [&](const char* action) {
        REQUIRE(transport.exchangeStoppedTake(audio));
        const auto response = send(action);
        REQUIRE(transport.exchangeStoppedTake(audio));
        CHECK(response["error"].toString().contains("edit"));
    };
    refuse("cut");
    CHECK_FALSE(static_cast<bool>(session.state()["canUndo"]));
    CHECK_FALSE(static_cast<bool>(session.state()["canRedo"]));
    CHECK_FALSE(session.projectDirty());
    REQUIRE(send("cut")["error"].toString().isEmpty());
    REQUIRE(transport.sampleCount() == 6000);
    refuse("undo");
    CHECK(static_cast<bool>(session.state()["canUndo"]));
    CHECK_FALSE(static_cast<bool>(session.state()["canRedo"]));
    REQUIRE(send("undo")["error"].toString().isEmpty());
    REQUIRE(transport.sampleCount() == 8000);
    refuse("redo");
    CHECK(static_cast<bool>(session.state()["canRedo"]));
    CHECK_FALSE(static_cast<bool>(session.state()["canUndo"]));
    REQUIRE(send("redo")["error"].toString().isEmpty());
    CHECK(transport.sampleCount() == 6000);
}

TEST_CASE("Invalid project metadata cannot displace an active take or dirty its bookmarks", "[take-edge]")
{
    ca::TakeTransport transport(60);
    ca::TakeSession session(transport);
    ca::TakeProject project;
    project.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    project.sampleRate = 8000;
    project.samples.resize(480000);
    project.bpm = 300;
    project.beatsPerBar = 3;
    for (int i = 1; i <= 64; ++i)
        project.sections.emplace(i, "Marker");
    session.openProject(project, "Keep");
    ca::TakeSet set;
    set.takes.push_back({project, "Invalid", 61});
    REQUIRE_THROWS_AS(session.openSet(set), std::invalid_argument);
    project.singleString = 7;
    REQUIRE_THROWS_AS(session.openProject(project, "Invalid"), std::invalid_argument);
    project.singleString = 0;
    project.samples.clear();
    REQUIRE_THROWS_AS(session.openProject(project, "Invalid"), std::invalid_argument);
    const auto send = [&](const char* json) {
        return session.command(juce::JSON::parse(json), {}, 8000, true);
    };
    CHECK(send(R"({"action":"selectTake","takeId":1})")["error"].toString().isEmpty());
    CHECK(send(R"({"action":"section","bar":1,"name":"Marker"})")["error"].toString().isEmpty());
    CHECK(send(R"({"action":"section","bar":65,"name":""})")["error"].toString().isEmpty());
    for (auto json : {R"({"action":"section","bar":65,"name":"Overflow"})",
                      R"({"action":"section","bar":0,"name":false})",
                      R"({"action":"rhythm","bpm":301,"enabled":true,"beatsPerBar":4})",
                      R"({"action":"technique","id":1,"technique":12})",
                      R"({"action":"unknown"})"})
        CHECK(send(json)["error"].toString().isNotEmpty());
    CHECK_FALSE(session.projectDirty());
    CHECK(session.state()["sections"].size() == 64);
    CHECK(session.state()["projectName"].toString() == "Keep");
}

TEST_CASE("Practice rendering handles a disappearing instrument and stale play requests", "[take-edge]")
{
    ca::TakeTransport transport;
    ca::PracticePlayback practice(transport);
    const auto profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    REQUIRE_THROWS_AS(practice.play(nullptr, profile), std::runtime_error);
    REQUIRE(transport.loadTake(std::vector<float>(4800), 48000));
    cc::TabNote note;
    note.id = 1;
    note.offsetSec = .09;
    note.original = {2, 8, 1.};
    note.position = cc::TabPosition{2, 8};
    note.technique = "b";
    note.bendSemitones = 1;
    auto trace = std::make_shared<cc::BendTrace>();
    trace->cents = {0, 5, std::nullopt, 50, 90};
    note.bendTrace = trace;
    const auto tab = cc::TabDocument::restore(6, {note}, 48000, 4800);
    juce::TemporaryFile missing(".vst3");
    REQUIRE_THROWS_AS(practice.selectPlugin(true, missing.getFile()), std::invalid_argument);
    REQUIRE(missing.getFile().create().wasOk());
    practice.selectPlugin(true, missing.getFile());
    REQUIRE(missing.getFile().deleteFile());
    practice.configure(juce::JSON::parse(R"({"mode":"synthesized"})"));
    practice.play(&tab, profile);
    practice.pause();
    practice.play(&tab, profile);
    REQUIRE(practice.rendering());
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (practice.rendering() && std::chrono::steady_clock::now() < until) {
        practice.advance();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(practice.rendering());
    CHECK(practice.error.isNotEmpty());
    CHECK_FALSE(transport.isPlaying());
    practice.play(&tab, profile);
    practice.invalidate(false);
    REQUIRE_THROWS_AS(practice.play(&tab, profile), std::logic_error);
    CHECK_FALSE(practice.rendering());
    CHECK(practice.error.isEmpty());
}

#ifdef CHORALIM_ENABLE_ONNX
TEST_CASE("Mono and stereo lead isolation leave the original take available when weights are missing",
          "[take-edge]")
{
    auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
#if JUCE_MAC
    folder = folder.getSiblingFile("Resources");
#endif
    const bool installed = folder.getChildFile("guitar.onnx").existsAsFile();
    cc::CalibrationSnapshot tuning;
    tuning.profile = cc::makeDefaultGuitarProfile(cc::Tuning{});
    for (bool stereo : {false, true}) {
        CAPTURE(stereo);
        ca::TakeTransport transport(1);
        ca::TakeSession session(transport);
        const std::vector<float> silence(4410);
        std::vector<float> side(stereo ? silence.size() : 0u);
        session.importAudio(silence, 44100, tuning, 0, "Silence", {}, "lead", std::move(side));
        const auto finished = finishAnalysis(session);
        if (installed) {
            CHECK(finished["phase"].toString() == "ready");
            CHECK(finished["notes"].size() == 0);
        } else {
            CHECK(finished["phase"].toString() == "error");
            CHECK(finished["error"].toString().contains("model file not found"));
        }
        CHECK(transport.sampleRate() == 44100);
        CHECK(session.snapshotForExport("wav").audio == silence);
    }
}
#endif
