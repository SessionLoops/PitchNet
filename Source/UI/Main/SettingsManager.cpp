#include "SettingsManager.h"
#include "../../Utils/NavigationShortcuts.h"
#include "../../Utils/AppLogger.h"
#include "../GpuDeviceList.h"

namespace
{
// Older builds wrote "device" on every config save, chosen or not, so a bare
// "CPU" with no "deviceChosen" mark is almost always the old built-in default rather
// than a choice - and honouring it would pin every existing Windows user to
// the CPU. Anything else, or a file that marks the choice as made, stands.
bool isDeviceChoice(const juce::String &storedDevice, bool markedAsChosen)
{
  return markedAsChosen || storedDevice != "CPU";
}
} // namespace

SettingsManager::SettingsManager()
{
  loadSettings();
  loadConfig();
}

juce::String SettingsManager::getDefaultDevice()
{
  // Probing the provider and adapters is not free, and the answer does not
  // change while the process runs.
  static const juce::String defaultDevice = []() -> juce::String
  {
#if defined(_WIN32) && defined(USE_DIRECTML)
    if (GpuDeviceList::hasGpuInference())
      return "DirectML";
#elif JUCE_LINUX && defined(USE_CUDA)
    if (GpuDeviceList::hasGpuInference())
      return "CUDA";
#endif
    return "CPU";
  }();
  return defaultDevice;
}

juce::String SettingsManager::getDevice() const
{
  return hasStoredDeviceSetting ? device : getDefaultDevice();
}

juce::File SettingsManager::getSettingsFile()
{
  return juce::File::getSpecialLocation(
             juce::File::userApplicationDataDirectory)
      .getChildFile("PitchNet")
      .getChildFile("settings.xml");
}

juce::File SettingsManager::getConfigFile()
{
  return PlatformPaths::getConfigFile("config.json");
}

void SettingsManager::loadSettings()
{
  auto configFile = getConfigFile();
  if (configFile.existsAsFile())
    return;

  auto settingsFile = getSettingsFile();
  if (!settingsFile.existsAsFile())
    return;

  auto xml = juce::XmlDocument::parse(settingsFile);
  if (xml == nullptr)
    return;

  if (xml->hasAttribute("device"))
  {
    const auto storedDevice = xml->getStringAttribute("device", device);
    if (isDeviceChoice(storedDevice, false))
    {
      device = storedDevice;
      hasStoredDeviceSetting = true;
    }
  }
  threads = xml->getIntAttribute("threads", threads);

#if JUCE_DEBUG
  // The detector can only be chosen in debug builds (the General settings tab
  // is hidden in release), so a stored value in a release build is just an
  // old default and must not override the current one.
  juce::String pitchDetectorStr = xml->getStringAttribute(
      "pitchDetector", pitchDetectorTypeToString(pitchDetectorType));
  pitchDetectorType = stringToPitchDetectorType(pitchDetectorStr);
#endif

  juce::String synthesisEngineStr = xml->getStringAttribute(
      "synthesisEngine", synthesisEngineTypeToString(synthesisEngineType));
  synthesisEngineType = synthesisEngineTypeForSavedPreference(
      stringToSynthesisEngineType(synthesisEngineStr));

  // An id in the old settings file predates the "chosen" mark, so it may be
  // just the old default written back; follow the current default instead.
  language = xml->getStringAttribute("language", language);

  saveConfig();
}

int SettingsManager::getGPUDeviceId() const
{
  // Until the user picks a device, follow the provider's own default. Doing it
  // here rather than at load time keeps it correct when the execution device
  // changes, and keeps "unset" out of the config file.
  if (hasStoredGpuDeviceIdSetting)
    return gpuDeviceId;

  return GpuDeviceList::getDefaultDeviceIndex(getDevice());
}

void SettingsManager::applySettings()
{
  loadConfig();

  if (vocoder)
  {
    // Rebuilding the session is slow and blocks the caller, which includes
    // every plugin editor open; only do it when the device actually changed.
    const bool deviceChanged =
        vocoder->getExecutionDevice() != getDevice() ||
        vocoder->getExecutionDeviceId() != getGPUDeviceId();
    vocoder->setExecutionDevice(getDevice());
    vocoder->setExecutionDeviceId(getGPUDeviceId());
#if __APPLE__
    // The Core ML vocoder ignores the execution device; its compute units are
    // a setting of their own.
    const bool computeModeChanged = vocoder->setAppleComputeMode(appleComputeMode);
#else
    vocoder->setAppleComputeMode(appleComputeMode);
    const bool computeModeChanged = false;
#endif
    if ((deviceChanged || computeModeChanged) && vocoder->isLoaded())
      vocoder->reloadModel();
    vocoder->loadModelAhead(PlatformPaths::getVocoderModelFile());
  }

  if (onSettingsChanged)
    onSettingsChanged();
}

void SettingsManager::loadConfig()
{
  auto configFile = getConfigFile();

  if (configFile.existsAsFile())
  {
    auto configText = configFile.loadFileAsString();
    auto config = juce::JSON::parse(configText);

    if (config.isObject())
    {
      auto configObj = config.getDynamicObject();
      if (configObj)
      {
        if (configObj->hasProperty("device"))
        {
          const auto storedDevice =
              configObj->getProperty("device").toString();
          if (isDeviceChoice(
                  storedDevice,
                  static_cast<bool>(configObj->getProperty("deviceChosen"))))
          {
            device = storedDevice;
            hasStoredDeviceSetting = true;
          }
        }

        if (configObj->hasProperty("threads"))
          threads = static_cast<int>(configObj->getProperty("threads"));

#if JUCE_DEBUG
        // Release builds ignore the stored detector: users cannot choose it
        // there, so it is only ever an old default (e.g. "FCPE").
        if (configObj->hasProperty("pitchDetector"))
        {
          auto pitchDetectorStr =
              configObj->getProperty("pitchDetector").toString();
          pitchDetectorType = stringToPitchDetectorType(pitchDetectorStr);
        }
#endif

        if (configObj->hasProperty("synthesisEngine"))
        {
          auto synthesisEngineStr =
              configObj->getProperty("synthesisEngine").toString();
          synthesisEngineType = synthesisEngineTypeForSavedPreference(
              stringToSynthesisEngineType(synthesisEngineStr));
        }

        // Older builds' Settings dialog wrote the device id back whenever it
        // saved, pinning whatever the default was then (for DirectML, the
        // last adapter - the integrated GPU on many desktops). Only an id
        // marked as chosen stands; anything else follows the current default.
        if (configObj->hasProperty("gpuDeviceId") &&
            static_cast<bool>(configObj->getProperty("gpuDeviceIdChosen")))
        {
          gpuDeviceId = static_cast<int>(configObj->getProperty("gpuDeviceId"));
          hasStoredGpuDeviceIdSetting = true;
        }

        if (configObj->hasProperty("language"))
          language = configObj->getProperty("language").toString();

        if (configObj->hasProperty("vocoderComputeUnits"))
          appleComputeMode = Vocoder::stringToAppleComputeMode(
              configObj->getProperty("vocoderComputeUnits").toString());

        if (auto *savedExport = configObj->getProperty("exportSettings").getDynamicObject())
        {
          ExportHelper::ExportSettings settings;
          const auto format = savedExport->getProperty("format").toString();
          if (format == "flac")
            settings.format = ExportHelper::ExportFormat::flac;
          else if (format == "aiff")
            settings.format = ExportHelper::ExportFormat::aiff;
          else if (format == "ogg")
            settings.format = ExportHelper::ExportFormat::ogg;

          const int sampleRate = static_cast<int>(savedExport->getProperty("sampleRate"));
          if (sampleRate == 22050 || sampleRate == 32000 ||
              sampleRate == 44100 || sampleRate == 48000)
            settings.sampleRate = sampleRate;
          const int bitDepth = static_cast<int>(savedExport->getProperty("bitDepth"));
          if (bitDepth == 16 || bitDepth == 24 || bitDepth == 32)
            settings.bitsPerSample = bitDepth;
          const int channels = static_cast<int>(savedExport->getProperty("channels"));
          if (channels == 1 || channels == 2)
            settings.channels = channels;
          exportSettings = settings;
        }

        auto lastFile = configObj->getProperty("lastFile").toString();
        if (lastFile.isNotEmpty())
          lastFilePath = juce::File(lastFile);

        if (configObj->hasProperty("recentFiles"))
        {
          auto recentVar = configObj->getProperty("recentFiles");
          if (recentVar.isArray())
          {
            recentFiles.clear();
            for (int i = 0; i < recentVar.size(); ++i)
            {
              auto path = recentVar[i].toString();
              if (path.isNotEmpty())
                recentFiles.add(path);
            }
          }
        }

        if (configObj->hasProperty("windowWidth"))
          windowWidth = static_cast<int>(configObj->getProperty("windowWidth"));
        if (configObj->hasProperty("windowHeight"))
          windowHeight =
              static_cast<int>(configObj->getProperty("windowHeight"));
        if (configObj->hasProperty("showDeltaPitch"))
          showDeltaPitch =
              static_cast<bool>(configObj->getProperty("showDeltaPitch"));
        if (configObj->hasProperty("showBasePitch"))
          showBasePitch =
              static_cast<bool>(configObj->getProperty("showBasePitch"));
        if (configObj->hasProperty("showSegmentsDebug"))
          showSegmentsDebug =
              static_cast<bool>(configObj->getProperty("showSegmentsDebug"));
        if (configObj->hasProperty("showGameValuesDebug"))
          showGameValuesDebug =
              static_cast<bool>(configObj->getProperty("showGameValuesDebug"));
        // Backward compatibility: read old key name
        else if (configObj->hasProperty("showSomeValuesDebug"))
          showGameValuesDebug =
              static_cast<bool>(configObj->getProperty("showSomeValuesDebug"));
        if (configObj->hasProperty("showNoteFramesDebug"))
          showNoteFramesDebug =
              static_cast<bool>(configObj->getProperty("showNoteFramesDebug"));
        if (configObj->hasProperty("showUvInterpolationDebug"))
          showUvInterpolationDebug =
              static_cast<bool>(configObj->getProperty("showUvInterpolationDebug"));
        if (configObj->hasProperty("showActualF0Debug"))
          showActualF0Debug =
              static_cast<bool>(configObj->getProperty("showActualF0Debug"));
        if (configObj->hasProperty("showCleanedF0Debug"))
          showCleanedF0Debug =
              static_cast<bool>(configObj->getProperty("showCleanedF0Debug"));
        if (configObj->hasProperty("showVocoderF0Debug"))
          showVocoderF0Debug =
              static_cast<bool>(configObj->getProperty("showVocoderF0Debug"));
        if (configObj->hasProperty("followSystemAudioOutput"))
          followSystemAudioOutput =
              static_cast<bool>(configObj->getProperty("followSystemAudioOutput"));
        if (configObj->hasProperty("preferredAudioOutputDevice"))
          preferredAudioOutputDevice =
              configObj->getProperty("preferredAudioOutputDevice").toString();
        if (configObj->hasProperty("audioDeviceState"))
          audioDeviceState =
              configObj->getProperty("audioDeviceState").toString();
        if (configObj->hasProperty("skippedUpdateVersion"))
          skippedUpdateVersion =
              configObj->getProperty("skippedUpdateVersion").toString();
        if (configObj->hasProperty("uiBrightnessPercent"))
          uiBrightnessPercent = juce::jlimit(
              75.0, 200.0,
              static_cast<double>(configObj->getProperty("uiBrightnessPercent")));
        if (configObj->hasProperty("showBreathsAndSibilance"))
          showBreathsAndSibilance =
              static_cast<bool>(configObj->getProperty("showBreathsAndSibilance"));
        else
          showBreathsAndSibilance =
              static_cast<bool>(config.getProperty("showBreaths", true)) &&
              static_cast<bool>(config.getProperty("showSibilance", true));
        if (configObj->hasProperty("showChordTrack"))
          showChordTrack = static_cast<bool>(configObj->getProperty("showChordTrack"));
        NavigationShortcuts::savedSetsFromVar(
            configObj->getProperty("shortcutSets"));
        // Absent once every key is back on its default.
        NavigationShortcuts::setKeyMappings(
            configObj->getProperty("keyMappings").toString());
        if (configObj->hasProperty("navigationShortcuts"))
          NavigationShortcuts::set(NavigationShortcuts::fromVar(
              configObj->getProperty("navigationShortcuts")));
        if (configObj->hasProperty("overviewVisible"))
          overviewVisible =
              static_cast<bool>(configObj->getProperty("overviewVisible"));
        if (configObj->hasProperty("trackViewMode"))
          trackViewMode =
              static_cast<bool>(configObj->getProperty("trackViewMode"));
        if (configObj->hasProperty("useDawTrackColour"))
          useDawTrackColour =
              static_cast<bool>(configObj->getProperty("useDawTrackColour"));
        if (configObj->hasProperty("liveAuditionEnabled"))
          liveAuditionEnabled =
              static_cast<bool>(configObj->getProperty("liveAuditionEnabled"));
        if (configObj->hasProperty("liveAuditionPolyphonicEnabled"))
          liveAuditionPolyphonicEnabled = static_cast<bool>(
              configObj->getProperty("liveAuditionPolyphonicEnabled"));
        if (configObj->hasProperty("followPlayback"))
          followPlayback =
              static_cast<bool>(configObj->getProperty("followPlayback"));
        if (configObj->hasProperty("aiAccessAllowed"))
          aiAccessAllowed =
              static_cast<bool>(configObj->getProperty("aiAccessAllowed"));
      }
    }
  }
}

void SettingsManager::saveConfig()
{
  auto configFile = getConfigFile();

  juce::DynamicObject::Ptr config = new juce::DynamicObject();

  // Only a device the user picked is written. Saving an unrelated setting
  // must not freeze today's default into the file.
  if (hasStoredDeviceSetting)
  {
    config->setProperty("device", device);
    config->setProperty("deviceChosen", true);
  }
  config->setProperty("threads", threads);
  config->setProperty("pitchDetector",
                      pitchDetectorTypeToString(pitchDetectorType));
  config->setProperty("synthesisEngine",
                      synthesisEngineTypeToString(synthesisEngineType));
  if (hasStoredGpuDeviceIdSetting)
  {
    config->setProperty("gpuDeviceId", gpuDeviceId);
    config->setProperty("gpuDeviceIdChosen", true);
  }
  config->setProperty("language", language);
  config->setProperty("vocoderComputeUnits",
                      Vocoder::appleComputeModeToString(appleComputeMode));

  if (lastFilePath.existsAsFile())
    config->setProperty("lastFile", lastFilePath.getFullPathName());

  if (!recentFiles.isEmpty())
  {
    juce::Array<juce::var> recentArray;
    for (const auto &path : recentFiles)
      recentArray.add(path);
    config->setProperty("recentFiles", recentArray);
  }

  config->setProperty("windowWidth", windowWidth);
  config->setProperty("windowHeight", windowHeight);
  config->setProperty("overviewVisible", overviewVisible);
  config->setProperty("trackViewMode", trackViewMode);
  config->setProperty("useDawTrackColour", useDawTrackColour);
  config->setProperty("showDeltaPitch", showDeltaPitch);
  config->setProperty("showBasePitch", showBasePitch);
  config->setProperty("showSegmentsDebug", showSegmentsDebug);
  config->setProperty("showGameValuesDebug", showGameValuesDebug);
  config->setProperty("showNoteFramesDebug", showNoteFramesDebug);
  config->setProperty("showUvInterpolationDebug", showUvInterpolationDebug);
  config->setProperty("showActualF0Debug", showActualF0Debug);
  config->setProperty("showCleanedF0Debug", showCleanedF0Debug);
  config->setProperty("showVocoderF0Debug", showVocoderF0Debug);
  config->setProperty("followSystemAudioOutput", followSystemAudioOutput);
  config->setProperty("preferredAudioOutputDevice", preferredAudioOutputDevice);
  config->setProperty("audioDeviceState", audioDeviceState);
  config->setProperty("skippedUpdateVersion", skippedUpdateVersion);
  config->setProperty("uiBrightnessPercent", uiBrightnessPercent);
  config->setProperty("showBreathsAndSibilance", showBreathsAndSibilance);
  config->setProperty("showChordTrack", showChordTrack);
  config->setProperty("shortcutSets", NavigationShortcuts::savedSetsToVar());
  if (NavigationShortcuts::getKeyMappings().isNotEmpty())
    config->setProperty("keyMappings", NavigationShortcuts::getKeyMappings());
  config->setProperty("navigationShortcuts",
                      NavigationShortcuts::toVar(NavigationShortcuts::get()));
  config->setProperty("liveAuditionEnabled", liveAuditionEnabled);
  config->setProperty("liveAuditionPolyphonicEnabled", liveAuditionPolyphonicEnabled);
  config->setProperty("followPlayback", followPlayback);
  config->setProperty("aiAccessAllowed", aiAccessAllowed);

  if (exportSettings)
  {
    juce::DynamicObject::Ptr savedExport = new juce::DynamicObject();
    savedExport->setProperty("format", ExportHelper::getFormatExtension(exportSettings->format));
    savedExport->setProperty("sampleRate", exportSettings->sampleRate);
    savedExport->setProperty("bitDepth", exportSettings->bitsPerSample);
    savedExport->setProperty("channels", exportSettings->channels);
    config->setProperty("exportSettings", juce::var(savedExport.get()));
  }

  juce::String jsonText = juce::JSON::toString(juce::var(config.get()));
  configFile.replaceWithText(jsonText);
}
