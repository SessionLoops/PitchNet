#include "AiAccess.h"

#include "Accessibility/AccessibleControlHelpers.h"
#include "Accessibility/ScreenReaderAnnouncer.h"
#include "../Mcp/McpBridge.h"
#include "Components/AppFont.h"
#include "Components/DarkLookAndFeel.h"

namespace
{
const juce::Colour kGround(0xFF181818);
const juce::Colour kOutline(0xFF3A3A3A);
const juce::Colour kInset(0xFF0D0B0B);     // as the floating zoom sliders
const juce::Colour kRaised(0xFF3E3E3E);
const juce::Colour kText(0xFFEFEFEF);
const juce::Colour kMuted(0xFFB4B4B4);
const juce::Colour kActive(0xFFFF5600);    // as the selected tool

constexpr float kTextSize = 15.0f;
constexpr float kSmallTextSize = 14.0f;
constexpr int kPadding = 18;
constexpr int kMessageMs = 5000;

// A sung pitch line with a spark at its end.
void drawIcon(juce::Graphics& g, juce::Rectangle<float> area)
{
    juce::Path line;
    line.startNewSubPath(1.5f, 8.5f);
    line.cubicTo(2.7f, 8.5f, 2.9f, 4.5f, 4.1f, 4.5f);
    line.cubicTo(5.3f, 4.5f, 5.6f, 12.0f, 6.9f, 12.0f);
    line.cubicTo(8.2f, 12.0f, 8.4f, 7.0f, 9.5f, 7.0f);
    juce::Path spark;
    spark.startNewSubPath(12.2f, 1.5f);
    spark.lineTo(13.1f, 3.9f);
    spark.lineTo(15.5f, 4.8f);
    spark.lineTo(13.1f, 5.7f);
    spark.lineTo(12.2f, 8.1f);
    spark.lineTo(11.3f, 5.7f);
    spark.lineTo(8.9f, 4.8f);
    spark.lineTo(11.3f, 3.9f);
    spark.closeSubPath();
    const auto place = juce::AffineTransform::scale(area.getWidth() / 16.0f)
                           .translated(area.getX(), area.getY());
    g.strokePath(line, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved,
                                            juce::PathStrokeType::rounded), place);
    g.fillPath(spark, place);
}

void drawFocus(juce::Graphics& g, const juce::Button& button, float corner)
{
    if (!button.hasKeyboardFocus(false))
        return;
    g.setColour(kText.withAlpha(0.7f));
    g.drawRoundedRectangle(button.getLocalBounds().toFloat().reduced(0.75f), corner, 1.5f);
}
} // namespace

//==============================================================================
AiAccessButton::AiAccessButton() : juce::Button("AI")
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setMouseClickGrabsKeyboardFocus(false); // the piano roll keeps its keys
    refreshLocalisedText();
}

void AiAccessButton::setAllowed(bool shouldBeAllowed)
{
    allowed = shouldBeAllowed;
    refreshLocalisedText();
    repaint();
}

void AiAccessButton::refreshLocalisedText()
{
    setDescription(allowed ? TR("a11y.on") : TR("a11y.off"));
}

juce::String AiAccessButton::getShownText() const
{
    return message.isNotEmpty() ? message : juce::String("AI");
}

int AiAccessButton::getPreferredWidth() const
{
    return 10 + 16 + 7
           + juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(
               AppFont::getFont(kSmallTextSize), getShownText())))
           + 12;
}

bool AiAccessButton::keyPressed(const juce::KeyPress& key)
{
    // With a screen reader active, consume unmodified Space so it toggles the button
    // instead of leaking to Play/Pause.
    if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() &&
        key.isKeyCode(juce::KeyPress::spaceKey) && !key.getModifiers().isAnyModifierKeyDown())
    {
        triggerClick();
        return true;
    }
    return juce::Button::keyPressed(key);
}

void AiAccessButton::showMessage(const juce::String& text)
{
    message = text;
    startTimer(kMessageMs);
    repaint();
    if (onWidthChanged)
        onWidthChanged();
    if (text.isNotEmpty() && isShowing() && juce::Process::isForegroundProcess()
        && AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
        AccessibilityUI::ScreenReaderAnnouncer::announce(*this, text, false);
}

void AiAccessButton::timerCallback()
{
    stopTimer();
    message.clear();
    repaint();
    if (onWidthChanged)
        onWidthChanged();
}

void AiAccessButton::paintButton(juce::Graphics& g, bool highlighted, bool down)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour(highlighted || down ? kInset.brighter(0.12f) : kInset);
    g.fillRoundedRectangle(bounds, 5.0f);
    const auto colour = allowed ? kActive : highlighted ? kText : kMuted;
    g.setColour(colour);
    bounds.removeFromLeft(10.0f);
    drawIcon(g, bounds.removeFromLeft(16.0f).withSizeKeepingCentre(16.0f, 16.0f));
    bounds.removeFromLeft(7.0f);
    g.setColour(message.isNotEmpty() ? kText : colour);
    g.setFont(AppFont::getFont(kSmallTextSize));
    g.drawText(getShownText(), bounds, juce::Justification::centredLeft, false);
    drawFocus(g, *this, 5.0f);
}

//==============================================================================
class AiAccessPanel::CloseButton : public juce::Button
{
public:
    CloseButton() : juce::Button("close")
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setMouseClickGrabsKeyboardFocus(false);
    }
    void paintButton(juce::Graphics& g, bool highlighted, bool) override
    {
        const auto cross = getLocalBounds().toFloat().withSizeKeepingCentre(8.0f, 8.0f);
        g.setColour(highlighted ? kText : kMuted);
        g.drawLine({cross.getTopLeft(), cross.getBottomRight()}, 1.5f);
        g.drawLine({cross.getTopRight(), cross.getBottomLeft()}, 1.5f);
        drawFocus(g, *this, 5.0f);
    }
};

class AiAccessPanel::Switch : public juce::Button
{
public:
    Switch() : juce::Button("allow")
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setMouseClickGrabsKeyboardFocus(false);
        setToggleable(true);
    }
    void paintButton(juce::Graphics& g, bool, bool) override
    {
        const auto track = getLocalBounds().toFloat();
        // The colours of the side panel's switches (DarkLookAndFeel::drawTickBox).
        const juce::Colour grey(0xFF575757);
        g.setColour(getToggleState() ? grey : juce::Colour(0xFF30302E));
        g.fillRoundedRectangle(track, track.getHeight() * 0.5f);
        const float knob = track.getHeight() - 4.0f;
        g.setColour(getToggleState() ? juce::Colours::white : grey);
        g.fillEllipse(getToggleState() ? track.getRight() - knob - 2.0f : 2.0f, 2.0f, knob, knob);
        drawFocus(g, *this, track.getHeight() * 0.5f);
    }
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
    {
        return AccessibilityUI::createCleanToggleHandler(*this, juce::AccessibilityRole::toggleButton);
    }
};

class AiAccessPanel::AppButton : public juce::Button
{
public:
    AppButton() : juce::Button({})
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setMouseClickGrabsKeyboardFocus(false);
        setToggleable(true);
    }
    void paintButton(juce::Graphics& g, bool highlighted, bool) override
    {
        if (getToggleState())
        {
            g.setColour(kRaised);
            g.fillRoundedRectangle(getLocalBounds().toFloat(), 5.0f);
        }
        g.setColour(getToggleState() || highlighted ? kText : kMuted);
        g.setFont(AppFont::getFont(kSmallTextSize));
        g.drawFittedText(getButtonText(), getLocalBounds().reduced(4, 0), juce::Justification::centred, 1);
        drawFocus(g, *this, 5.0f);
    }
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
    {
        return AccessibilityUI::createCleanToggleHandler(*this, juce::AccessibilityRole::radioButton);
    }
};

//==============================================================================
AiAccessPanel::AiAccessPanel()
    : closeButton(std::make_unique<CloseButton>()), allowSwitch(std::make_unique<Switch>())
{
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    allowSwitch->setExplicitFocusOrder(1);
    copyButton.setExplicitFocusOrder(5);
    closeButton->setExplicitFocusOrder(6);
    closeButton->onClick = [this] { if (onClose) onClose(); };
    allowSwitch->onClick = [this] { if (onAllowChanged) onAllowChanged(!allowed); };
    addAndMakeVisible(*closeButton);
    addAndMakeVisible(*allowSwitch);
    for (size_t i = 0; i < appButtons.size(); ++i)
    {
        appButtons[i] = std::make_unique<AppButton>();
        appButtons[i]->setExplicitFocusOrder(2 + static_cast<int>(i));
        appButtons[i]->setRadioGroupId(1, juce::dontSendNotification);
        appButtons[i]->onClick = [this, i] { selectApp(static_cast<App>(i)); };
        addChildComponent(*appButtons[i]);
    }
    copyButton.setLookAndFeel(&DarkLookAndFeel::getInstance());
    copyButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF5B5B5B));
    copyButton.setColour(juce::TextButton::buttonOnColourId, kRaised);
    copyButton.setColour(juce::TextButton::textColourOffId, kText);
    copyButton.setMouseCursor(juce::MouseCursor::PointingHandCursor);
    copyButton.setMouseClickGrabsKeyboardFocus(false);
    copyButton.onClick = [this] {
        juce::SystemClipboard::copyTextToClipboard(getSetup(
            app, juce::File::getSpecialLocation(juce::File::currentExecutableFile)));
        copyButton.setButtonText(TR("ai.copied"));
        if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
            AccessibilityUI::ScreenReaderAnnouncer::announce(copyButton, TR("ai.copied"));
    };
    addChildComponent(copyButton);
    rebuild();
}

AiAccessPanel::~AiAccessPanel() { copyButton.setLookAndFeel(nullptr); }

juce::String AiAccessPanel::getSetup(App app, const juce::File& executable)
{
    const auto path = executable.getFullPathName();
    if (app == App::other)
    {
        // The "mcpServers" form most MCP apps read from their settings.
        juce::DynamicObject::Ptr pitchnet = new juce::DynamicObject();
        pitchnet->setProperty("command", path);
        pitchnet->setProperty("args", juce::Array<juce::var>{McpBridge::kArgument});
        juce::DynamicObject::Ptr servers = new juce::DynamicObject();
        servers->setProperty("pitchnet", juce::var(pitchnet.get()));
        juce::DynamicObject::Ptr setup = new juce::DynamicObject();
        setup->setProperty("mcpServers", juce::var(servers.get()));
        return juce::JSON::toString(juce::var(setup.get()));
    }
    const juce::String add = app == App::claude ? "claude mcp add --scope user" : "codex mcp add";
    return "Connect to PitchNet, the vocal pitch editor on this computer, for me. "
           "Add its MCP server by running this command:\n\n"
           + add + " pitchnet -- \"" + path + "\" " + McpBridge::kArgument
           + "\n\nThen call its get_state tool to check that it works. If its tools only appear in a "
             "new session, tell me to start one.";
}

void AiAccessPanel::setAllowed(bool shouldBeAllowed)
{
    const bool changed = (allowed != shouldBeAllowed);
    allowed = shouldBeAllowed;
    rebuild();

    if (changed && allowSwitch != nullptr)
    {
        if (auto* handler = allowSwitch->getAccessibilityHandler())
            handler->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
    }
}

void AiAccessPanel::visibilityChanged()
{
    if (isVisible())
        copyButton.setButtonText(TR("ai.copy"));
}

void AiAccessPanel::focusFirstControl()
{
    if (allowSwitch != nullptr && allowSwitch->isShowing())
        allowSwitch->grabKeyboardFocus();
    else if (isShowing())
        grabKeyboardFocus();
}

void AiAccessPanel::selectApp(App newApp)
{
    const auto previous = app;
    app = newApp;
    rebuild();

    if (previous != app)
    {
        if (auto* prevBtn = appButtons[static_cast<size_t>(previous)].get())
            if (auto* handler = prevBtn->getAccessibilityHandler())
                handler->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
        if (auto* nextBtn = appButtons[static_cast<size_t>(app)].get())
            if (auto* handler = nextBtn->getAccessibilityHandler())
                handler->notifyAccessibilityEvent(juce::AccessibilityEvent::valueChanged);
    }
}

bool AiAccessPanel::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey && onClose)
    {
        onClose();
        return true;
    }

    // With a screen reader active, activate focused buttons on Space locally so it toggles
    // switches/buttons instead of leaking to the global Play/Pause transport shortcut.
    if (AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive() &&
        key.isKeyCode(juce::KeyPress::spaceKey) && !key.getModifiers().isAnyModifierKeyDown())
    {
        if (auto* button = dynamic_cast<juce::Button*>(juce::Component::getCurrentlyFocusedComponent());
            button != nullptr && isParentOf(button) && button->isEnabled())
            button->triggerClick();
        return true;
    }

    const auto modifiers = key.getModifiers();
    const bool isWindowClose = (modifiers.isAltDown() && key.isKeyCode(juce::KeyPress::F4Key))
                               || (modifiers.isCommandDown() && (key.isKeyCode('q') || key.isKeyCode('Q')
                                                                 || key.isKeyCode('w') || key.isKeyCode('W')));
    if (key.isKeyCode(juce::KeyPress::tabKey) || key.isKeyCode(juce::KeyPress::F6Key)
        || key.isKeyCode(juce::KeyPress::returnKey) || isWindowClose)
        return false;

    // Absorb unused keys and editor shortcuts (letters, Delete, Ctrl+Z/X, etc.)
    // so they do not edit notes behind the open AI Access panel.
    return true;
}

void AiAccessPanel::rebuild()
{
    texts.clear();
    stepNumbers.clear();
    const auto add = [this](const juce::String& text, float size, juce::Colour colour, bool bold,
                            juce::Rectangle<int> column) {
        juce::AttributedString string;
        string.setWordWrap(juce::AttributedString::byWord);
        string.setLineSpacing(2.0f);
        string.append(text, bold ? AppFont::getBoldFont(size) : AppFont::getFont(size), colour);
        Text item;
        item.layout.createLayout(string, static_cast<float>(column.getWidth()));
        const int height = juce::roundToInt(std::ceil(item.layout.getHeight()));
        item.bounds = column.withHeight(height).toFloat();
        texts.push_back(std::move(item));
        return height;
    };

    const juce::Rectangle<int> column(kPadding, 0, width - 2 * kPadding, 0);
    setTitle(TR("ai.title"));
    int y = 16;
    y += add(TR("ai.title"), 17.0f, kText, true, column.withY(y).withTrimmedRight(30));
    closeButton->setBounds(width - kPadding - 20, 11, 28, 28);
    closeButton->setTitle(TR("ai.close"));

    y += 14;
    constexpr int switchWidth = 36, switchHeight = 20;
    const int labelHeight = add(TR("ai.allow"), kTextSize, kText, false,
                                column.withY(y).withTrimmedRight(switchWidth + 12));
    allowSwitch->setBounds(column.getRight() - switchWidth, y + (labelHeight - switchHeight) / 2,
                           switchWidth, switchHeight);
    allowSwitch->setToggleState(allowed, juce::dontSendNotification);
    allowSwitch->setTitle(TR("ai.allow"));
    allowSwitch->setDescription(allowed ? juce::String() : TR("ai.explain"));
    y += labelHeight + 14;

    appStrip = setupBox = {};
    for (auto& button : appButtons)
        button->setVisible(allowed);
    copyButton.setVisible(allowed);

    if (!allowed)
        y += add(TR("ai.explain"), kSmallTextSize, kMuted, false, column.withY(y));
    else
    {
        appStrip = column.withY(y).withHeight(34);
        const juce::String names[] = {"Claude", "Codex", TR("ai.other")};
        const int buttonWidth = (appStrip.getWidth() - 14) / 3;
        for (size_t i = 0; i < appButtons.size(); ++i)
        {
            appButtons[i]->setButtonText(names[i]);
            appButtons[i]->setToggleState(static_cast<App>(i) == app, juce::dontSendNotification);
            appButtons[i]->setBounds(appStrip.getX() + 3 + static_cast<int>(i) * (buttonWidth + 4),
                                     appStrip.getY() + 3, buttonWidth, 28);
        }
        y = appStrip.getBottom() + 14;

        const auto step = column.withTrimmedLeft(30);
        const bool other = app == App::other;
        const auto openStepText = TR(other ? "ai.step_open_other" : app == App::claude ? "ai.step_open_claude"
                                                                                       : "ai.step_open_codex");
        const auto pasteOrSendText = TR(other ? "ai.step_paste" : "ai.step_send");
        stepNumbers.push_back({column.getX(), y});
        y += juce::jmax(20, add(openStepText,
                                kTextSize, kText, false, step.withY(y + 1)) + 1) + 12;

        stepNumbers.push_back({column.getX(), y});
        y += juce::jmax(20, add(pasteOrSendText, kTextSize, kText, false,
                                step.withY(y + 1)) + 1) + 8;
        constexpr int copyWidth = 78, copyHeight = 26;
        const auto preview = step.withTrimmedLeft(12).withTrimmedRight(copyWidth + 16);
        const int previewHeight = add(other ? juce::String("\"mcpServers\": { \"pitchnet\": ")
                                                  + juce::String::charToString(0x2026)
                                            : juce::String("Connect to PitchNet for me")
                                                  + juce::String::charToString(0x2026),
                                      kSmallTextSize, juce::Colour(0xFFD2D2D2), false, preview.withY(y + 9));
        setupBox = step.withY(y).withHeight(juce::jmax(copyHeight + 12, previewHeight + 18));
        texts.back().bounds.setY(static_cast<float>(setupBox.getCentreY()) - 0.5f * static_cast<float>(previewHeight));
        copyButton.setBounds(setupBox.getRight() - copyWidth - 7, setupBox.getCentreY() - copyHeight / 2,
                             copyWidth, copyHeight);
        copyButton.setButtonText(TR("ai.copy"));
        // Expose the painted setup steps to screen readers via the Copy button.
        copyButton.setDescription(openStepText + " " + pasteOrSendText + " "
                                  + TR("ai.step_ask") + " " + TR("ai.example"));
        y = setupBox.getBottom() + 12;

        stepNumbers.push_back({column.getX(), y});
        y += add(TR("ai.step_ask"), kTextSize, kText, false, step.withY(y + 1)) + 3;
        y += add(TR("ai.example"), kSmallTextSize, kMuted, false, step.withY(y + 1)) + 1;
    }

    preferredHeight = y + 18;
    repaint();
    if (onHeightChanged)
        onHeightChanged();
}

void AiAccessPanel::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    g.setColour(kGround);
    g.fillRoundedRectangle(bounds, 10.0f);
    g.setColour(kOutline);
    g.drawRoundedRectangle(bounds.reduced(0.5f), 10.0f, 1.0f);
    g.setColour(kInset);
    g.fillRoundedRectangle(appStrip.toFloat(), 7.0f);
    g.fillRoundedRectangle(setupBox.toFloat(), 7.0f);

    g.setFont(AppFont::getFont(13.0f));
    for (size_t i = 0; i < stepNumbers.size(); ++i)
    {
        const juce::Rectangle<int> circle(stepNumbers[i].x, stepNumbers[i].y, 20, 20);
        g.setColour(kRaised);
        g.fillEllipse(circle.toFloat());
        g.setColour(kText);
        g.drawText(juce::String(static_cast<int>(i) + 1), circle, juce::Justification::centred, false);
    }
    for (const auto& text : texts)
        text.layout.draw(g, text.bounds);
}
