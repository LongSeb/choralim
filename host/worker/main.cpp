// SPDX-License-Identifier: GPL-3.0-or-later
//
// choralim-plugin-host — crash-isolated Tap B live monitor worker.
//
// Choralim Studio spawns this helper with `--session <id>`, creates the shared-memory block
// (choralim/host/MonitorIpcProtocol.h) and sends control commands through its mailbox. The worker
// loads exactly one VST3 effect from an explicit path, runs it on a dedicated real-time thread fed
// by shared memory from the studio's audio callback, and can show the plugin's own editor.
// A third-party crash here only takes down the monitor bus: Tap A Dry DI capture lives in the
// studio process and never depends on this one.
//
// Threads in this process
//  * message thread : JUCE dispatch loop. Command mailbox, plugin load/prepare/unload, editor
//                     window, status publishing, host liveness checks.
//  * audio thread   : waits for a host request, runs AudioPluginInstance::processBlock on
//                     pre-allocated buffers, publishes the response. No allocations or blocking
//                     locks (only a try-lock on the plugin callback lock, as JUCE hosts do).
//
// Without JUCE (core-only configurations) this compiles to a stub that answers --version and
// --protocol only.

#include <choralim/core/version.hpp>
#include <choralim/host/MonitorIpcProtocol.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#if defined(__APPLE__) && defined(CHORALIM_HOST_WITH_JUCE) && CHORALIM_HOST_WITH_JUCE
namespace choralim::host {
void initialiseMacApplication();
}
#endif

#if defined(CHORALIM_HOST_WITH_JUCE) && CHORALIM_HOST_WITH_JUCE
#  include <juce_audio_processors/juce_audio_processors.h>
#  include <juce_gui_basics/juce_gui_basics.h>
#  include <choralim/host/MonitorSharedMemory.h>
#  include <algorithm>
#  include <atomic>
#  include <memory>
#  define CHORALIM_WORKER_HOSTS_PLUGINS 1
#else
#  define CHORALIM_WORKER_HOSTS_PLUGINS 0
#endif

namespace {

constexpr std::string_view kToolName = "choralim-plugin-host";
constexpr std::string_view kProtocolName = "choralim.plugin-host";
constexpr int kProtocolVersion = 2;

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;

void printUsage(std::FILE* stream)
{
    std::fprintf(stream,
                 "Usage: %.*s [--session <id> | --version | --protocol | --help]\n"
                 "\n"
                 "Crash-isolated VST3 host for the Choralim Tap B live monitor. Choralim Studio\n"
                 "starts it with --session; it is not meant to be run by hand.\n"
                 "\n"
                 "  --session <id>  Attach to the studio's shared-memory monitor session.\n"
                 "  --version       Print the tool and Choralim core version.\n"
                 "  --protocol      Print the IPC handshake descriptor as one line of JSON.\n"
                 "  --help          Show this message.\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data());
}

void printVersion()
{
    std::printf("%.*s %s\n", static_cast<int>(kToolName.size()), kToolName.data(), choralim::core::kVersionString);
}

void printProtocol()
{
    std::printf("{\"tool\":\"%.*s\",\"protocol\":\"%.*s\",\"protocolVersion\":%d,"
                "\"shmVersion\":%u,\"coreVersion\":\"%s\",\"capabilities\":[%s]}\n",
                static_cast<int>(kToolName.size()),
                kToolName.data(),
                static_cast<int>(kProtocolName.size()),
                kProtocolName.data(),
                kProtocolVersion,
                static_cast<unsigned>(choralim::host::kMonitorShmVersion),
                choralim::core::kVersionString,
                CHORALIM_WORKER_HOSTS_PLUGINS ? "\"vst3\",\"editor\",\"shared-memory-audio\"" : "");
}

#if CHORALIM_WORKER_HOSTS_PLUGINS

using namespace choralim::host;

constexpr int kCommandPollMs = 5;
constexpr std::uint64_t kHostCheckIntervalMs = 500;

//==============================================================================================
// Plugin editor window. Closing it only hides the editor; the plugin keeps processing.
class EditorWindow final : public juce::DocumentWindow {
public:
    EditorWindow(const juce::String& title, juce::AudioProcessorEditor* editor, std::function<void()> onClose)
        : juce::DocumentWindow(title,
                               juce::Colour(0xff0c0c0f),
                               juce::DocumentWindow::closeButton | juce::DocumentWindow::minimiseButton),
          onClose_(std::move(onClose))
    {
        setUsingNativeTitleBar(true);
        setContentNonOwned(editor, true);
        setResizable(editor->isResizable(), false);
        centreWithSize(getWidth(), getHeight());
    }

    void closeButtonPressed() override
    {
        if (onClose_)
            onClose_();
    }

private:
    std::function<void()> onClose_;
};

//==============================================================================================
class MonitorWorker final : private juce::Timer {
public:
    explicit MonitorWorker(MonitorSharedChannel& channel)
        : shm_(*channel.block())
    {
        lastCommandSeq_ = 0;
        publish(MonitorStatusCode::Empty);
        audioThread_ = std::make_unique<AudioThread>(*this);
        audioThread_->startRealtimeThread(juce::Thread::RealtimeOptions {}
                                              .withApproximateAudioProcessingTime(256, 48000.0));
        startTimer(kCommandPollMs);
    }

    ~MonitorWorker() override
    {
        lifetime_.reset();
        stopTimer();
        parkAudio();
        closeEditor();
        if (plugin_ != nullptr)
            plugin_->releaseResources();
        plugin_.reset();

        if (audioThread_ != nullptr) {
            audioThread_->signalThreadShouldExit();
            audioThread_->stopThread(2000);
        }
    }

private:
    //==========================================================================================
    // Audio thread
    class AudioThread final : public juce::Thread {
    public:
        explicit AudioThread(MonitorWorker& owner) : juce::Thread("Choralim Monitor Audio"), owner_(owner) {}
        void run() override { owner_.audioLoop(*this); }

    private:
        MonitorWorker& owner_;
    };

    void audioLoop(juce::Thread& thread)
    {
#if defined(_WIN32)
        const ScopedWorkerAudioPriority priority; // MMCSS "Pro Audio"
#endif
        const juce::ScopedNoDenormals noDenormals;
        // Only the isolated helper sleeps. No calls into the OS from the device callback.
#if defined(_WIN32)
        constexpr DWORD highResolution = 0x2;
        const auto timer = ::CreateWaitableTimerExW(nullptr, nullptr, highResolution, TIMER_ALL_ACCESS);
#endif
        std::uint64_t lastSeq = 0;

        while (!thread.threadShouldExit()) {
            shm_.workerHeartbeatMs.store(steadyClockMillis(), std::memory_order_release);

            const auto seq = shm_.requestSeq.load(std::memory_order_acquire);
            if (seq == lastSeq) {
                const auto delayUs = shm_.workerReadyForAudio.load(std::memory_order_acquire) ? 125 : 2500;
#if defined(_WIN32)
                LARGE_INTEGER due {};
                due.QuadPart = -10LL * delayUs;
                if (timer && ::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                    ::WaitForSingleObject(timer, 10);
                    continue;
                }
#endif
                std::this_thread::sleep_for(std::chrono::microseconds(delayUs));
                continue;
            }
            lastSeq = seq;

            const std::uint32_t numSamples = shm_.requestNumSamples;
            const std::uint32_t generation = shm_.requestGeneration;

            // Dekker handshake with parkAudio(): announce busy first, then check readiness.
            shm_.workerAudioBusy.store(1u, std::memory_order_seq_cst);
            bool produced = false;
            if (shm_.workerReadyForAudio.load(std::memory_order_seq_cst) != 0u
                && generation == preparedGeneration_
                && numSamples > 0u && numSamples <= kMonitorMaxBlockSamples) {
                produced = processAudio(static_cast<int>(numSamples));
            }
            shm_.workerAudioBusy.store(0u, std::memory_order_seq_cst);

            shm_.responseNumSamples = produced ? numSamples : 0u;
            shm_.responseGeneration = generation;
            shm_.responseSeq.store(seq, std::memory_order_release);
        }
#if defined(_WIN32)
        if (timer) ::CloseHandle(timer);
#endif
    }

    /// Audio thread, only while the message thread has published workerReadyForAudio.
    bool processAudio(int numSamples) noexcept
    {
        auto* plugin = plugin_.get();
        if (plugin == nullptr || preparedBlockSize_ <= 0)
            return false;

        const juce::ScopedTryLock pluginLock(plugin->getCallbackLock());
        if (!pluginLock.isLocked() || plugin->isSuspended())
            return false;

        const int numChannels = buffer_.getNumChannels();
        for (int offset = 0; offset < numSamples; offset += preparedBlockSize_) {
            const int n = std::min(preparedBlockSize_, numSamples - offset);
            buffer_.setSize(numChannels, n, false, false, true); // never reallocates (n <= prepared)
            buffer_.clear();
            for (int ch = 0; ch < mainInputChannels_; ++ch)
                buffer_.copyFrom(ch, 0, shm_.inputMono + offset, n);

            midi_.clear();
            plugin->processBlock(buffer_, midi_);

            const float* left = buffer_.getReadPointer(0);
            const float* right = buffer_.getReadPointer(mainOutputChannels_ > 1 ? 1 : 0);
            float* outL = shm_.outputLeft + offset;
            float* outR = shm_.outputRight + offset;
            for (int i = 0; i < n; ++i) {
                outL[i] = sanitizeMonitorSample(left[i]);
                outR[i] = sanitizeMonitorSample(right[i]);
            }
        }
        return true;
    }

    //==========================================================================================
    // Message thread
    void parkAudio() noexcept
    {
        shm_.workerReadyForAudio.store(0u, std::memory_order_seq_cst);
        while (shm_.workerAudioBusy.load(std::memory_order_seq_cst) != 0u)
            std::this_thread::yield();
    }

    void unparkAudio() noexcept
    {
        if (plugin_ != nullptr && preparedBlockSize_ > 0)
            shm_.workerReadyForAudio.store(1u, std::memory_order_seq_cst);
    }

    void timerCallback() override
    {
        const std::uint64_t now = steadyClockMillis();
        if (now - lastHostCheckMs_ >= kHostCheckIntervalMs) {
            lastHostCheckMs_ = now;
            if (shm_.shutdownRequested.load(std::memory_order_acquire) != 0u || !isProcessAlive(shm_.hostPid)) {
                quit();
                return;
            }
            // Effects may change their reported latency after a preset / parameter change.
            if (plugin_ != nullptr && preparedBlockSize_ > 0 && plugin_->getLatencySamples() != publishedLatency_)
                publishCurrent();
        }

        const std::uint64_t seq = shm_.commandSeq.load(std::memory_order_acquire);
        if (seq == lastCommandSeq_)
            return;

        // Copy the payload before acknowledging; the host may rewrite it right after the ack.
        const auto type = static_cast<MonitorCommandType>(shm_.commandType);
        const double sampleRate = shm_.sampleRate;
        const std::uint32_t maxBlock = shm_.maxBlockSize;
        const std::uint32_t generation = shm_.streamGeneration;
        const std::string path = readCString(shm_.commandPluginPath, sizeof(shm_.commandPluginPath));
        const std::uint64_t previousSeq = lastCommandSeq_;
        lastCommandSeq_ = seq;

        switch (type) {
            case MonitorCommandType::ConfigureStream:
                configure(sampleRate, maxBlock, generation);
                break;
            case MonitorCommandType::LoadPlugin:
                load(juce::String::fromUTF8(path.c_str()), sampleRate, maxBlock, generation, previousSeq);
                break;
            case MonitorCommandType::UnloadPlugin:
                unload();
                break;
            case MonitorCommandType::ShowEditor:
                showEditor();
                break;
            case MonitorCommandType::HideEditor:
                closeEditor();
                publishCurrent();
                break;
            case MonitorCommandType::Shutdown:
                publishCurrent();
                quit();
                return;
            case MonitorCommandType::None:
            default:
                publishCurrent();
                break;
        }
    }

    void applyStreamFormat(double sampleRate, std::uint32_t maxBlock, std::uint32_t generation) noexcept
    {
        sampleRate_ = (std::isfinite(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 768000.0) ? sampleRate : 48000.0;
        maxBlock_ = static_cast<int>(std::clamp<std::uint32_t>(maxBlock, 16u, kMonitorMaxBlockSamples));
        generation_ = generation;
    }

    void configure(double sampleRate, std::uint32_t maxBlock, std::uint32_t generation)
    {
        applyStreamFormat(sampleRate, maxBlock, generation);
        if (plugin_ != nullptr) {
            parkAudio();
            if (!preparePlugin()) {
                failAndUnload("The effect could not be prepared for " + juce::String(sampleRate_, 0)
                              + " Hz / " + juce::String(maxBlock_) + " samples.");
                return;
            }
            unparkAudio();
        }
        publishCurrent();
    }

    void load(const juce::String& path, double sampleRate, std::uint32_t maxBlock, std::uint32_t generation,
              std::uint64_t previousSeq)
    {
        applyStreamFormat(sampleRate, maxBlock, generation);
        parkAudio();
        closeEditor();
        if (plugin_ != nullptr)
            plugin_->releaseResources();
        plugin_.reset();
        preparedBlockSize_ = 0;
        name_.clear();
        path_ = path;

        // Status "loading" acknowledges nothing yet; the studio waits for the final status.
        publish(MonitorStatusCode::Loading, {}, previousSeq);

        const juce::File file(path);
        if (path.isEmpty() || !file.exists() || !file.hasFileExtension("vst3")) {
            failAndUnload("Select an installed VST3 effect.");
            return;
        }

        juce::VST3PluginFormat format;
        juce::OwnedArray<juce::PluginDescription> types;
        format.findAllTypesForFile(types, file.getFullPathName());

        const juce::PluginDescription* chosen = nullptr;
        for (const auto* type : types) {
            if (type != nullptr && !type->isInstrument) {
                chosen = type;
                break;
            }
        }
        if (chosen == nullptr) {
            failAndUnload(types.isEmpty() ? "This file does not contain a VST3 effect."
                                          : "This VST3 is an instrument, not an audio effect.");
            return;
        }

        juce::String error;
        plugin_ = format.createInstanceFromDescription(*chosen, sampleRate_, maxBlock_, error);
        if (plugin_ == nullptr) {
            failAndUnload(error.isNotEmpty() ? error : juce::String("The effect could not be opened."));
            return;
        }

        name_ = plugin_->getName().isNotEmpty() ? plugin_->getName() : chosen->name;
        if (!configureBuses() || !preparePlugin()) {
            failAndUnload("The effect does not accept a mono or stereo guitar input.");
            return;
        }

        unparkAudio();
        publishCurrent();
    }

    bool configureBuses()
    {
        auto& plugin = *plugin_;
        if (plugin.getBusCount(false) == 0)
            return false;

        auto layout = plugin.getBusesLayout();
        const auto tryLayout = [&](const juce::AudioChannelSet& in, const juce::AudioChannelSet& out) {
            auto candidate = layout;
            if (candidate.inputBuses.size() > 0)
                candidate.inputBuses.getReference(0) = in;
            if (candidate.outputBuses.size() > 0)
                candidate.outputBuses.getReference(0) = out;
            // Leave sidechain / aux buses disabled.
            for (int i = 1; i < candidate.inputBuses.size(); ++i)
                candidate.inputBuses.getReference(i) = juce::AudioChannelSet::disabled();
            for (int i = 1; i < candidate.outputBuses.size(); ++i)
                candidate.outputBuses.getReference(i) = juce::AudioChannelSet::disabled();
            return plugin.checkBusesLayoutSupported(candidate) && plugin.setBusesLayout(candidate);
        };

        const auto mono = juce::AudioChannelSet::mono();
        const auto stereo = juce::AudioChannelSet::stereo();
        if (!(tryLayout(mono, stereo) || tryLayout(stereo, stereo) || tryLayout(mono, mono))) {
            // Keep whatever the plugin defaults to if it still has a usable main output.
            if (plugin.getMainBusNumOutputChannels() < 1)
                return false;
        }
        return plugin.getMainBusNumOutputChannels() >= 1;
    }

    /// Message thread, with audio parked.
    bool preparePlugin()
    {
        auto& plugin = *plugin_;
        plugin.releaseResources();
        plugin.setNonRealtime(false);
        plugin.setRateAndBufferSizeDetails(sampleRate_, maxBlock_);
        plugin.prepareToPlay(sampleRate_, maxBlock_);

        mainInputChannels_ = std::max(0, plugin.getMainBusNumInputChannels());
        mainOutputChannels_ = std::max(0, plugin.getMainBusNumOutputChannels());
        if (mainOutputChannels_ < 1)
            return false;

        const int channels = std::max({ plugin.getTotalNumInputChannels(), plugin.getTotalNumOutputChannels(), 2 });
        buffer_.setSize(channels, maxBlock_, false, true, false);
        midi_.ensureSize(2048);
        preparedBlockSize_ = maxBlock_;
        preparedGeneration_ = generation_;
        return true;
    }

    void unload()
    {
        parkAudio();
        closeEditor();
        if (plugin_ != nullptr)
            plugin_->releaseResources();
        plugin_.reset();
        preparedBlockSize_ = 0;
        name_.clear();
        path_.clear();
        publish(MonitorStatusCode::Empty);
    }

    void failAndUnload(const juce::String& message)
    {
        parkAudio();
        closeEditor();
        if (plugin_ != nullptr)
            plugin_->releaseResources();
        plugin_.reset();
        preparedBlockSize_ = 0;
        publish(MonitorStatusCode::Error, message);
    }

    void showEditor()
    {
        if (plugin_ == nullptr) {
            publishCurrent();
            return;
        }
        if (window_ == nullptr) {
            if (!plugin_->hasEditor()) {
                publishCurrent();
                return;
            }
            editor_.reset(plugin_->createEditorAndMakeActive());
            if (editor_ == nullptr) {
                publishCurrent();
                return;
            }
            std::weak_ptr<int> alive = lifetime_;
            window_ = std::make_unique<EditorWindow>(name_, editor_.get(), [this, alive] {
                // Never delete the window from inside its own button callback.
                if (window_ != nullptr)
                    window_->setVisible(false);
                juce::MessageManager::callAsync([this, alive] {
                    if (alive.expired())
                        return;
                    closeEditor();
                    publishCurrent();
                });
            });
        }
#if JUCE_MAC
        juce::Process::setDockIconVisible(true); // unbundled helper: allow its windows to activate
#endif
        juce::Process::makeForegroundProcess();
        window_->setVisible(true);
        window_->toFront(true);
        publishCurrent();
    }

    void closeEditor()
    {
        window_.reset();  // the window only references the editor; delete it first
        editor_.reset();  // ~AudioProcessorEditor notifies the plugin
    }

    void publishCurrent()
    {
        publish(plugin_ != nullptr && preparedBlockSize_ > 0 ? MonitorStatusCode::Active : MonitorStatusCode::Empty);
    }

    void publish(MonitorStatusCode code, const juce::String& error = {}, std::uint64_t ack = ~0ull)
    {
        MonitorStatusSnapshot snap;
        snap.ackCommandSeq = (ack == ~0ull) ? lastCommandSeq_ : ack;
        snap.status = code;
        snap.latencySamples = (code == MonitorStatusCode::Active && plugin_ != nullptr) ? plugin_->getLatencySamples() : 0;
        publishedLatency_ = snap.latencySamples;
        snap.editorVisible = window_ != nullptr && window_->isVisible();
        snap.activeStreamGeneration = (code == MonitorStatusCode::Active) ? preparedGeneration_ : 0u;
        snap.pluginName = name_.toStdString();
        snap.pluginPath = path_.toStdString();
        snap.errorMessage = error.toStdString();
        publishWorkerStatus(shm_, snap);
    }

    void quit()
    {
        stopTimer();
        juce::MessageManager::getInstance()->stopDispatchLoop();
    }

    MonitorShmBlock& shm_;

    // Owned by the message thread; read by the audio thread only while workerReadyForAudio == 1.
    std::unique_ptr<juce::AudioPluginInstance> plugin_;
    juce::AudioBuffer<float> buffer_;
    juce::MidiBuffer midi_;
    int preparedBlockSize_ = 0;
    std::uint32_t preparedGeneration_ = 0;
    int mainInputChannels_ = 0;
    int mainOutputChannels_ = 0;

    // Message thread only.
    double sampleRate_ = 48000.0;
    int maxBlock_ = 512;
    std::uint32_t generation_ = 0;
    std::uint64_t lastCommandSeq_ = 0;
    std::uint64_t lastHostCheckMs_ = 0;
    int publishedLatency_ = 0;
    std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);
    juce::String name_;
    juce::String path_;
    std::unique_ptr<juce::AudioProcessorEditor> editor_;
    std::unique_ptr<EditorWindow> window_;

    std::unique_ptr<AudioThread> audioThread_;
};

int runSession(std::string_view sessionId)
{
    MonitorSharedChannel channel;
    std::string error;
    if (!channel.open(sessionId, &error)) {
        std::fprintf(stderr, "%.*s: %s\n", static_cast<int>(kToolName.size()), kToolName.data(), error.c_str());
        return kExitFailure;
    }

    {
        // This helper has a console main, so it bypasses JUCEApplicationBase::main.
        // On macOS the message loop sends run to NSApp, which must exist first.
#if defined(__APPLE__)
        choralim::host::initialiseMacApplication();
#endif
        const juce::ScopedJuceInitialiser_GUI juceInit;
        MonitorWorker worker(channel);
        juce::MessageManager::getInstance()->runDispatchLoop();
    }
    channel.close();
    return kExitOk;
}

#endif // CHORALIM_WORKER_HOSTS_PLUGINS

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view { argv[1] } == "--session") {
#if CHORALIM_WORKER_HOSTS_PLUGINS
        return runSession(std::string_view { argv[2] });
#else
        std::fprintf(stderr, "%.*s: built without JUCE; plugin hosting is unavailable.\n",
                     static_cast<int>(kToolName.size()), kToolName.data());
        return kExitFailure;
#endif
    }

    if (argc != 2) {
        printUsage(stderr);
        return kExitUsage;
    }

    const std::string_view argument { argv[1] };

    if (argument == "--version" || argument == "-v") {
        printVersion();
        return kExitOk;
    }

    if (argument == "--protocol") {
        printProtocol();
        return kExitOk;
    }

    if (argument == "--help" || argument == "-h") {
        printUsage(stdout);
        return kExitOk;
    }

    std::fprintf(stderr,
                 "%.*s: unknown argument '%.*s'\n\n",
                 static_cast<int>(kToolName.size()),
                 kToolName.data(),
                 static_cast<int>(argument.size()),
                 argument.data());
    printUsage(stderr);
    return kExitUsage;
}
