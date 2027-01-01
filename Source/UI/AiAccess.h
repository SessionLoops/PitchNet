#pragma once

#include "../JuceHeader.h"
#include "../Utils/Localization.h"

#include <array>
#include <functional>
#include <memory>

/**
 * AI access in the editor: a small button at the bottom left of the piano roll
 * and the panel it opens, where the user lets AI apps in and sets one up.
 * What the apps can do is in Commands/, how they connect in Mcp/.
 */

/** Grey while AI apps are kept out, orange while they may connect. */
class AiAccessButton : public juce::Button, private juce::Timer
{
public:
    AiAccessButton();
    void refreshLocalisedText();

    void setAllowed(bool shouldBeAllowed);
    // Says what an AI app just did for a few seconds, in place of "AI".
    void showMessage(const juce::String& text);
    int getPreferredWidth() const;
    bool keyPressed(const juce::KeyPress& key) override;
    static constexpr int height = 28;

    std::function<void()> onWidthChanged;

private:
    void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
    void timerCallback() override;
    juce::String getShownText() const;

    bool allowed = false;
    juce::String message;
};

class AiAccessPanel : public juce::Component
{
public:
    AiAccessPanel();
    ~AiAccessPanel() override;

    static constexpr int width = 356;
    int getPreferredHeight() const { return preferredHeight; }

    void setAllowed(bool shouldBeAllowed);
    bool isAllowed() const { return allowed; }
    void focusFirstControl();

    std::function<void(bool allow)> onAllowChanged;
    std::function<void()> onClose;
    std::function<void()> onHeightChanged;

    enum class App { claude, codex, other };
    // What the Copy button copies: a request the app can carry out itself, or
    // for any other app the settings to paste.
    static juce::String getSetup(App app, const juce::File& executable);

    void paint(juce::Graphics& g) override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    void visibilityChanged() override;
    class CloseButton;
    class Switch;
    class AppButton;
    struct Text
    {
        juce::TextLayout layout;
        juce::Rectangle<float> bounds;
    };

    void rebuild(); // texts, positions and height, for the language and state
    void selectApp(App newApp);

    bool allowed = false;
    App app = App::claude;
    int preferredHeight = 0;
    std::vector<Text> texts;
    std::vector<juce::Point<int>> stepNumbers;
    juce::Rectangle<int> appStrip, setupBox;

    std::unique_ptr<CloseButton> closeButton;
    std::unique_ptr<Switch> allowSwitch;
    std::array<std::unique_ptr<AppButton>, 3> appButtons;
    juce::TextButton copyButton;
    LocalisationWatcher languageWatcher{[this] { rebuild(); }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AiAccessPanel)
};
