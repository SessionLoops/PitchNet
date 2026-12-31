// Main.cpp - Cross-platform entry point (macOS uses native menu inside
// MainComponent)

#include "JuceHeader.h"
#include "Mcp/McpBridge.h"
#include "UI/Accessibility/ScreenReaderAnnouncer.h"
#include "UI/MainComponent.h"
#include "UI/StyledComponents.h"
#include "Utils/AppLogger.h"
#include "Utils/Constants.h"
#include "Utils/Localization.h"
#include "Utils/PlatformUtils.h"
#include "Utils/UI/WindowSizing.h"
#include "Utils/UI/TimecodeFont.h"

#include <iostream>

#if JUCE_WINDOWS
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")

namespace {
void configureWindowsTitleBarColour(HWND hwnd) {
  if (hwnd == nullptr)
    return;

  constexpr DWORD useImmersiveDarkMode = 1;
  DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/,
                        &useImmersiveDarkMode, sizeof(useImmersiveDarkMode));

  constexpr DWORD windowCornerPreferenceRound = 2; // DWMWCP_ROUND
  DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/,
                        &windowCornerPreferenceRound,
                        sizeof(windowCornerPreferenceRound));

  const COLORREF titleBarColour = RGB(0x23, 0x23, 0x23);
  DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &titleBarColour,
                        sizeof(titleBarColour));
  DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &titleBarColour,
                        sizeof(titleBarColour));

  const COLORREF titleTextColour = RGB(0xEC, 0xEF, 0xF5);
  DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/, &titleTextColour,
                        sizeof(titleTextColour));
}
} // namespace
#endif

namespace {
// Resolves the first non-option argument to a file the app should open.
// Options (anything starting with '-') are skipped so future flags don't get
// mistaken for a path. Relative paths resolve against the working directory.
juce::File findFileArgument(juce::String &unreadablePath) {
  for (const auto &arg : juce::JUCEApplication::getCommandLineParameterArray()) {
    const auto path = arg.unquoted().trim();
    if (path.isEmpty() || path.startsWithChar('-'))
      continue;

    const auto file =
        juce::File::getCurrentWorkingDirectory().getChildFile(path);
    if (file.existsAsFile())
      return file;

    unreadablePath = path;
    return {};
  }

  return {};
}
} // namespace

constexpr auto kVersion = "1.1.1";

class SplashComponent : public juce::Component, private juce::Timer {
public:
  SplashComponent() { startTimerHz(30); }

  void paint(juce::Graphics &g) override {
    auto bounds = getLocalBounds().toFloat();
    juce::ColourGradient background(
        juce::Colour(APP_COLOR_BACKGROUND).brighter(0.12f),
        bounds.getTopLeft(),
        juce::Colour(APP_COLOR_BACKGROUND).darker(0.12f),
        bounds.getBottomRight(),
        false);
    g.setGradientFill(background);
    g.fillAll();

    const auto titleFont = AppFont::getBoldFont(34.0f);
    const auto subtitleFont = AppFont::getFont(15.0f);

    g.setColour(juce::Colours::white);
    g.setFont(titleFont);
    g.drawText("PitchNet", getLocalBounds().reduced(24, 20),
               juce::Justification::centredTop);

    g.setColour(juce::Colour(APP_COLOR_PRIMARY));
    g.setFont(subtitleFont);
    g.drawText(TR("progress.loading"), 0, 150, getWidth(), 24,
               juce::Justification::centredTop);

    const float dotRadius = 5.0f;
    const float dotSpacing = 14.0f;
    const float baseY = 190.0f;
    const float startX = (getWidth() - dotSpacing * 2.0f) * 0.5f;

    for (int i = 0; i < 3; ++i) {
      const int phase = (tick / 6 + i) % 3;
      const float alpha = (phase == 0 ? 1.0f : (phase == 1 ? 0.6f : 0.35f));
      g.setColour(juce::Colour(APP_COLOR_PRIMARY).withAlpha(alpha));
      g.fillEllipse(startX + dotSpacing * static_cast<float>(i),
                    baseY - dotRadius, dotRadius * 2.0f, dotRadius * 2.0f);
    }
  }

private:
  void timerCallback() override {
    ++tick;
    repaint();
  }

  int tick = 0;
};

class SplashWindow : public juce::DocumentWindow {
public:
  SplashWindow()
      : juce::DocumentWindow("",
                             juce::Colour(APP_COLOR_BACKGROUND),
                             juce::DocumentWindow::closeButton,
                             false) {
    setUsingNativeTitleBar(false);
    setTitleBarButtonsRequired(0, false);
    setResizable(false, false);
    setAlwaysOnTop(true);
    setOpaque(true);

    auto *content = new SplashComponent();
    setContentOwned(content, true);
    setSize(420, 230);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }

  void closeButtonPressed() override {}
};

class PitchNetApplication : public juce::JUCEApplication {
public:
  PitchNetApplication() {}

  const juce::String getApplicationName() override { return "PitchNet"; }

  const juce::String getApplicationVersion() override { return kVersion; }

  bool moreThanOneInstanceAllowed() override { return true; }

  void initialise(const juce::String &commandLine) override {
    juce::ignoreUnused(commandLine);
    AppLogger::init();
    LOG("========== APP STARTING ==========");
    LOG("Initializing fonts...");
    AppFont::initialize();
    TimecodeFont::initialize();
    LOG("Loading localization...");
    Localization::loadFromSettings();
    LOG("Localization loaded, showing splash...");
#if JUCE_STANDALONE_APPLICATION
    splashWindow = std::make_unique<SplashWindow>();
#endif

    juce::String unreadablePath;
    const auto fileToOpen = findFileArgument(unreadablePath);
    if (unreadablePath.isNotEmpty()) {
      LOG("Command line file not found: " + unreadablePath);
      std::cerr << "PitchNet: file not found: " << unreadablePath << std::endl;
    } else if (fileToOpen != juce::File{}) {
      LOG("Command line file: " + fileToOpen.getFullPathName());
    }

    juce::MessageManager::callAsync([this, fileToOpen]() {
      LOG("Creating MainWindow...");
      mainWindow = std::make_unique<MainWindow>(getApplicationName());
      splashWindow = nullptr;
      if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive()) {
        if (juce::Process::isForegroundProcess())
          mainWindow->toFront(false);

        // Defer initial focus until activation after closing the splash window.
        juce::Component::SafePointer<MainWindow> safeWindow(mainWindow.get());
        juce::Timer::callAfterDelay(100, [safeWindow]() {
          if (safeWindow == nullptr ||
              !AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() ||
              !juce::Process::isForegroundProcess() ||
              safeWindow->isCurrentlyBlockedByAnotherModalComponent())
            return;

          auto *peer = safeWindow->getPeer();
          if (peer == nullptr || !peer->isFocused())
            return;

          safeWindow->focusInitialControl();
        });
      }
      LOG("MainWindow created and visible");

      if (fileToOpen != juce::File{})
        mainWindow->openFile(fileToOpen);
    });
  }

  void shutdown() override {
    mainWindow = nullptr;
    TimecodeFont::shutdown();
    AppFont::shutdown(); // Release font resources before JUCE shuts down
  }

  void systemRequestedQuit() override {
    if (mainWindow != nullptr)
      mainWindow->requestClose([this] { quit(); });
    else
      quit();
  }

  void anotherInstanceStarted(const juce::String &commandLine) override {
    juce::ignoreUnused(commandLine);
  }

  class MainWindow : public juce::DocumentWindow {
  public:
    MainWindow(juce::String name)
        : DocumentWindow(name, juce::Colour(APP_COLOR_BACKGROUND),
                         DocumentWindow::allButtons,
                         false) // Don't add to desktop yet
    {
      LOG("MainWindow: constructor start");
#if JUCE_MAC
      setName({});
#endif

      // Ensure window is opaque - this must be set before any
      // transparency-related operations
      setOpaque(true);

      LOG("MainWindow: creating MainComponent...");
      // Set content first, ensuring it's also opaque
      auto *content = new MainComponent();
      LOG("MainWindow: MainComponent created");
      content->setOpaque(true);
      setContentOwned(content, true);
      mainComponent = content;

      // Now set native title bar after content is set
      setUsingNativeTitleBar(true);

      setResizable(true, true);

      // Ensure window is still opaque before adding to desktop
      // (some operations might affect opacity state)
      setOpaque(true);

      LOG("MainWindow: adding to desktop...");
      // Now add to desktop after all properties are set
      addToDesktop();

      auto *display = WindowSizing::getDisplayForComponent(this);
      auto constraints = WindowSizing::Constraints();
      auto desiredSize = content->getSavedWindowSize();
      if (desiredSize.x <= 0 || desiredSize.y <= 0)
        desiredSize = {WindowSizing::kDefaultWidth, WindowSizing::kDefaultHeight};

      if (display != nullptr) {
        auto initialBounds = WindowSizing::getInitialBounds(
            desiredSize.x, desiredSize.y, *display, constraints);
        auto maxBounds = WindowSizing::getMaxBounds(*display);
        setBounds(initialBounds);
        setResizeLimits(constraints.minWidth, constraints.minHeight,
                        maxBounds.getWidth(), maxBounds.getHeight());
      } else {
        setSize(desiredSize.x, desiredSize.y);
        centreWithSize(getWidth(), getHeight());
      }

      LOG("MainWindow: initial size " + juce::String(getWidth()) + "x" +
          juce::String(getHeight()));
      setVisible(true);
      LOG("MainWindow: setVisible(true) done");

#if JUCE_WINDOWS
      if (auto *peer = getPeer()) {
        configureWindowsTitleBarColour(
            reinterpret_cast<HWND>(peer->getNativeHandle()));
      }
#elif JUCE_MAC
      // Configure native macOS title bar chrome.
      configureMacTitleBar();
      juce::Component::SafePointer<MainWindow> safeThis(this);
      juce::Timer::callAfterDelay(100, [safeThis]() {
        if (safeThis != nullptr)
          safeThis->configureMacTitleBar();
      });
#endif
    }

    void closeButtonPressed() override {
      JUCEApplication::getInstance()->systemRequestedQuit();
    }

    // JUCE focuses the window itself when it opens. Keys pressed there never
    // reach the main view, and a screen reader finds nothing to navigate, so
    // hand the focus to the piano roll.
    void focusGained(FocusChangeType) override {
      juce::Component::SafePointer<MainWindow> safeThis(this);
      juce::MessageManager::callAsync([safeThis]() {
        if (safeThis != nullptr && safeThis->mainComponent != nullptr &&
            safeThis->hasKeyboardFocus(false) &&
            !safeThis->isCurrentlyBlockedByAnotherModalComponent())
          safeThis->mainComponent->focusInitialAccessibilityTarget();
      });
    }

    void requestClose(std::function<void()> onClose) {
      if (mainComponent != nullptr)
        mainComponent->requestClose(std::move(onClose));
      else
        onClose();
    }

    void openFile(const juce::File &file) {
      if (mainComponent != nullptr)
        mainComponent->openFileFromPath(file);
    }

    void focusInitialControl() {
      if (mainComponent != nullptr)
        mainComponent->focusInitialControl();
    }

  private:
    MainComponent *mainComponent = nullptr;

#if JUCE_MAC
    void configureMacTitleBar() {
      setName({});

      if (auto *peer = getPeer()) {
        PlatformUtils::setDarkAppearance(peer->getNativeHandle());
        PlatformUtils::configureStandaloneTitleBar(peer->getNativeHandle());
      }
    }
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
  };

private:
  std::unique_ptr<MainWindow> mainWindow;
#if JUCE_STANDALONE_APPLICATION
  std::unique_ptr<SplashWindow> splashWindow;
#endif
};

JUCE_CREATE_APPLICATION_DEFINE(PitchNetApplication)

// START_JUCE_APPLICATION, except that "PitchNet --mcp", which AI apps start,
// becomes the bridge to the open window instead of opening another.
#if JUCE_WINDOWS && !defined(_CONSOLE)
JUCE_MAIN_FUNCTION {
  const bool bridge = juce::StringArray::fromTokens(
                          juce::String(juce::CharPointer_UTF16(::GetCommandLineW())), true)
                          .contains(McpBridge::kArgument);
#else
JUCE_MAIN_FUNCTION {
  const bool bridge = argc > 1 && juce::String(argv[1]) == McpBridge::kArgument;
#endif
  if (bridge)
    return McpBridge::run(kVersion);

  juce::JUCEApplicationBase::createInstance = &juce_CreateApplication;
  return juce::JUCEApplicationBase::main(JUCE_MAIN_FUNCTION_ARGS);
}
