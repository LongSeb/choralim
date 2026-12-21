// SPDX-License-Identifier: GPL-3.0-or-later
//
// Choralim Studio — JUCEApplication entry point and obsidian main window.

#include "MainComponent.h"
#if JUCE_MAC
#include "OpenAIHandReview.h"
#endif

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <memory>

namespace choralim::app {

namespace {

constexpr int kMinWindowWidth = 1280;
constexpr int kMinWindowHeight = 760;
constexpr int kDefaultWindowWidth = 1440;
constexpr int kDefaultWindowHeight = 900;
constexpr int kMaxWindowExtent = 16384;

} // namespace

class MainWindow final : public juce::DocumentWindow {
public:
    explicit MainWindow(const juce::String& name)
        : juce::DocumentWindow(name, juce::Colours::black, juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        setBackgroundColour(juce::Colours::black);
        setContentOwned(new MainComponent(), false);

        setResizable(true, false);
        setResizeLimits(kMinWindowWidth, kMinWindowHeight, kMaxWindowExtent, kMaxWindowExtent);

        // Default to 1440 x 900, shrinking to the display's usable area on smaller screens but
        // never below the 1280 x 760 studio minimum.
        int width = kDefaultWindowWidth;
        int height = kDefaultWindowHeight;
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
            const auto area = display->userBounds.toNearestIntEdges();
            width = std::clamp(area.getWidth(), kMinWindowWidth, kDefaultWindowWidth);
            height = std::clamp(area.getHeight(), kMinWindowHeight, kDefaultWindowHeight);
        }
        centreWithSize(width, height);
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
};

class ChoralimApplication final : public juce::JUCEApplication {
public:
    ChoralimApplication() = default;

    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }

    // A single instance owns the audio device (WASAPI Exclusive / ASIO are single-client).
    bool moreThanOneInstanceAllowed() override { return false; }

    void initialise(const juce::String& /*commandLine*/) override
    {
#if JUCE_MAC
        initializeOpenAIReview();
#endif
        mainWindow_ = std::make_unique<MainWindow>(getApplicationName());
    }

    void shutdown() override { mainWindow_.reset(); }

    void systemRequestedQuit() override
    {
        if (confirmingQuit_)
            return;
        const auto* studio = mainWindow_ != nullptr
                           ? dynamic_cast<MainComponent*>(mainWindow_->getContentComponent()) : nullptr;
        if (studio != nullptr && studio->projectBusy())
            return;
        if (studio == nullptr || !studio->hasUnsavedTake()) {
            quit();
            return;
        }
        confirmingQuit_ = true;
        juce::NativeMessageBox::showAsync(juce::MessageBoxOptions()
            .withAssociatedComponent(mainWindow_.get())
            .withTitle("Discard unsaved takes?")
            .withMessage("Choose Keep working to save your recordings and tab edits before quitting.")
            .withButton("Keep working")
            .withButton("Discard and quit"), [this](int button) {
                confirmingQuit_ = false;
                if (button == 1)
                    quit();
            });
    }

    void anotherInstanceStarted(const juce::String& /*commandLine*/) override
    {
        if (mainWindow_ != nullptr)
            mainWindow_->toFront(true);
    }

private:
    std::unique_ptr<MainWindow> mainWindow_;
    bool confirmingQuit_ = false;
};

} // namespace choralim::app

START_JUCE_APPLICATION(choralim::app::ChoralimApplication)
