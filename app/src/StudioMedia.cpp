// SPDX-License-Identifier: GPL-3.0-or-later
#include "StudioMedia.h"
#include "AudioImport.h"
#include "HandGeometry.h"
#include "ReviewSampling.h"
#include "HandAnnotations.h"
#if JUCE_MAC
#include "StudioCamera.h"
#include "OpenAIHandReview.h"
#endif
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace choralim::app {
namespace {
constexpr juce::int64 maxVideoBytes = 256 * 1024 * 1024;
constexpr int chunkBytes = 768 * 1024;
using namespace std::chrono_literals;
using Object = juce::DynamicObject;
using Hints = std::vector<core::FretHint>;

juce::var reply(const juce::String& error = {}, bool cancelled = false)
{
    juce::var value(new Object());
    auto& data = *value.getDynamicObject();
    data.setProperty("ok", error.isEmpty() && !cancelled);
    data.setProperty("cancelled", cancelled);
    data.setProperty("error", error);
    return value;
}

bool movie(const juce::File& file)
{
    return file.hasFileExtension("mov;mp4;m4v");
}

void describe(const juce::File& file, Object& data)
{
    const auto size = file.getSize();
    if (size <= 0 || !file.existsAsFile())
        throw std::runtime_error("The selected file is missing or empty.");
    if (movie(file) && size > maxVideoBytes)
        throw std::runtime_error("Trim the video to 256 MiB or less before importing.");
    data.setProperty("name", file.getFileName());
    data.setProperty("bytes", size);
    data.setProperty("video", movie(file));
    data.setProperty("mime", file.hasFileExtension("mov") ? "video/quicktime" : "video/mp4");
}

// The take worker waits for AVFoundation to close the movie before opening
// it. Failure to obtain video must never prevent a dry transcription.
struct Clip final : TakeSession::Video {
    explicit Clip(juce::File source, std::optional<NeckLine> calibration, bool captured = false)
        : file(std::move(source)), line(calibration), camera(captured)
    {
        if (!camera) finalized.set_value();
    }
    ~Clip() override { if (camera) file.deleteFile(); }

    const juce::File file;
    const std::optional<NeckLine> line;
    const bool camera;
    std::atomic<bool> cancel{false};
    std::promise<void> finalized;
    std::shared_future<void> closed = finalized.get_future().share();
    double offset = 0;
    juce::String warning;
    int strings = 6;
    bool sendFrames = false;
    Hints annotations;
    std::vector<double> attacks;
    TrackingResult tracked;

    void prepareReview(std::span<const float> samples) override
    {
        if (sendFrames) attacks = reviewTimes(samples, core::kAnalysisRate);
    }

    Hints analyzeHand() override
    {
        if (closed.wait_for(15s) != std::future_status::ready || cancel.load() || (!line && !sendFrames && annotations.empty()))
            return {};
#if JUCE_MAC
        try {
            tracked = analyzeHands(file, line, cancel, strings, std::exchange(sendFrames, false), annotations, attacks);
            for (auto& hint : tracked.hints) hint.timeSec += offset;
            for (auto& frame : tracked.frames) frame.hint.timeSec += offset;
            if (tracked.hints.empty() && warning.isEmpty())
                warning = "No clear fretting hand. Used audio alone.";
        } catch (const std::exception&) {
            warning = "Couldn’t read the fretting hand. Used audio alone.";
        }
#endif
        return tracked.hints;
    }
};

juce::var chunk(const juce::File& file, const juce::var& request)
{
    const auto start = request.getProperty("offset", {});
    const auto offset = static_cast<juce::int64>(start);
    const auto size = file.getSize();
    if (!movie(file) || size > maxVideoBytes || (!start.isInt() && !start.isInt64()) ||
        offset < 0 || offset >= size)
        throw std::invalid_argument("Invalid video range.");
    juce::FileInputStream stream(file);
    const auto count = static_cast<int>(std::min<juce::int64>(chunkBytes, size - offset));
    juce::MemoryBlock bytes(static_cast<std::size_t>(count));
    if (!stream.openedOk() || !stream.setPosition(offset) || stream.read(bytes.getData(), count) != count)
        throw std::runtime_error("Couldn’t read the selected movie.");
    auto response = reply();
    response.getDynamicObject()->setProperty("data", juce::Base64::toBase64(bytes.getData(), bytes.getSize()));
    return response;
}
} // namespace

struct StudioMedia::Impl {
    explicit Impl(TakeSession& session) : take(session) {}
    TakeSession& take;
    juce::File selected;
    Completion pending;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::String part;
    std::future<DecodedAudio> decode;
    std::future<juce::Result> save;
    core::CalibrationSnapshot tuning;
    int stringNumber = 0;
    double rate = 0;
    std::shared_ptr<Clip> incoming;
#if JUCE_MAC
    std::shared_ptr<Clip> recording;
    StudioCamera camera;
    bool stopping = false;
#endif

    ~Impl()
    {
        chooser.reset();
        if (auto clip = std::dynamic_pointer_cast<Clip>(take.video()))
            clip->cancel.store(true);
#if JUCE_MAC
        if (recording) {
            camera.stop();
            recording->finalized.set_value();
        }
        camera.disable();
#endif
    }

    void finish(juce::var result)
    {
        if (auto callback = std::exchange(pending, {}))
            callback(std::move(result));
    }

    void choose(const std::shared_ptr<Clip>& source)
    {
        using Browser = juce::FileBrowserComponent;
        const auto folder = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
        const auto filters = "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg"
#if JUCE_MAC || JUCE_WINDOWS
            ";*.mp4;*.mov;*.m4v;*.m4a"
#endif
            ;
        chooser = std::make_unique<juce::FileChooser>(source ? "Save silent camera video" : "Import performance",
            source ? folder.getNonexistentChildFile("Choralim Camera", ".mov") : folder, source ? "*.mov" : filters);
        const int flags = source ? Browser::saveMode | Browser::warnAboutOverwriting : Browser::openMode;
        chooser->launchAsync(flags | Browser::canSelectFiles, [this, source](const juce::FileChooser& dialog) {
            try {
                auto file = dialog.getResult();
                if (file == juce::File{}) return finish(reply({}, true));
                if (source) {
                    if (file.getFileExtension().isEmpty() && !file.withFileExtension(".mov").exists())
                        file = file.withFileExtension(".mov");
                    if (!file.hasFileExtension("mov") || file == source->file)
                        throw std::runtime_error("Choose a new .mov file.");
                    save = std::async(std::launch::async, [source, file] {
                        juce::TemporaryFile temp(file);
                        if (!source->file.copyFileTo(temp.getFile()) || !temp.overwriteTargetFileWithTemporary())
                            return juce::Result::fail("Couldn’t save the camera movie.");
                        return juce::Result::ok();
                    });
                    return;
                }
                auto response = reply();
                describe(file, *response.getDynamicObject());
                selected = file;
                finish(response);
            } catch (const std::exception& e) { finish(reply(juce::String::fromUTF8(e.what()))); }
        });
    }

    std::shared_ptr<Clip> current(int id) const
    {
        if (id != take.activeId() || !take.ready())
            throw std::logic_error("Select a finished video take.");
        auto clip = std::dynamic_pointer_cast<Clip>(take.video());
        if (!clip || clip->closed.wait_for(0s) != std::future_status::ready)
            throw std::logic_error("Video isn’t available for this take.");
        return clip;
    }

    // Only files from a native picker enter the decoder.
    void beginImport(const juce::var& request, const core::CalibrationSnapshot& snapshot, double deviceRate)
    {
        if (!selected.existsAsFile() || take.hasTake() || snapshot.active)
            throw std::logic_error("Finish calibration, choose a new take and select a file.");
        tuning = snapshot;
        part = request.getProperty("part", {}).toString();
        stringNumber = static_cast<int>(request.getProperty("singleString", 0));
        rate = deviceRate >= 8000 && deviceRate <= 384000 ? deviceRate : 48000.0;
        incoming = movie(selected) ? std::make_shared<Clip>(selected, readLine(request["neck"])) : nullptr;
#if JUCE_MAC
        if (incoming) {
            incoming->strings = tuning.profile.instrument.stringCount;
            if (request.hasProperty("annotations")) incoming->annotations = parseHandAnnotations(request["annotations"]);
            const auto consent = request.getProperty("openAI", false);
            if (consent.isBool() && static_cast<bool>(consent)) {
                if (!openAIAvailable() || request.hasProperty("annotations"))
                    throw std::invalid_argument("Choose one available review method.");
                incoming->sendFrames = true;
            }
        }
#endif
        decode = std::async(std::launch::async, [file = selected, hz = rate, stereo = part.isNotEmpty()] {
#if JUCE_MAC || JUCE_WINDOWS
            if (movie(file) || file.hasFileExtension("m4a;mp3")) {
                return decodeMovieAudio(file, hz, TakeProject::kMaxDurationSeconds, stereo);
            }
#endif
            return decodeAudioFile(file, hz, TakeProject::kMaxDurationSeconds, stereo);
        });
    }

    void tick()
    {
#if JUCE_MAC
        if (recording && !take.recording()) {
            if (!stopping) {
                camera.stop();
                stopping = true;
            }
            if (!camera.writing()) {
                recording->offset = camera.offsetSeconds();
                recording->warning = camera.error();
                recording->finalized.set_value();
                recording.reset();
                camera.disable();
                stopping = false;
            }
        }
#endif
        try {
            if (decode.valid() && decode.wait_for(0s) == std::future_status::ready) {
                auto audio = decode.get();
                take.importAudio(std::move(audio.mono), rate, tuning, stringNumber,
                                 selected.getFileNameWithoutExtension(), incoming, part, std::move(audio.side));
                selected = juce::File{};
                incoming.reset();
                auto response = reply();
                response.getDynamicObject()->setProperty("take", take.state());
                finish(response);
            }
            if (save.valid() && save.wait_for(0s) == std::future_status::ready)
                finish(reply(save.get().getErrorMessage()));
        } catch (const std::exception& e) {
            incoming.reset();
            finish(reply(juce::String::fromUTF8(e.what())));
        }
    }
};

StudioMedia::StudioMedia(TakeSession& take) : impl_(std::make_unique<Impl>(take)) {}
StudioMedia::~StudioMedia() = default;
void StudioMedia::tick() { impl_->tick(); }
bool StudioMedia::busy() const { return static_cast<bool>(impl_->pending); }

juce::var StudioMedia::capabilities()
{
    auto response = reply();
    auto& data = *response.getDynamicObject();
#ifdef CHORALIM_ENABLE_ONNX
    data.setProperty("guitarIsolation", true);
#endif
#if JUCE_MAC
    data.setProperty("camera", true);
#ifdef CHORALIM_ENABLE_ONNX
    data.setProperty("tracking", true);
#else
    data.setProperty("tracking", false);
#endif
    data.setProperty("localAnnotations", true);
    if (const auto model = openAIModel(); !model.empty()) {
        data.setProperty("openAIModel", juce::String::fromUTF8(model.c_str()));
        data.setProperty("openAIAvailable", openAIAvailable());
        data.setProperty("openAIKeyPrompt", true);
    }
#elif JUCE_WINDOWS
    data.setProperty("webCamera", true);
#endif
#if JUCE_MAC || JUCE_WINDOWS
    data.setProperty("video", true);
#endif
    return response;
}

void StudioMedia::command(const juce::var& request, const core::CalibrationSnapshot& snapshot,
                          double deviceRate, Completion complete)
{
    auto& m = *impl_;
#if JUCE_MAC
    if (request.getProperty("action", {}).toString() == "disable") {
        if (!m.recording) m.camera.disable();
        return complete(reply());
    }
#endif
    if (busy()) return complete(reply("Finish the media file operation first."));
    m.pending = std::move(complete);
    try {
        auto response = reply();
        auto& data = *response.getDynamicObject();
        const auto action = request.getProperty("action", {}).toString();
        const auto id = static_cast<int>(request.getProperty("takeId", 0));
#if JUCE_MAC
        if (action == "reviewKey" && movie(m.selected) && !m.take.hasTake()) {
            data.setProperty("available", promptForReviewKey());
            return m.finish(response);
        }
#endif
        if (action == "choose") {
            if (m.take.hasTake()) throw std::logic_error("Choose a new take first.");
            m.selected = juce::File{};
            return m.choose({});
        }
        if (action == "discard") {
            m.selected = juce::File{};
        } else if (action == "import") {
            return m.beginImport(request, snapshot, deviceRate);
        } else if (action == "chunk") {
            response = chunk(id == 0 ? m.selected : m.current(id)->file, request);
        } else if (action == "info" || action == "saveVideo") {
            const auto clip = m.current(id);
            if (action == "saveVideo") {
                if (!clip->camera) throw std::logic_error("Select a camera take to save.");
                return m.choose(clip);
            }
            describe(clip->file, data);
            data.setProperty("offsetSeconds", clip->offset);
            data.setProperty("camera", clip->camera);
            data.setProperty("warning", clip->warning);
            if (clip->line) data.setProperty("neck", neckData(*clip->line));
            data.setProperty("review", juce::String::fromUTF8(clip->tracked.review.c_str()));
            juce::Array<juce::var> hints;
            for (const auto& frame : clip->tracked.frames)
                hints.add(handData(frame.hint, &frame.pose));
            if (clip->tracked.frames.empty())
                for (const auto& hint : clip->tracked.hints) hints.add(handData(hint));
            data.setProperty("hints", std::move(hints));
#if JUCE_MAC
        } else if (action == "enable") {
            if (m.take.hasTake() || m.recording || !m.camera.enable())
                throw std::logic_error("Camera unavailable. Choose a new take and check camera access.");
        } else if (action == "preview") {
            data.setProperty("ready", m.camera.ready());
            data.setProperty("jpeg", m.camera.preview());
            if (m.camera.error().isNotEmpty()) response = reply(m.camera.error());
#endif
        } else {
            throw std::invalid_argument("Unsupported media command.");
        }
        m.finish(response);
    } catch (const std::exception& e) { m.finish(reply(juce::String::fromUTF8(e.what()))); }
}

juce::var StudioMedia::takeCommand(const juce::var& request, const core::CalibrationSnapshot& snapshot,
                                   double inputRate, bool output)
{
    auto& m = *impl_;
    const auto record = request.getProperty("action", {}).toString() == "record";
    const bool camera = record && static_cast<bool>(request.getProperty("camera", false));
    auto fail = [&](const juce::String& error) {
        auto state = m.take.state();
        state.getDynamicObject()->setProperty("error", error);
        return state;
    };
    try {
        std::shared_ptr<Clip> video;
        if (camera) {
#if JUCE_MAC
            if (!m.camera.ready() || m.recording)
                return fail("The camera is not ready. Turn it off to record audio alone.");
            video = std::make_shared<Clip>(juce::File::createTempFile(".mov"), readLine(request["neck"]), true);
            video->strings = snapshot.profile.instrument.stringCount;
#else
            return fail("Camera capture is unavailable in this build.");
#endif
        }
        auto result = m.take.command(request, snapshot, inputRate, output);
#if JUCE_MAC
        if (video && m.take.recording() && result["error"].toString().isEmpty()) {
            m.take.attachCamera(video);
            m.recording = video;
            try {
                m.camera.start(video->file);
            } catch (const std::exception& e) {
                video->warning = juce::String::fromUTF8(e.what());
                video->finalized.set_value();
                m.recording.reset();
                m.camera.disable();
                return fail("Camera failed. Audio is still recording.");
            }
        }
#endif
        m.tick();
        return result;
    } catch (const std::exception& e) { return fail(juce::String::fromUTF8(e.what())); }
}
} // namespace choralim::app
