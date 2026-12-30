#include "ScaleSelectionControl.h"
#include "Accessibility/ScreenReaderAnnouncer.h"
#include "Components/PitchPopupMenu.h"
#include "../Utils/Localization.h"
#include <array>

namespace
{
struct ScaleModeOption
{
    ScaleMode mode;
    const char* labelKey; // looked up in the string table, not shown as-is
};

constexpr std::array<const char*, 12> kRootLabels {{
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
}};

constexpr std::array<ScaleModeOption, 14> kModeOptions {{
    { ScaleMode::Major, "scale.major" },
    { ScaleMode::Minor, "scale.minor" },
    { ScaleMode::Blues, "scale.blues" },
    { ScaleMode::Dorian, "scale.dorian" },
    { ScaleMode::HarmonicMinor, "scale.harmonic_minor" },
    { ScaleMode::Locrian, "scale.locrian" },
    { ScaleMode::Lydian, "scale.lydian" },
    { ScaleMode::MajorPentatonic, "scale.major_pentatonic" },
    { ScaleMode::MelodicMinor, "scale.melodic_minor" },
    { ScaleMode::MinorPentatonic, "scale.minor_pentatonic" },
    { ScaleMode::Mixolydian, "scale.mixolydian" },
    { ScaleMode::Phrygian, "scale.phrygian" },
    { ScaleMode::PhrygianDominant, "scale.phrygian_dominant" },
    { ScaleMode::WholeTone, "scale.whole_tone" }
}};

juce::String rootLabel(int root)
{
    return root >= 0 && root < static_cast<int>(kRootLabels.size())
        ? kRootLabels[static_cast<size_t>(root)]
        : "C";
}

juce::String modeLabel(ScaleMode mode)
{
    for (const auto& option : kModeOptions)
        if (option.mode == mode)
            return TR(option.labelKey);
    return TR("scale.major");
}

}

ScaleSelectionControl::ScaleSelectionControl()
{
    setButtonText(rootLabel(0) + " " + modeLabel(ScaleMode::Major));
    onClick = [this] { showPopup(); };
}

void ScaleSelectionControl::setProject(Project* projectToUse)
{
    project = projectToUse;
    refreshLabel();
    setEnabled(project != nullptr);
}

void ScaleSelectionControl::showPopup()
{
    if (project == nullptr)
        return;

    refreshLabel();
    constexpr int rootMenuBaseId = 7000;
    constexpr int modeMenuBaseId = 7100;

    juce::PopupMenu rootMenu;
    juce::PopupMenu modeMenu;
    juce::PopupMenu menu;
    auto* lookAndFeel = &pitchPopupMenu::getLookAndFeel();
    rootMenu.setLookAndFeel(lookAndFeel);
    modeMenu.setLookAndFeel(lookAndFeel);
    menu.setLookAndFeel(lookAndFeel);

    const int selectedRoot = projectKeyScope ? project->getProjectKeyRoot() : project->getScaleRootNote();
    for (int i = 0; i < static_cast<int>(kRootLabels.size()); ++i)
    {
        const juce::String label = kRootLabels[static_cast<size_t>(i)];
        auto hoverCallback =
            [safeThis = juce::Component::SafePointer<ScaleSelectionControl>(this), i]()
            {
                if (safeThis != nullptr)
                    safeThis->previewScaleRoot(i);
            };
        rootMenu.addCustomItem(
            rootMenuBaseId + i + 1,
            std::make_unique<pitchPopupMenu::MenuItemComponent>(
                label, selectedRoot == i, std::move(hoverCallback)),
            nullptr, label);
    }

    ScaleMode selectedMode = projectKeyScope ? project->getProjectKeyMode() : project->getPreferredScaleMode();
    if (selectedMode == ScaleMode::None || selectedMode == ScaleMode::Chromatic)
        selectedMode = ScaleMode::Major;
    for (size_t i = 0; i < kModeOptions.size(); ++i)
    {
        const auto mode = kModeOptions[i].mode;
        const juce::String label = TR(kModeOptions[i].labelKey);
        auto hoverCallback =
            [safeThis = juce::Component::SafePointer<ScaleSelectionControl>(this), mode]()
            {
                if (safeThis != nullptr)
                    safeThis->previewScaleMode(mode);
            };
        modeMenu.addCustomItem(
            modeMenuBaseId + static_cast<int>(i),
            std::make_unique<pitchPopupMenu::MenuItemComponent>(
                label, selectedMode == mode, std::move(hoverCallback)),
            nullptr, label);
    }

    if (!projectKeyScope) {
        menu.addItem(7200, TR("scale.use_project_key"), true, project->getUseProjectKey());
        menu.addSeparator();
    }
    menu.addSubMenu(TR("scale.root"), rootMenu);
    menu.addSubMenu(TR("scale.mode"), modeMenu);
    menu.showMenuAsync(
        juce::PopupMenu::Options()
            .withTargetComponent(this)
            .withMinimumWidth(getWidth()),
        [safeThis = juce::Component::SafePointer<ScaleSelectionControl>(this)](int result)
        {
            if (safeThis == nullptr)
                return;

            safeThis->previewScaleRoot(std::nullopt);
            safeThis->previewScaleMode(std::nullopt);

            auto announceScale = [safeThis](bool cancelled)
            {
                if (!AccessibilityUI::ScreenReaderAnnouncer::isScreenReaderActive())
                    return;
                const auto label = safeThis->getTitle().isNotEmpty()
                                       ? safeThis->getTitle()
                                       : safeThis->getButtonText();
                auto msg = cancelled ? (TR("dialog.cancel") + ", " + label) : label;
                if (!cancelled && safeThis->getSpeechHint)
                    if (const auto hint = safeThis->getSpeechHint(); hint.isNotEmpty())
                        msg += ". " + hint;
                AccessibilityUI::ScreenReaderAnnouncer::announce(*safeThis, msg);
            };

            if (result == 0)
            {
                announceScale(true);
                return;
            }

            constexpr int rootMenuBaseId = 7000;
            constexpr int modeMenuBaseId = 7100;
            if (result == 7200 && safeThis->project && !safeThis->projectKeyScope) {
                safeThis->project->setUseProjectKey(true);
                safeThis->refreshLabel();
                if (safeThis->onScaleRootChanged)
                    safeThis->onScaleRootChanged(safeThis->project->getScaleRootNote());
                if (safeThis->onScaleModeChanged)
                    safeThis->onScaleModeChanged(safeThis->project->getPreferredScaleMode());
                announceScale(false);
                return;
            }
            const int rootIndex = result - rootMenuBaseId;
            if (rootIndex >= 1 &&
                rootIndex <= static_cast<int>(kRootLabels.size()))
            {
                safeThis->setScaleRoot(rootIndex - 1);
                announceScale(false);
                return;
            }

            const int modeIndex = result - modeMenuBaseId;
            if (modeIndex >= 0 &&
                modeIndex < static_cast<int>(kModeOptions.size()))
            {
                safeThis->setScaleMode(
                    kModeOptions[static_cast<size_t>(modeIndex)].mode);
                announceScale(false);
            }
        });
}

void ScaleSelectionControl::refreshLocalisedText()
{
    refreshLabel();
}

void ScaleSelectionControl::refreshLabel()
{
    const int root = project != nullptr ? (projectKeyScope ? project->getProjectKeyRoot() : project->getScaleRootNote()) : 0;
    ScaleMode mode =
        project != nullptr ? (projectKeyScope ? project->getProjectKeyMode() : project->getPreferredScaleMode()) : ScaleMode::Major;
    if (mode == ScaleMode::None || mode == ScaleMode::Chromatic)
        mode = ScaleMode::Major;
    const auto text = rootLabel(root) + " " + modeLabel(mode);
    if (getButtonText() == text)
        return;

    setButtonText(text);
    if (onPreferredWidthChanged)
        onPreferredWidthChanged();
}

int ScaleSelectionControl::getPreferredWidth() const
{
    constexpr int minimumWidth = 92;
    constexpr int horizontalPadding = 20;
    const int textWidth = juce::GlyphArrangement::getStringWidthInt(
        AppFont::getFont(13.0f), getButtonText());
    return juce::jmax(minimumWidth, textWidth + horizontalPadding);
}

void ScaleSelectionControl::setScaleRoot(int rootNote)
{
    if (project == nullptr)
        return;
    const int normalized = juce::jlimit(0, 11, rootNote);
    if (projectKeyScope)
        project->setProjectKey(normalized, project->getProjectKeyMode());
    else {
        project->setUseProjectKey(false);
        project->setScaleRootNote(normalized);
    }
    refreshLabel();
    if (onScaleRootChanged)
        onScaleRootChanged(normalized);
}

void ScaleSelectionControl::setScaleMode(ScaleMode mode)
{
    if (project == nullptr)
        return;
    if (mode == ScaleMode::None || mode == ScaleMode::Chromatic)
        mode = ScaleMode::Major;

    if (projectKeyScope)
        project->setProjectKey(project->getProjectKeyRoot(), mode);
    else {
        project->setUseProjectKey(false);
        project->setPreferredScaleMode(mode);
    }
    if (onScaleModeChanged)
        onScaleModeChanged(mode);
    refreshLabel();
}

void ScaleSelectionControl::previewScaleRoot(std::optional<int> rootNote)
{
    if (onScaleRootPreviewChanged)
        onScaleRootPreviewChanged(rootNote);
}

void ScaleSelectionControl::previewScaleMode(std::optional<ScaleMode> mode)
{
    if (onScaleModePreviewChanged)
        onScaleModePreviewChanged(mode);
}
