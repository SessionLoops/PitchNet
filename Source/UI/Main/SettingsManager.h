#pragma once

#include "../../Audio/PitchDetectorType.h"
#include "../../Audio/SynthesisEngineType.h"
#include "../../Audio/Vocoder.h"
#include "../../JuceHeader.h"
#include "ExportHelper.h"
#include "../../Utils/PlatformPaths.h"
#include <functional>

/**
 * Manages application settings and configuration persistence.
 */
class SettingsManager
{
public:
  SettingsManager();
  ~SettingsManager() = default;

  void setVocoder(Vocoder *v) { vocoder = v; }

  void loadSettings();
  void applySettings();
  // Resolved, not raw: with nothing stored this is getDefaultDevice(), so the
  // standalone, the plug-in editor and background ARA analysis all start on
  // the GPU without anyone having to open the Settings dialog first.
  juce::String getDevice() const;
  void setDevice(const juce::String &d)
  {
    device = d;
    hasStoredDeviceSetting = true;
  }
  bool hasStoredDevice() const { return hasStoredDeviceSetting; }
  // The execution device to use until the user picks one: the build's GPU
  // provider when it has hardware to run on, otherwise CPU.
  static juce::String getDefaultDevice();
  int getThreads() const { return threads; }
  void setThreads(int t) { threads = t; }
  PitchDetectorType getPitchDetectorType() const { return pitchDetectorType; }
  void setPitchDetectorType(PitchDetectorType t) { pitchDetectorType = t; }
  SynthesisEngineType getSynthesisEngineType() const { return synthesisEngineType; }
  void setSynthesisEngineType(SynthesisEngineType t) { synthesisEngineType = t; }
  // Resolved, not raw: with nothing stored this is the provider's default
  // device, which is not always device 0 (see GpuDeviceList).
  int getGPUDeviceId() const;
  void setGPUDeviceId(int id)
  {
    gpuDeviceId = id;
    hasStoredGpuDeviceIdSetting = true;
  }
  bool hasStoredGpuDeviceId() const { return hasStoredGpuDeviceIdSetting; }
  // Core ML compute units for the vocoder (macOS); Auto unless picked.
  Vocoder::AppleComputeMode getAppleComputeMode() const { return appleComputeMode; }
  void setAppleComputeMode(Vocoder::AppleComputeMode mode) { appleComputeMode = mode; }
  juce::String getLanguage() const { return language; }
  void setLanguage(const juce::String &lang) { language = lang; }

  // Config (config.json - window state, last file)
  void loadConfig();
  void saveConfig();
  void setLastFilePath(const juce::File &file) { lastFilePath = file; }
  juce::File getLastFilePath() const { return lastFilePath; }
  void setRecentFiles(const juce::StringArray &files) { recentFiles = files; }
  const juce::StringArray &getRecentFiles() const { return recentFiles; }
  void setWindowSize(int w, int h)
  {
    windowWidth = w;
    windowHeight = h;
  }
  int getWindowWidth() const { return windowWidth; }
  int getWindowHeight() const { return windowHeight; }
  bool getFollowSystemAudioOutput() const { return followSystemAudioOutput; }
  void setFollowSystemAudioOutput(bool follow)
  {
    followSystemAudioOutput = follow;
  }
  juce::String getPreferredAudioOutputDevice() const
  {
    return preferredAudioOutputDevice;
  }
  void setPreferredAudioOutputDevice(const juce::String &name)
  {
    preferredAudioOutputDevice = name;
  }
  // Serialised juce::AudioDeviceManager state (device type, device names,
  // sample rate, buffer size). Restored at launch so the standalone app comes
  // back on the device the user picked, not the platform default.
  juce::String getAudioDeviceState() const { return audioDeviceState; }
  void setAudioDeviceState(const juce::String &xml) { audioDeviceState = xml; }
  juce::String getSkippedUpdateVersion() const { return skippedUpdateVersion; }
  void setSkippedUpdateVersion(const juce::String &version)
  {
    skippedUpdateVersion = version;
  }
  double getUiBrightnessPercent() const { return uiBrightnessPercent; }
  void setUiBrightnessPercent(double percent)
  {
    uiBrightnessPercent = juce::jlimit(75.0, 200.0, percent);
  }
  bool getShowBreathsAndSibilance() const { return showBreathsAndSibilance; }
  void setNoiseVisibility(bool show) { showBreathsAndSibilance = show; }
  bool getShowChordTrack() const { return showChordTrack; }
  void setChordTrackVisibility(bool show) { showChordTrack = show; }
  bool getLiveAuditionEnabled() const { return liveAuditionEnabled; }
  void setLiveAuditionEnabled(bool enabled) { liveAuditionEnabled = enabled; }
  // Live Audition for polyphonic takes, on by default; each kind of take
  // keeps its own on/off.
  bool getLiveAuditionPolyphonicEnabled() const { return liveAuditionPolyphonicEnabled; }
  void setLiveAuditionPolyphonicEnabled(bool enabled) { liveAuditionPolyphonicEnabled = enabled; }
  bool getFollowPlayback() const { return followPlayback; }
  void setFollowPlayback(bool follow) { followPlayback = follow; }
  // Whether AI apps may connect (Mcp/AppConnection); off until the user asks.
  bool getAiAccessAllowed() const { return aiAccessAllowed; }
  void setAiAccessAllowed(bool allowed) { aiAccessAllowed = allowed; }

  const std::optional<ExportHelper::ExportSettings> &getExportSettings() const
  {
    return exportSettings;
  }
  void setExportSettings(const ExportHelper::ExportSettings &settings)
  {
    exportSettings = settings;
  }

  // View settings
  bool getOverviewVisible() const { return overviewVisible; }
  void setOverviewVisible(bool visible) { overviewVisible = visible; }
  // ARA editor: Track mode (whole track) vs Clip mode (selected clip's source).
  bool getTrackViewMode() const { return trackViewMode; }
  void setTrackViewMode(bool track) { trackViewMode = track; }
  // Track list: colour rows with the DAW's track colour, or the default.
  bool getUseDawTrackColour() const { return useDawTrackColour; }
  void setUseDawTrackColour(bool use) { useDawTrackColour = use; }
  void setShowDeltaPitch(bool show) { showDeltaPitch = show; }
  void setShowBasePitch(bool show) { showBasePitch = show; }
  void setShowSegmentsDebug(bool show) { showSegmentsDebug = show; }
  void setShowGameValuesDebug(bool show) { showGameValuesDebug = show; }
  void setShowNoteFramesDebug(bool show) { showNoteFramesDebug = show; }
  void setShowUvInterpolationDebug(bool show) { showUvInterpolationDebug = show; }
  void setShowActualF0Debug(bool show) { showActualF0Debug = show; }
  void setShowCleanedF0Debug(bool show) { showCleanedF0Debug = show; }
  void setShowVocoderF0Debug(bool show) { showVocoderF0Debug = show; }
  bool getShowDeltaPitch() const { return showDeltaPitch; }
  bool getShowBasePitch() const { return showBasePitch; }
  bool getShowSegmentsDebug() const { return showSegmentsDebug; }
  bool getShowGameValuesDebug() const { return showGameValuesDebug; }
  bool getShowNoteFramesDebug() const { return showNoteFramesDebug; }
  bool getShowUvInterpolationDebug() const { return showUvInterpolationDebug; }
  bool getShowActualF0Debug() const { return showActualF0Debug; }
  bool getShowCleanedF0Debug() const { return showCleanedF0Debug; }
  bool getShowVocoderF0Debug() const { return showVocoderF0Debug; }

  // Callbacks
  std::function<void()> onSettingsChanged;

private:
  static juce::File getSettingsFile();
  static juce::File getConfigFile();

  Vocoder *vocoder = nullptr;

  // Settings
  juce::String device = "CPU";
  bool hasStoredDeviceSetting = false;
  int threads = 0;
  PitchDetectorType pitchDetectorType = PitchDetectorType::AstraF0;
  SynthesisEngineType synthesisEngineType = defaultSynthesisEngineType();
  int gpuDeviceId = 0;
  bool hasStoredGpuDeviceIdSetting = false;
  Vocoder::AppleComputeMode appleComputeMode = Vocoder::AppleComputeMode::Auto;
  // "auto" follows the system language until the user picks one.
  juce::String language = "auto";

  // Config
  std::optional<ExportHelper::ExportSettings> exportSettings;
  juce::File lastFilePath;
  juce::StringArray recentFiles;
  int windowWidth = 1000;
  int windowHeight = 628;
  bool overviewVisible = false;
  // ARA starts in Track mode unless the user saved a different preference.
  bool trackViewMode = true;
  bool useDawTrackColour = true;
  bool showDeltaPitch = true;
  bool showBasePitch = false;
  bool showSegmentsDebug = false;
  bool showGameValuesDebug = false;
  bool showNoteFramesDebug = false;
  bool showUvInterpolationDebug = false;
  bool showActualF0Debug = false;
  bool showCleanedF0Debug = false;
  bool showVocoderF0Debug = false;
  bool followSystemAudioOutput = true;
  juce::String preferredAudioOutputDevice;
  juce::String audioDeviceState;
  juce::String skippedUpdateVersion;
  double uiBrightnessPercent = 100.0;
  bool showBreathsAndSibilance = true;
  bool showChordTrack = true;
  bool liveAuditionEnabled = false;
  bool liveAuditionPolyphonicEnabled = true;
  bool followPlayback = true;
  bool aiAccessAllowed = false;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SettingsManager)
};
