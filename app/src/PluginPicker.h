// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "AudioEngine.h"

#include <choralim/host/MonitorIpcProtocol.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>

namespace choralim::app {

// Message thread only. The browser can request a picker, never specify code
// for the host to execute. The studio never opens the third-party module.
class PluginPicker {
public:
    explicit PluginPicker(AudioEngine& audio) : engine_(audio) {}
    ~PluginPicker() { cancelScan(); }

    void command(const juce::var& request, std::function<void(juce::var)> reply)
    {
        const auto action = request.getProperty("action", {}).toString();
        if (action == "choose" && !choosing_ && !scanner_) {
            if (engine_.monitorPluginSlotCount() >= static_cast<int>(host::kMonitorMaxSlots)) {
                error_ = "Monitor chain is full (maximum 6 effects).";
                reply(state());
                return;
            }
           #if JUCE_WINDOWS
            const auto root = juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory)
                                  .getChildFile("Common Files/VST3");
           #else
            const juce::File root("/Library/Audio/Plug-Ins/VST3");
           #endif
            chooser_ = std::make_unique<juce::FileChooser>("Choose a VST3 effect", root, "*.vst3",
                                                            true, false);
            choosing_ = true;
            using B = juce::FileBrowserComponent;
            chooser_->launchAsync(B::openMode | B::canSelectFiles,
                [this, done = std::move(reply)](const juce::FileChooser& chooser) {
                    choosing_ = false;
                    const auto file = chooser.getResult();
                    if (file != juce::File{})
                        scan(file);
                    done(state());
                });
            return;
        }
        if (action == "unload") {
            const auto index = optionalIntProperty(request, "index");
            if (index.has_value()) {
                error_.clear();
                engine_.clearMonitorError();
                engine_.unloadMonitorPlugin(*index);
            } else if (scanner_) {
                cancelScan();
                error_.clear();
            } else {
                error_.clear();
                engine_.unloadMonitorPlugin();
            }
        } else if (action == "bypass" && request.getProperty("bypassed", {}).isBool()) {
            const bool bypassed = static_cast<bool>(request["bypassed"]);
            const auto index = optionalIntProperty(request, "index");
            if (index.has_value())
                engine_.bypassMonitorPluginSlot(*index, bypassed);
            else
                engine_.bypassMonitorPlugin(bypassed);
        } else if (action == "resetEffects" && !scanner_) {
            error_.clear();
            engine_.resetMonitorEffects();
        } else if (action == "editor") {
            const auto index = optionalIntProperty(request, "index");
            engine_.showMonitorPluginEditor(index.value_or(0));
        } else if (action == "move") {
            const auto fromIndex = optionalIntProperty(request, "index");
            const auto toIndex = optionalIntProperty(request, "toIndex");
            if (fromIndex.has_value() && toIndex.has_value()) {
                error_.clear();
                engine_.moveMonitorPlugin(*fromIndex, *toIndex);
            }
        }
        reply(state());
    }

    void tick()
    {
        if (!scanner_)
            return;
        if (scanner_->isRunning()) {
            if (std::chrono::steady_clock::now() >= deadline_) {
                cancelScan();
                error_ = "The effect did not respond during scanning.";
            }
            return;
        }
        const bool ok = scanner_->getExitCode() == 0;
        const auto data = juce::JSON::parse(scanner_->readAllProcessOutput());
        scanner_.reset();
        if (ok && static_cast<bool>(data.getProperty("ok", false))) {
            engine_.loadMonitorPlugin(pending_);
        } else {
            error_ = data.getProperty("error", {}).toString().substring(0, 240);
            if (error_.isEmpty())
                error_ = "The scanner could not open this VST3 as an audio effect.";
        }
    }

private:
    static std::optional<int> optionalIntProperty(const juce::var& request, const juce::Identifier& key)
    {
        if (!request.isObject())
            return std::nullopt;
        const auto* obj = request.getDynamicObject();
        if (obj == nullptr || !obj->hasProperty(key))
            return std::nullopt;
        const auto& value = obj->getProperty(key);
        if (value.isInt() || value.isInt64())
            return static_cast<int>(value);
        if (value.isDouble()) {
            const double d = static_cast<double>(value);
            if (std::isfinite(d) && std::floor(d) == d
                && d >= static_cast<double>(std::numeric_limits<int>::min())
                && d <= static_cast<double>(std::numeric_limits<int>::max()))
                return static_cast<int>(d);
        }
        return std::nullopt;
    }

    juce::var state()
    {
        auto result = engine_.monitorPluginState();
        // Read the device and callback overrun count only on the message thread.
        // It can overlap with late effects, so report the counters separately.
        if (auto* stateObject = result.getDynamicObject())
            stateObject->setProperty("deviceXRuns", engine_.getDeviceManager().getXRunCount());
        if (!scanner_ && error_.isEmpty())
            return result;

        auto* value = result.getDynamicObject();
        if (value == nullptr) {
            result = juce::var(new juce::DynamicObject());
            value = result.getDynamicObject();
        }

        const auto* existingSlots = value->getProperty("slots").getArray();
        const bool hasSlots = existingSlots != nullptr && !existingSlots->isEmpty();

        if (scanner_) {
            value->setProperty("status", "scanning");
            value->setProperty("error", juce::String {});
            value->setProperty("name", pending_.getFileNameWithoutExtension());
            value->setProperty("path", pending_.getFullPathName());
        } else if (error_.isNotEmpty()) {
            value->setProperty("error", error_);
            if (!hasSlots) {
                value->setProperty("status", "error");
                value->setProperty("name", pending_.getFileNameWithoutExtension());
                value->setProperty("path", pending_.getFullPathName());
            }
        }
        return result;
    }

    void cancelScan()
    {
        if (scanner_ && scanner_->isRunning())
            scanner_->kill();
        scanner_.reset();
    }

    void scan(const juce::File& file)
    {
        pending_ = file;
        error_.clear();
        engine_.clearMonitorError();
        if (!file.hasFileExtension("vst3") || !file.exists()) {
            error_ = "Select an installed VST3 effect.";
            return;
        }
        auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                            .getSiblingFile("choralim-scanner");
       #if JUCE_WINDOWS
        executable = executable.withFileExtension(".exe");
       #endif
        scanner_ = std::make_unique<juce::ChildProcess>();
        // The scanner isolates plug-in diagnostics from its JSON output.
        const juce::StringArray args{executable.getFullPathName(), "--scan", file.getFullPathName()};
        if (!executable.existsAsFile() || !scanner_->start(args, juce::ChildProcess::wantStdOut)) {
            scanner_.reset();
            error_ = "Could not start the Choralim plug-in scanner.";
        }
        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(45);
    }

    AudioEngine& engine_;
    juce::File pending_;
    juce::String error_;
    std::unique_ptr<juce::ChildProcess> scanner_;
    std::chrono::steady_clock::time_point deadline_;
    bool choosing_ = false;
    std::unique_ptr<juce::FileChooser> chooser_;
};

} // namespace choralim::app
