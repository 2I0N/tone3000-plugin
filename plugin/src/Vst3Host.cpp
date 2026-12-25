#include "Vst3Host.h"

#include "AppData.h"
#include "DarkLookAndFeel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace t3k::vst3 {

namespace {
void scheduleVst3ThumbnailCapture(
    juce::Component::SafePointer<juce::Component> editor,
    juce::Component::SafePointer<juce::Component> hostWindow,
    const juce::String& identifier, int attemptsRemaining,
    juce::Image previousSnapshot, int samplesTaken, int stableComparisons,
    std::function<void(bool)> onComplete);
}  // namespace

namespace {

constexpr auto kPluginListFileName = "vst3-plugins.xml";
constexpr auto kSettingsAppName = "vst3-host";
constexpr auto kCustomFoldersKey = "customFolders";
constexpr auto kFavoritesKey = "favoritePlugins";

#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
juce::VST3PluginFormat* findVst3Format(juce::AudioPluginFormatManager& fm) {
  for (int i = 0; i < fm.getNumFormats(); ++i)
    if (auto* vst3 = dynamic_cast<juce::VST3PluginFormat*>(fm.getFormat(i)))
      return vst3;
  return nullptr;
}
#endif

// Configure a newly instantiated plugin for the requested channel layout:
// prefer stereo (2 in / 2 out), fall back to mono (1 in / 1 out), or accept
// whatever default layout the plugin exposes if neither negotiates cleanly.
void configurePreferredBuses(juce::AudioPluginInstance& instance) {
  juce::AudioProcessor::BusesLayout stereo;
  stereo.inputBuses.add(juce::AudioChannelSet::stereo());
  stereo.outputBuses.add(juce::AudioChannelSet::stereo());
  if (instance.checkBusesLayoutSupported(stereo) && instance.setBusesLayout(stereo))
    return;

  juce::AudioProcessor::BusesLayout mono;
  mono.inputBuses.add(juce::AudioChannelSet::mono());
  mono.outputBuses.add(juce::AudioChannelSet::mono());
  if (instance.checkBusesLayoutSupported(mono))
    instance.setBusesLayout(mono);
}

}  // namespace

juce::var PluginEntry::toVar() const {
  juce::DynamicObject::Ptr obj = new juce::DynamicObject();
  obj->setProperty("identifier", identifier);
  obj->setProperty("name", name);
  obj->setProperty("manufacturer", manufacturer);
  obj->setProperty("version", version);
  obj->setProperty("category", category);
  obj->setProperty("filePath", filePath);
  obj->setProperty("isInstrument", isInstrument);
  obj->setProperty("isFavorite", isFavorite);
  obj->setProperty("hasThumbnail", hasThumbnail);
  return juce::var(obj.get());
}

bool HostManager::descriptionFromXml(const juce::String& xmlString,
                                     juce::PluginDescription& out) {
  if (xmlString.isEmpty())
    return false;
  if (auto xml = juce::XmlDocument::parse(xmlString))
    return out.loadFromXml(*xml);
  return false;
}

juce::String HostManager::descriptionToXml(const juce::PluginDescription& desc) {
  if (auto xml = desc.createXml())
    return xml->toString(juce::XmlElement::TextFormat().singleLine());
  return {};
}

PluginEntry HostManager::entryFromDescription(const juce::PluginDescription& desc) {
  PluginEntry entry;
  entry.identifier = desc.createIdentifierString();
  entry.name = desc.name;
  entry.manufacturer = desc.manufacturerName;
  entry.version = desc.version;
  entry.category = desc.category;
  entry.filePath = desc.fileOrIdentifier;
  entry.pluginXml = descriptionToXml(desc);
  entry.isInstrument = desc.isInstrument;
  entry.hasThumbnail = getThumbnailFile(entry.identifier).existsAsFile();
  return entry;
}

// Native floating window hosting a third-party VST3 editor (or JUCE's generic
// editor when the plugin doesn't ship one).
class HostManager::EditorWindow : public juce::DocumentWindow {
public:
  unsigned int beginHideRequest() noexcept { return ++hideRequestVersion_; }
  void cancelPendingHide() noexcept { ++hideRequestVersion_; }
  bool isHideRequestCurrent(unsigned int version) const noexcept {
    return version == hideRequestVersion_;
  }

  EditorWindow(const juce::String& title, juce::AudioProcessorEditor* editor,
               std::function<void()> onClose)
      : juce::DocumentWindow(title, juce::Colour(0xff141416),
                             juce::DocumentWindow::closeButton |
                                 juce::DocumentWindow::minimiseButton),
        onClose_(std::move(onClose)) {
    setUsingNativeTitleBar(true);
    setContentOwned(editor, true);
    setResizable(editor->isResizable(), false);
    if (editor->isResizable()) {
      setResizeLimits(200, 120, 4096, 4096);
    }
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
    toFront(true);
  }

  ~EditorWindow() override { clearContentComponent(); }

  void closeButtonPressed() override {
    if (auto cb = onClose_)
      cb();
  }

private:
  unsigned int hideRequestVersion_{0};
  std::function<void()> onClose_;
  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EditorWindow)
};

// Background thread that scans VST3 bundles without blocking the message thread.
// NOTE: Some Windows VST3 plugins are finicky about initialization off the
// message thread; scanning in a dedicated thread using PluginDirectoryScanner
// keeps the UI responsive and skips dead-mans-pedal crashes.
class HostManager::ScanThread : public juce::Thread {
public:
  ScanThread(HostManager& owner, juce::FileSearchPath searchPath,
             std::function<void()> onChanged)
      : juce::Thread("TONE3000 VST3 Scanner"),
        owner_(owner),
        searchPath_(std::move(searchPath)),
        onChanged_(std::move(onChanged)) {}

  void run() override {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
    juce::VST3PluginFormat format;
    const juce::StringArray files = format.searchPathsForPlugins(searchPath_, true, false);
    const int total = files.size();

    juce::Logger::writeToLog("[VST3] Scan started (" + juce::String(total) + " candidates)");

    int found = 0;
    int failed = 0;

    for (int i = 0; i < total; ++i) {
      if (threadShouldExit() || owner_.cancelRequested_.load())
        break;

      const juce::String& filePath = files[i];
      const juce::String displayName = juce::File(filePath).getFileNameWithoutExtension();

      {
        juce::ScopedLock lock(owner_.lock_);
        owner_.scanProgress_ = total > 0 ? static_cast<float>(i) / static_cast<float>(total) : 1.0f;
        owner_.scanCurrentPlugin_ = displayName;
      }

      // Skip plugins that are already known and unchanged on disk.
      bool needsScan = true;
      {
        juce::ScopedLock lock(owner_.lock_);
        const auto fileMod = juce::File(filePath).getLastModificationTime();
        int cachedForFile = 0;
        bool allFresh = true;
        for (const auto& t : owner_.knownPlugins_.getTypes()) {
          if (t.fileOrIdentifier == filePath) {
            ++cachedForFile;
            if (t.lastFileModTime != fileMod)
              allFresh = false;
          }
        }
        if (cachedForFile > 0 && allFresh) {
          needsScan = false;
          found += cachedForFile;
          owner_.scanFoundCount_ = found;
        }
      }

      if (!needsScan)
        continue;

      juce::OwnedArray<juce::PluginDescription> results;
      try {
        format.findAllTypesForFile(results, filePath);
      } catch (const std::exception& e) {
        juce::Logger::writeToLog("[VST3] Scan exception for " + filePath + ": " + e.what());
        ++failed;
        juce::ScopedLock lock(owner_.lock_);
        owner_.scanFailedCount_ = failed;
        owner_.scanLastError_ = "Failed to scan " + displayName;
        continue;
      } catch (...) {
        juce::Logger::writeToLog("[VST3] Unknown scan exception for " + filePath);
        ++failed;
        juce::ScopedLock lock(owner_.lock_);
        owner_.scanFailedCount_ = failed;
        owner_.scanLastError_ = "Failed to scan " + displayName;
        continue;
      }

      if (results.isEmpty()) {
        ++failed;
        juce::ScopedLock lock(owner_.lock_);
        owner_.scanFailedCount_ = failed;
      } else {
        juce::ScopedLock lock(owner_.lock_);
        for (auto* desc : results) {
          if (desc != nullptr) {
            desc->lastFileModTime = juce::File(filePath).getLastModificationTime();
            owner_.knownPlugins_.addType(*desc);
            ++found;
          }
        }
        owner_.scanFoundCount_ = found;
      }
    }

    {
      juce::ScopedLock lock(owner_.lock_);
      owner_.scanProgress_ = 1.0f;
      owner_.scanCurrentPlugin_.clear();
      owner_.knownPlugins_.sort(juce::KnownPluginList::sortAlphabetically, true);
    }

    owner_.savePluginList();
    owner_.scanning_.store(false);
    owner_.cancelRequested_.store(false);

    juce::Logger::writeToLog("[VST3] Scan finished: " + juce::String(found) + " found, " +
                             juce::String(failed) + " skipped/failed");

    if (auto cb = onChanged_)
      juce::MessageManager::callAsync(cb);
#else
    owner_.scanning_.store(false);
#endif
  }

private:
  HostManager& owner_;
  juce::FileSearchPath searchPath_;
  std::function<void()> onChanged_;
};

HostManager::HostManager() {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  formatManager_.addFormat(std::make_unique<juce::VST3PluginFormat>());
#endif
  loadCustomFolders();
  loadPluginList();
  loadFavorites();
}

HostManager::~HostManager() {
  cancelThumbnailCaptureBatch();
  lifetimeToken_.reset();
  cancelScan();
  if (scanThread_ != nullptr) {
    scanThread_->stopThread(5000);
    scanThread_.reset();
  }
  closeAllEditors();
}

juce::File HostManager::getPluginListFile() {
  return t3k::appdata::root().getChildFile(kPluginListFileName);
}

juce::File HostManager::getSettingsFile() {
  juce::PropertiesFile::Options options;
  options.applicationName = kSettingsAppName;
  options.filenameSuffix = ".settings";
  options.osxLibrarySubFolder = "Application Support";
  options.folderName = t3k::appdata::root().getFullPathName();
  return options.getDefaultFile();
}

void HostManager::loadCustomFolders() {
  juce::PropertiesFile::Options options;
  options.applicationName = kSettingsAppName;
  options.filenameSuffix = ".settings";
  options.osxLibrarySubFolder = "Application Support";
  options.folderName = t3k::appdata::root().getFullPathName();
  juce::PropertiesFile prefs(options);

  juce::ScopedLock lock(lock_);
  customFolders_.clear();
  const juce::String raw = prefs.getValue(kCustomFoldersKey);
  if (raw.isNotEmpty())
    customFolders_.addLines(raw);
  customFolders_.removeEmptyStrings(true);
}

void HostManager::saveCustomFolders() const {
  juce::PropertiesFile::Options options;
  options.applicationName = kSettingsAppName;
  options.filenameSuffix = ".settings";
  options.osxLibrarySubFolder = "Application Support";
  options.folderName = t3k::appdata::root().getFullPathName();
  juce::PropertiesFile prefs(options);

  juce::String raw;
  {
    juce::ScopedLock lock(lock_);
    raw = customFolders_.joinIntoString("\n");
  }
  prefs.setValue(kCustomFoldersKey, raw);
  prefs.saveIfNeeded();
}

juce::StringArray HostManager::getCustomFolders() const {
  juce::ScopedLock lock(lock_);
  return customFolders_;
}

bool HostManager::addCustomFolder(const juce::File& folder) {
  if (!folder.isDirectory())
    return false;
  const juce::String path = folder.getFullPathName();
  {
    juce::ScopedLock lock(lock_);
    if (customFolders_.contains(path))
      return false;
    customFolders_.add(path);
  }
  saveCustomFolders();
  return true;
}

bool HostManager::removeCustomFolder(const juce::File& folder) {
  const juce::String path = folder.getFullPathName();
  bool removed = false;
  {
    juce::ScopedLock lock(lock_);
    const int idx = customFolders_.indexOf(path);
    if (idx >= 0) {
      customFolders_.remove(idx);
      removed = true;
    }
  }
  if (removed)
    saveCustomFolders();
  return removed;
}

void HostManager::loadFavorites() {
  juce::PropertiesFile::Options options;
  options.applicationName = kSettingsAppName;
  options.filenameSuffix = ".settings";
  options.osxLibrarySubFolder = "Application Support";
  options.folderName = t3k::appdata::root().getFullPathName();
  juce::PropertiesFile prefs(options);

  juce::ScopedLock lock(lock_);
  favoriteIdentifiers_.clear();
  const juce::String raw = prefs.getValue(kFavoritesKey);
  if (raw.isNotEmpty()) {
    juce::StringArray arr;
    arr.addLines(raw);
    arr.removeEmptyStrings(true);
    for (const auto& id : arr)
      favoriteIdentifiers_.insert(id.trim());
  }
}

void HostManager::saveFavorites() const {
  juce::PropertiesFile::Options options;
  options.applicationName = kSettingsAppName;
  options.filenameSuffix = ".settings";
  options.osxLibrarySubFolder = "Application Support";
  options.folderName = t3k::appdata::root().getFullPathName();
  juce::PropertiesFile prefs(options);

  juce::StringArray arr;
  {
    juce::ScopedLock lock(lock_);
    for (const auto& id : favoriteIdentifiers_)
      arr.add(id);
  }
  prefs.setValue(kFavoritesKey, arr.joinIntoString("\n"));
  prefs.saveIfNeeded();
}

std::vector<juce::String> HostManager::getFavorites() const {
  juce::ScopedLock lock(lock_);
  std::vector<juce::String> out;
  out.reserve(favoriteIdentifiers_.size());
  for (const auto& id : favoriteIdentifiers_)
    out.push_back(id);
  return out;
}

bool HostManager::isFavorite(const juce::String& identifier) const {
  if (identifier.isEmpty())
    return false;
  juce::ScopedLock lock(lock_);
  return favoriteIdentifiers_.find(identifier) != favoriteIdentifiers_.end();
}

void HostManager::setFavorite(const juce::String& identifier, bool favorite) {
  if (identifier.isEmpty())
    return;
  {
    juce::ScopedLock lock(lock_);
    if (favorite)
      favoriteIdentifiers_.insert(identifier);
    else
      favoriteIdentifiers_.erase(identifier);
  }
  saveFavorites();
}

juce::FileSearchPath HostManager::getSearchPath() const {
  juce::FileSearchPath path;
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  juce::VST3PluginFormat format;
  path = format.getDefaultLocationsToSearch();
#endif
  juce::ScopedLock lock(lock_);
  for (const auto& folder : customFolders_) {
    juce::File dir(folder);
    if (dir.isDirectory())
      path.addIfNotAlreadyThere(dir);
  }
  return path;
}

void HostManager::loadPluginList() {
  const juce::File file = getPluginListFile();
  if (!file.existsAsFile())
    return;

  if (auto xml = juce::XmlDocument::parse(file)) {
    juce::ScopedLock lock(lock_);
    knownPlugins_.recreateFromXml(*xml);
    juce::Logger::writeToLog("[VST3] Loaded " + juce::String(knownPlugins_.getNumTypes()) +
                             " cached plugins from " + file.getFullPathName());
  }
}

void HostManager::savePluginList() const {
  const juce::File file = getPluginListFile();
  const juce::File parent = file.getParentDirectory();
  if (!parent.isDirectory())
    parent.createDirectory();

  std::unique_ptr<juce::XmlElement> xml;
  {
    juce::ScopedLock lock(lock_);
    xml = knownPlugins_.createXml();
  }
  if (xml != nullptr) {
    if (!xml->writeTo(file))
      juce::Logger::writeToLog("[VST3] Failed to save plugin cache to " + file.getFullPathName());
  }
}

void HostManager::startScan(std::function<void()> onChanged) {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  if (scanning_.load())
    return;

  if (scanThread_ != nullptr) {
    scanThread_->stopThread(2000);
    scanThread_.reset();
  }

  {
    juce::ScopedLock lock(lock_);
    scanProgress_ = 0.0f;
    scanFoundCount_ = 0;
    scanFailedCount_ = 0;
    scanCurrentPlugin_.clear();
    scanLastError_.clear();
  }

  cancelRequested_.store(false);
  scanning_.store(true);
  scanThread_ = std::make_unique<ScanThread>(*this, getSearchPath(), std::move(onChanged));
  scanThread_->startThread(juce::Thread::Priority::low);
#else
  juce::ignoreUnused(onChanged);
#endif
}

void HostManager::cancelScan() {
  cancelRequested_.store(true);
  if (scanThread_ != nullptr)
    scanThread_->signalThreadShouldExit();
}

ScanState HostManager::getScanState() const {
  ScanState state;
  state.scanning = scanning_.load();
  juce::ScopedLock lock(lock_);
  state.progress = scanProgress_;
  state.foundCount = scanFoundCount_;
  state.failedCount = scanFailedCount_;
  state.currentPlugin = scanCurrentPlugin_;
  state.lastError = scanLastError_;
  for (const auto& f : customFolders_)
    state.customFolders.add(f);
  return state;
}

bool HostManager::scanFile(const juce::File& vst3File, std::vector<PluginEntry>* outEntries) {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  auto* format = findVst3Format(formatManager_);
  if (format == nullptr || !vst3File.exists())
    return false;

  juce::OwnedArray<juce::PluginDescription> results;
  try {
    format->findAllTypesForFile(results, vst3File.getFullPathName());
  } catch (...) {
    return false;
  }

  if (results.isEmpty())
    return false;

  juce::ScopedLock lock(lock_);
  for (auto* desc : results) {
    if (desc != nullptr) {
      knownPlugins_.addType(*desc);
      if (outEntries != nullptr)
        outEntries->push_back(entryFromDescription(*desc));
    }
  }
  knownPlugins_.sort(juce::KnownPluginList::sortAlphabetically, true);
  return true;
#else
  juce::ignoreUnused(vst3File, outEntries);
  return false;
#endif
}

std::vector<PluginEntry> HostManager::getPlugins(bool effectsOnly) const {
  std::vector<PluginEntry> out;
  juce::ScopedLock lock(lock_);
  const auto types = knownPlugins_.getTypes();
  out.reserve(static_cast<size_t>(types.size()));
  for (const auto& desc : types) {
    if (effectsOnly && desc.isInstrument)
      continue;
    auto entry = entryFromDescription(desc);
    entry.isFavorite = favoriteIdentifiers_.find(entry.identifier) != favoriteIdentifiers_.end();
    out.push_back(std::move(entry));
  }
  return out;
}

juce::var HostManager::getPluginsVar(bool effectsOnly) const {
  juce::Array<juce::var> arr;
  for (const auto& entry : getPlugins(effectsOnly))
    arr.add(entry.toVar());
  return juce::var(arr);
}

bool HostManager::findByIdentifier(const juce::String& identifier, PluginEntry& out) const {
  if (identifier.isEmpty())
    return false;
  juce::ScopedLock lock(lock_);
  if (auto desc = knownPlugins_.getTypeForIdentifierString(identifier)) {
    out = entryFromDescription(*desc);
    return true;
  }
  return false;
}

std::unique_ptr<juce::AudioPluginInstance> HostManager::createInstance(
    const PluginEntry& entry, double sampleRate, int maxBlockSize, juce::String& outError) {
#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  juce::PluginDescription desc;
  bool haveDesc = false;

  {
    juce::ScopedLock lock(lock_);
    if (auto found = knownPlugins_.getTypeForIdentifierString(entry.identifier)) {
      desc = *found;
      haveDesc = true;
    }
  }

  if (!haveDesc)
    haveDesc = descriptionFromXml(entry.pluginXml, desc);

  if (!haveDesc) {
    outError = "Plugin description not found for " + entry.name;
    return nullptr;
  }

  if (desc.fileOrIdentifier.isNotEmpty() && !juce::File(desc.fileOrIdentifier).exists()) {
    outError = "Plugin file missing: " + desc.fileOrIdentifier;
    return nullptr;
  }

  std::unique_ptr<juce::AudioPluginInstance> instance;
  try {
    instance = formatManager_.createPluginInstance(
        desc, sampleRate > 0.0 ? sampleRate : 48000.0, juce::jmax(1, maxBlockSize), outError);
  } catch (const std::exception& e) {
    outError = juce::String("Exception loading plugin: ") + e.what();
    return nullptr;
  } catch (...) {
    outError = "Unknown error loading plugin";
    return nullptr;
  }

  if (instance == nullptr) {
    if (outError.isEmpty())
      outError = "Failed to instantiate " + desc.name;
    return nullptr;
  }

  configurePreferredBuses(*instance);
  instance->setRateAndBufferSizeDetails(sampleRate > 0.0 ? sampleRate : 48000.0,
                                        juce::jmax(1, maxBlockSize));
  instance->prepareToPlay(sampleRate > 0.0 ? sampleRate : 48000.0, juce::jmax(1, maxBlockSize));

  juce::Logger::writeToLog(
      "[VST3] Loaded '" + instance->getName() + "' (" +
      juce::String(instance->getTotalNumInputChannels()) + "in/" +
      juce::String(instance->getTotalNumOutputChannels()) + "out, latency=" +
      juce::String(instance->getLatencySamples()) + " samples)");

  return instance;
#else
  juce::ignoreUnused(entry, sampleRate, maxBlockSize);
  outError = "VST3 hosting is not enabled in this build";
  return nullptr;
#endif
}

std::unique_ptr<juce::AudioPluginInstance> HostManager::createInstanceByIdentifier(
    const juce::String& identifier, const juce::String& fallbackXml,
    const juce::String& fallbackFilePath, double sampleRate, int maxBlockSize,
    bool& outMissing, juce::String& outError) {
  outMissing = false;
  outError.clear();

  PluginEntry entry;
  if (findByIdentifier(identifier, entry)) {
    if (entry.filePath.isNotEmpty() && !juce::File(entry.filePath).exists()) {
      outMissing = true;
      outError = "Plugin file not found: " + entry.filePath;
      return nullptr;
    }
    return createInstance(entry, sampleRate, maxBlockSize, outError);
  }

  // Fallback to persisted description XML (works even if the plugin cache was
  // cleared, as long as the .vst3 bundle still exists on disk).
  juce::PluginDescription desc;
  if (descriptionFromXml(fallbackXml, desc)) {
    if (desc.fileOrIdentifier.isNotEmpty() && !juce::File(desc.fileOrIdentifier).exists()) {
      outMissing = true;
      outError = "Plugin file not found: " + desc.fileOrIdentifier;
      return nullptr;
    }
    entry = entryFromDescription(desc);
    return createInstance(entry, sampleRate, maxBlockSize, outError);
  }

  // Final fallback: scan the saved file path directly.
  if (fallbackFilePath.isNotEmpty()) {
    const juce::File file(fallbackFilePath);
    if (!file.exists()) {
      outMissing = true;
      outError = "Plugin file not found: " + fallbackFilePath;
      return nullptr;
    }
    std::vector<PluginEntry> scanned;
    if (scanFile(file, &scanned) && !scanned.empty()) {
      for (const auto& candidate : scanned) {
        if (candidate.identifier == identifier)
          return createInstance(candidate, sampleRate, maxBlockSize, outError);
      }
      return createInstance(scanned[0], sampleRate, maxBlockSize, outError);
    }
  }

  outMissing = true;
  outError = "Plugin not found: " + identifier;
  return nullptr;
}

bool HostManager::openEditor(const std::string& blockId, const juce::String& title,
                             juce::AudioPluginInstance* instance,
                             std::function<void()> onClose,
                             std::function<void(bool)> onCaptureComplete) {
  if (instance == nullptr) {
    juce::Logger::writeToLog("[VST3] Cannot open editor: plug-in instance is null");
    return false;
  }

  juce::PluginDescription desc;
  instance->fillInPluginDescription(desc);
  const juce::String identifier = desc.createIdentifierString();

  auto scheduleCapture = [this, &identifier, onCaptureComplete](juce::Component* editor,
                                                                juce::Component* hostWindow) {
    auto completeLater = [onCaptureComplete](bool captured) {
      if (onCaptureComplete)
        juce::MessageManager::callAsync([onCaptureComplete, captured] {
          onCaptureComplete(captured);
        });
    };

    if (identifier.isEmpty()) {
      juce::Logger::writeToLog("[VST3] Thumbnail capture skipped: plug-in identifier is empty");
      completeLater(false);
      return;
    }
    if (hasThumbnail(identifier)) {
      juce::Logger::writeToLog("[VST3] Thumbnail already cached for '" + identifier + "'");
      completeLater(true);
      return;
    }
    if (editor == nullptr || hostWindow == nullptr) {
      juce::Logger::writeToLog("[VST3] Thumbnail capture skipped: editor or host window is null for '" +
                               identifier + "'");
      completeLater(false);
      return;
    }
    juce::Logger::writeToLog(
        "[VST3] Queuing editor thumbnail capture for '" + identifier +
        "' (size=" + juce::String(editor->getWidth()) + "x" +
        juce::String(editor->getHeight()) + ", showing=" +
        juce::String(editor->isShowing() ? "yes" : "no") + ")");
    scheduleVst3ThumbnailCapture(
        juce::Component::SafePointer<juce::Component>(editor),
        juce::Component::SafePointer<juce::Component>(hostWindow), identifier,
        48, {}, 0, 0, onCaptureComplete);
  };

  auto existing = editorWindows_.find(blockId);
  if (existing != editorWindows_.end()) {
    // Reopening an editor cancels any queued hide for this same window.
    existing->second->cancelPendingHide();
    existing->second->setVisible(true);
    existing->second->toFront(true);
    scheduleCapture(existing->second->getContentComponent(), existing->second.get());
    return true;
  }

  juce::AudioProcessorEditor* editor = nullptr;
  if (instance->hasEditor())
    editor = instance->createEditorIfNeeded();
  if (editor == nullptr)
    editor = new juce::GenericAudioProcessorEditor(*instance);

  auto window = std::make_unique<EditorWindow>(title, editor, [this, blockId, onClose] {
    juce::MessageManager::callAsync([this, blockId, onClose] {
      closeEditor(blockId);
      if (onClose)
        onClose();
    });
  });
  auto* hostWindow = window.get();
  editorWindows_[blockId] = std::move(window);

  // The editor must belong to its visible window before capturing. On Windows,
  // the VST3 view can render into a native child surface that JUCE's component
  // snapshot API does not include, so the capture helper also receives the
  // owning native window.
  scheduleCapture(editor, hostWindow);
  juce::Logger::writeToLog("[VST3] Opened editor for '" + title + "'");
  return true;
}

juce::File HostManager::getThumbnailDir() {
  return t3k::appdata::root().getChildFile("vst3-thumbnails");
}

juce::File HostManager::getThumbnailFile(const juce::String& identifier) {
  const juce::String hex = juce::String::toHexString(identifier.toUTF8(), identifier.getNumBytesAsUTF8());
  return getThumbnailDir().getChildFile(hex + "-v3.png");
}

namespace {
juce::Image resizeThumbnail(const juce::Image& src, int maxDimension = 1440) {
  if (src.isNull()) return {};
  const int kMaxDim = juce::jmax(1, maxDimension);
  const int w = src.getWidth();
  const int h = src.getHeight();
  if (w <= kMaxDim && h <= kMaxDim) return src;
  const double scale = std::min(static_cast<double>(kMaxDim) / w, static_cast<double>(kMaxDim) / h);
  const int targetW = juce::jmax(1, juce::roundToInt(w * scale));
  const int targetH = juce::jmax(1, juce::roundToInt(h * scale));
  return src.rescaled(targetW, targetH, juce::Graphics::highResamplingQuality);
}

int thumbnailDetailScore(const juce::Image& source) {
  if (source.isNull() || source.getWidth() < 2 || source.getHeight() < 2)
    return 0;

  // A valid PNG can still be an entirely black/transparent surface. Score
  // colour variety and local edges so an almost-empty host background does
  // not win over the actual on-screen native plug-in surface.
  const auto image = resizeThumbnail(source, 640);
  constexpr int kColourBins = 4096;
  std::array<int, kColourBins> bins{};
  int dominant = 0;
  int distinct = 0;
  int edgePixels = 0;
  const int width = image.getWidth();
  const int height = image.getHeight();
  const int pixels = width * height;

  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const auto colour = image.getPixelAt(x, y);
      const int key = ((colour.getRed() >> 4) << 8) |
                      ((colour.getGreen() >> 4) << 4) |
                      (colour.getBlue() >> 4);
      const int count = ++bins[static_cast<size_t>(key)];
      if (count == 1)
        ++distinct;
      dominant = juce::jmax(dominant, count);

      if (x > 0) {
        const auto left = image.getPixelAt(x - 1, y);
        const int difference =
            std::abs(static_cast<int>(colour.getRed()) - left.getRed()) +
            std::abs(static_cast<int>(colour.getGreen()) - left.getGreen()) +
            std::abs(static_cast<int>(colour.getBlue()) - left.getBlue());
        if (difference > 36)
          ++edgePixels;
      }
    }
  }

  if (distinct < 4 || (pixels - dominant) < juce::jmax(12, pixels / 200))
    return 0;
  return distinct * 8 + edgePixels;
}

bool hasThumbnailDetail(const juce::Image& source) {
  return thumbnailDetailScore(source) > 0;
}

bool areThumbnailsVisuallyStable(const juce::Image& previous,
                                 const juce::Image& current) {
  if (previous.isNull() || current.isNull() ||
      previous.getWidth() != current.getWidth() ||
      previous.getHeight() != current.getHeight())
    return false;

  constexpr int kSampleWidth = 96;
  const int sampleHeight = juce::jmax(
      1, juce::roundToInt(static_cast<double>(kSampleWidth) *
                          current.getHeight() / current.getWidth()));
  const auto before = previous.rescaled(
      kSampleWidth, sampleHeight, juce::Graphics::lowResamplingQuality);
  const auto after = current.rescaled(
      kSampleWidth, sampleHeight, juce::Graphics::lowResamplingQuality);

  int changedPixels = 0;
  int totalDifference = 0;
  const int totalPixels = kSampleWidth * sampleHeight;
  for (int y = 0; y < sampleHeight; ++y) {
    for (int x = 0; x < kSampleWidth; ++x) {
      const auto a = before.getPixelAt(x, y);
      const auto b = after.getPixelAt(x, y);
      const int difference =
          std::abs(static_cast<int>(a.getRed()) - b.getRed()) +
          std::abs(static_cast<int>(a.getGreen()) - b.getGreen()) +
          std::abs(static_cast<int>(a.getBlue()) - b.getBlue());
      totalDifference += difference;
      if (difference >= 48)
        ++changedPixels;
    }
  }

  // Permit small moving meters/needles but wait through large load transitions.
  return changedPixels * 100 <= totalPixels * 3 &&
         totalDifference <= totalPixels * 9;
}

#if defined(_WIN32)
juce::Image captureWindowPixels(HWND hwnd, const RECT& windowRect, bool fromDesktop) {
  const int width = windowRect.right - windowRect.left;
  const int height = windowRect.bottom - windowRect.top;
  if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
    return {};

  HDC screenDc = GetDC(nullptr);
  if (screenDc == nullptr)
    return {};

  HDC memoryDc = CreateCompatibleDC(screenDc);
  if (memoryDc == nullptr) {
    ReleaseDC(nullptr, screenDc);
    return {};
  }

  BITMAPINFO bitmapInfo{};
  bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bitmapInfo.bmiHeader.biWidth = width;
  bitmapInfo.bmiHeader.biHeight = -height;  // top-down DIB
  bitmapInfo.bmiHeader.biPlanes = 1;
  bitmapInfo.bmiHeader.biBitCount = 32;
  bitmapInfo.bmiHeader.biCompression = BI_RGB;

  void* pixels = nullptr;
  HBITMAP dib = CreateDIBSection(screenDc, &bitmapInfo, DIB_RGB_COLORS,
                                 &pixels, nullptr, 0);
  if (dib == nullptr || pixels == nullptr) {
    if (dib != nullptr)
      DeleteObject(dib);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);
    return {};
  }

  HGDIOBJ previous = SelectObject(memoryDc, dib);
  BOOL captured = FALSE;
  if (fromDesktop) {
    // Unlike a JUCE component snapshot, this reads the DWM-composited pixels
    // actually displayed on the monitor, including native/GPU child surfaces.
    captured = BitBlt(memoryDc, 0, 0, width, height, screenDc,
                      windowRect.left, windowRect.top, SRCCOPY | CAPTUREBLT);
  } else {
    captured = PrintWindow(hwnd, memoryDc, PW_RENDERFULLCONTENT);
  }
  GdiFlush();

  juce::Image image;
  if (captured) {
    image = juce::Image(juce::Image::RGB, width, height, false);
    const auto* source = static_cast<const unsigned char*>(pixels);
    for (int y = 0; y < height; ++y) {
      const auto* row = source + static_cast<size_t>(y) *
                                  static_cast<size_t>(width) * 4U;
      for (int x = 0; x < width; ++x) {
        const auto* pixel = row + static_cast<size_t>(x) * 4U;
        image.setPixelAt(x, y, juce::Colour(pixel[2], pixel[1], pixel[0]));
      }
    }
  }

  if (previous != nullptr && previous != HGDI_ERROR)
    SelectObject(memoryDc, previous);
  DeleteObject(dib);
  DeleteDC(memoryDc);
  ReleaseDC(nullptr, screenDc);
  return image;
}

struct NativeWindowCapture {
  juce::Image image;
  int detailScore{0};
};

NativeWindowCapture captureBestNativeWindowPixels(HWND hwnd, const RECT& windowRect) {
  const auto printWindow = captureWindowPixels(hwnd, windowRect, false);
  const auto desktop = captureWindowPixels(hwnd, windowRect, true);
  const int printScore = thumbnailDetailScore(printWindow);
  const int desktopScore = thumbnailDetailScore(desktop);

  if (desktopScore > 0 && desktopScore >= printScore)
    return {desktop, desktopScore};
  if (printScore > 0)
    return {printWindow, printScore};
  return {};
}

BOOL CALLBACK collectNativeChildWindows(HWND child, LPARAM userData) {
  auto* windows = reinterpret_cast<std::vector<HWND>*>(userData);
  if (windows != nullptr && IsWindowVisible(child) && windows->size() < 64)
    windows->push_back(child);
  return windows == nullptr || windows->size() < 64 ? TRUE : FALSE;
}

juce::Image captureNativeEditor(juce::Component& editor,
                                juce::Component& hostWindow,
                                const juce::String& identifier) {
  auto* peer = hostWindow.getPeer();
  auto hwnd = peer != nullptr
                  ? static_cast<HWND>(peer->getNativeHandle())
                  : nullptr;
  if (hwnd == nullptr || !IsWindow(hwnd) || IsIconic(hwnd)) {
    juce::Logger::writeToLog("[VST3] Native thumbnail capture unavailable: host HWND "
                             "is invalid or minimized for '" + identifier + "'");
    return {};
  }

  RECT windowRect{};
  if (!GetWindowRect(hwnd, &windowRect)) {
    juce::Logger::writeToLog("[VST3] GetWindowRect failed for thumbnail capture of '" +
                             identifier + "'");
    return {};
  }

  const auto nativeBounds = juce::Rectangle<int>(
      windowRect.left, windowRect.top,
      windowRect.right - windowRect.left,
      windowRect.bottom - windowRect.top);
  const auto editorScreenBounds = editor.getScreenBounds();
  const auto editorBounds = editorScreenBounds.translated(
      -nativeBounds.getX(), -nativeBounds.getY());
  const auto crop = editorBounds.getIntersection(nativeBounds.withPosition(0, 0));
  const auto visibleEditorScreenBounds = editorScreenBounds.getIntersection(nativeBounds);
  if (crop.isEmpty() || visibleEditorScreenBounds.isEmpty()) {
    juce::Logger::writeToLog("[VST3] Native thumbnail crop is empty for '" +
                             identifier + "'");
    return {};
  }

  const auto parentCapture = captureBestNativeWindowPixels(hwnd, windowRect);
  const auto parentContent = parentCapture.image.isValid()
                                 ? parentCapture.image.getClippedImage(crop)
                                 : juce::Image{};

  juce::Image combined;
  if (parentContent.isValid()) {
    combined = parentContent;
  } else {
    combined = juce::Image(juce::Image::RGB,
                           visibleEditorScreenBounds.getWidth(),
                           visibleEditorScreenBounds.getHeight(), true);
    juce::Graphics graphics(combined);
    graphics.fillAll(juce::Colour(0xff141416));
  }

  // A few VST3 editors render their controls into separate native child HWNDs.
  // A screenshot of only the JUCE host window can omit those surfaces even
  // though the editor looks correct on screen. Capture visible descendants
  // individually and composite them over the parent in reverse Z-order.
  std::vector<HWND> childWindows;
  EnumChildWindows(hwnd, collectNativeChildWindows,
                   reinterpret_cast<LPARAM>(&childWindows));

  int childSurfacesUsed = 0;
  for (auto childIt = childWindows.rbegin(); childIt != childWindows.rend(); ++childIt) {
    const HWND child = *childIt;
    if (child == nullptr || !IsWindow(child) || !IsWindowVisible(child) || IsIconic(child))
      continue;

    RECT childRect{};
    if (!GetWindowRect(child, &childRect))
      continue;

    const int childWidth = childRect.right - childRect.left;
    const int childHeight = childRect.bottom - childRect.top;
    if (childWidth < 16 || childHeight < 16 || childWidth > 4096 || childHeight > 4096)
      continue;

    const auto childBounds = juce::Rectangle<int>(
        childRect.left, childRect.top, childWidth, childHeight);
    const auto overlap = childBounds.getIntersection(visibleEditorScreenBounds);
    if (overlap.isEmpty())
      continue;

    const auto childCapture = captureBestNativeWindowPixels(child, childRect);
    if (childCapture.detailScore <= 0 || childCapture.image.isNull())
      continue;

    const auto sourceCrop = overlap.translated(
        -childBounds.getX(), -childBounds.getY());
    const auto childContent = childCapture.image.getClippedImage(sourceCrop);
    if (childContent.isNull())
      continue;

    const auto destination = overlap.translated(
        -visibleEditorScreenBounds.getX(), -visibleEditorScreenBounds.getY());
    juce::Graphics graphics(combined);
    graphics.drawImageAt(childContent, destination.getX(), destination.getY());
    ++childSurfacesUsed;
  }

  const int combinedScore = thumbnailDetailScore(combined);
  juce::Logger::writeToLog(
      "[VST3] Native capture summary for '" + identifier +
      "': parent score=" + juce::String(parentCapture.detailScore) +
      ", visible child HWNDs=" + juce::String(static_cast<int>(childWindows.size())) +
      ", child surfaces used=" + juce::String(childSurfacesUsed) +
      ", combined score=" + juce::String(combinedScore));

  if (combinedScore > 0 &&
      (parentCapture.detailScore == 0 ||
       (childSurfacesUsed > 0 && combinedScore >= parentCapture.detailScore))) {
    juce::Logger::writeToLog(
        "[VST3] Captured native editor surface with child-window composition for '" +
        identifier + "'");
    return combined;
  }

  if (parentCapture.detailScore > 0 && parentContent.isValid())
    return parentContent;

  juce::Logger::writeToLog(
      "[VST3] Native capture contained no usable editor detail for '" + identifier + "'");
  return {};
}
#endif
}  // namespace

bool HostManager::hasThumbnail(const juce::String& identifier) const {
  // Validate the PNG without adding another reference to JUCE's shared
  // ImageCache every time the plugin list is refreshed.
  const juce::File file = getThumbnailFile(identifier);
  if (!file.existsAsFile()) return false;
  juce::FileInputStream input(file);
  if (!input.openedOk()) return false;
  juce::PNGImageFormat png;
  const auto image = png.decodeImage(input);
  return hasThumbnailDetail(image);
}

juce::Image HostManager::getThumbnail(const juce::String& identifier) const {
  const juce::File file = getThumbnailFile(identifier);
  if (!file.existsAsFile())
    return {};

  // Decode directly instead of using JUCE's global ImageCache. Thumbnail
  // files can be deleted or replaced while browser and chain components are
  // refreshing, and a path-keyed global cache can otherwise return stale data.
  juce::FileInputStream input(file);
  if (!input.openedOk())
    return {};

  juce::PNGImageFormat png;
  const auto image = png.decodeImage(input);
  return hasThumbnailDetail(image) ? image : juce::Image{};
}

bool HostManager::saveThumbnail(const juce::String& identifier, const juce::Image& image) {
  if (image.isNull() || image.getWidth() <= 0 || image.getHeight() <= 0) {
    juce::Logger::writeToLog("[VST3] Refusing to save an empty thumbnail for '" + identifier + "'");
    return false;
  }

  const juce::File dir = getThumbnailDir();
  const auto dirResult = dir.createDirectory();
  if (dirResult.failed() && !dir.isDirectory()) {
    juce::Logger::writeToLog("[VST3] Could not create thumbnail directory '" +
                             dir.getFullPathName() + "': " + dirResult.getErrorMessage());
    return false;
  }

  const juce::File file = getThumbnailFile(identifier);
  const juce::Image thumb = resizeThumbnail(image);
  juce::FileOutputStream out(file);
  if (!out.openedOk()) {
    juce::Logger::writeToLog("[VST3] Could not open thumbnail file for writing: " +
                             file.getFullPathName());
    return false;
  }

  juce::PNGImageFormat png;
  const bool encoded = png.writeImageToStream(thumb, out);
  out.flush();
  const bool saved = encoded && !out.getStatus().failed() &&
                     file.existsAsFile() && file.getSize() > 0;
  if (!saved) {
    juce::Logger::writeToLog("[VST3] Thumbnail write failed for '" + identifier +
                             "' at '" + file.getFullPathName() + "'");
    return false;
  }

  juce::Logger::writeToLog("[VST3] Thumbnail saved: " + file.getFullPathName() +
                           " (" + juce::String(file.getSize()) + " bytes, " +
                           juce::String(thumb.getWidth()) + "x" +
                           juce::String(thumb.getHeight()) + ")");
  return true;
}

int HostManager::clearAllThumbnails() {
  const juce::File dir = getThumbnailDir();
  if (!dir.isDirectory()) return 0;

  juce::Array<juce::File> files;
  dir.findChildFiles(files, juce::File::findFiles, false, "*.png");

  int removed = 0;
  for (const auto& file : files) {
    if (file.deleteFile()) ++removed;
    else juce::Logger::writeToLog("[VST3] Could not delete cached thumbnail: " +
                                  file.getFullPathName());
  }

  if (dir.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0)
    dir.deleteFile();
  juce::Logger::writeToLog("[VST3] Cleared " + juce::String(removed) +
                           " cached editor thumbnails from '" + dir.getFullPathName() + "'");
  return removed;
}

namespace {
void scheduleVst3ThumbnailCapture(
    juce::Component::SafePointer<juce::Component> editor,
    juce::Component::SafePointer<juce::Component> hostWindow,
    const juce::String& identifier, int attemptsRemaining,
    juce::Image previousSnapshot, int samplesTaken, int stableComparisons,
    std::function<void(bool)> onComplete) {
  // VST3 has no standard "editor fully loaded" notification. Sample its
  // rendered surface until large visual changes stop; small animated meters
  // are tolerated. The minimum sample count prevents saving a transient first
  // frame simply because the GUI pauses briefly while loading assets.
  const int captureDelayMs = samplesTaken == 0 ? 600 : 300;
  juce::Timer::callAfterDelay(captureDelayMs,
      [editor, hostWindow, identifier, attemptsRemaining, previousSnapshot,
       samplesTaken, stableComparisons, onComplete = std::move(onComplete)]() mutable {
    if (editor == nullptr || hostWindow == nullptr) {
      juce::Logger::writeToLog(
          "[VST3] Thumbnail capture cancelled: editor window was destroyed for '" +
          identifier + "'");
      if (onComplete)
        onComplete(false);
      return;
    }

    const auto bounds = editor->getLocalBounds();
    if (bounds.isEmpty()) {
      juce::Logger::writeToLog(
          "[VST3] Thumbnail capture attempt had empty editor bounds for '" + identifier + "'");
      if (attemptsRemaining > 0) {
        scheduleVst3ThumbnailCapture(editor, hostWindow, identifier,
                                     attemptsRemaining - 1, previousSnapshot,
                                     samplesTaken, stableComparisons, std::move(onComplete));
      } else if (onComplete) {
        onComplete(false);
      }
      return;
    }

    editor->repaint();
    juce::Image snapshot;
#if defined(_WIN32)
    snapshot = captureNativeEditor(*editor, *hostWindow, identifier);
    if (snapshot.isNull()) {
      const auto componentSnapshot = editor->createComponentSnapshot(bounds, true, 1.0f);
      if (hasThumbnailDetail(componentSnapshot)) {
        juce::Logger::writeToLog(
            "[VST3] Native capture unavailable; using JUCE component snapshot for '" +
            identifier + "'");
        snapshot = componentSnapshot;
      }
    }
#else
    snapshot = editor->createComponentSnapshot(bounds, true, 1.0f);
#endif

    auto latestSnapshot = previousSnapshot;
    int nextSamplesTaken = samplesTaken;
    int nextStableComparisons = stableComparisons;

    if (snapshot.isValid() && hasThumbnailDetail(snapshot)) {
      ++nextSamplesTaken;
      if (previousSnapshot.isValid()) {
        if (areThumbnailsVisuallyStable(previousSnapshot, snapshot))
          ++nextStableComparisons;
        else
          nextStableComparisons = 0;
      }
      latestSnapshot = snapshot;

      constexpr int kMinimumSamplesBeforeSave = 5;
      constexpr int kRequiredStableComparisons = 2;
      if (nextSamplesTaken >= kMinimumSamplesBeforeSave &&
          nextStableComparisons >= kRequiredStableComparisons) {
        if (HostManager::saveThumbnail(identifier, snapshot)) {
          juce::Logger::writeToLog(
              "[VST3] Captured settled editor thumbnail for '" + identifier +
              "' (" + juce::String(nextSamplesTaken) + " samples)");
          if (onComplete)
            onComplete(true);
          return;
        }
      }
    } else {
      juce::Logger::writeToLog(
          "[VST3] Editor capture was invalid or visually blank for '" + identifier + "'");
    }

    if (attemptsRemaining > 0) {
      scheduleVst3ThumbnailCapture(editor, hostWindow, identifier,
                                   attemptsRemaining - 1, latestSnapshot,
                                   nextSamplesTaken, nextStableComparisons,
                                   std::move(onComplete));
      return;
    }

    // Some editors animate continuously (e.g. live meters or tape reels).
    // If they never settle, keep the latest usable frame instead of failing
    // solely because a small part of the window keeps moving.
    const bool saved = latestSnapshot.isValid() &&
                       HostManager::saveThumbnail(identifier, latestSnapshot);
    if (saved) {
      juce::Logger::writeToLog(
          "[VST3] Editor remained animated; saved latest usable frame for '" + identifier + "'");
    } else {
      juce::Logger::writeToLog(
          "[VST3] Thumbnail capture exhausted retries without a usable image for '" +
          identifier + "'");
    }
    if (onComplete)
      onComplete(saved);
  });
}
}  // namespace

ThumbnailBatchState HostManager::getThumbnailCaptureBatchState() const {
  return thumbnailBatchState_;
}

bool HostManager::startThumbnailCaptureBatch() {
  if (thumbnailBatchState_.running || scanning_.load())
    return false;

  thumbnailBatchQueue_.clear();
  thumbnailBatchNextIndex_ = 0;
  thumbnailBatchState_ = {};
  for (auto& entry : getPlugins(/*effectsOnly=*/true)) {
    if (!hasThumbnail(entry.identifier))
      thumbnailBatchQueue_.push_back(std::move(entry));
  }

  thumbnailBatchState_.total = static_cast<int>(thumbnailBatchQueue_.size());
  if (thumbnailBatchQueue_.empty()) {
    thumbnailBatchState_.message = "All detected VST3 effects already have editor images.";
    juce::Logger::writeToLog("[VST3] Thumbnail batch skipped: no missing editor images");
    return true;
  }

  thumbnailBatchState_.running = true;
  thumbnailBatchState_.message = "Capturing missing VST3 editor images";
  juce::Logger::writeToLog("[VST3] Thumbnail batch started (" +
                           juce::String(thumbnailBatchState_.total) + " effects)");
  startNextThumbnailBatchItem();
  return true;
}

void HostManager::cancelThumbnailCaptureBatch() {
  if (!thumbnailBatchState_.running)
    return;

  thumbnailBatchState_.cancelled = true;
  thumbnailBatchState_.running = false;
  thumbnailBatchState_.message = "Thumbnail capture cancelled";
  thumbnailBatchState_.currentPlugin.clear();
  thumbnailBatchQueue_.clear();
  thumbnailBatchNextIndex_ = 0;

  if (!thumbnailBatchBlockId_.empty()) {
    closeEditor(thumbnailBatchBlockId_);
    thumbnailBatchBlockId_.clear();
  }
  if (thumbnailBatchInstance_ != nullptr) {
    thumbnailBatchInstance_->releaseResources();
    thumbnailBatchInstance_.reset();
  }

  juce::Logger::writeToLog("[VST3] Thumbnail batch cancelled after " +
                           juce::String(thumbnailBatchState_.completed) +
                           " of " + juce::String(thumbnailBatchState_.total) + " effects");
}

void HostManager::startNextThumbnailBatchItem() {
  if (!thumbnailBatchState_.running)
    return;

  if (thumbnailBatchNextIndex_ >= thumbnailBatchQueue_.size()) {
    thumbnailBatchState_.running = false;
    thumbnailBatchState_.currentPlugin.clear();
    thumbnailBatchState_.message =
        "Finished: " + juce::String(thumbnailBatchState_.captured) + " captured, " +
        juce::String(thumbnailBatchState_.failed) + " failed.";
    juce::Logger::writeToLog("[VST3] Thumbnail batch finished (" +
                             juce::String(thumbnailBatchState_.captured) + " captured, " +
                             juce::String(thumbnailBatchState_.failed) + " failed)");
    return;
  }

  auto entry = thumbnailBatchQueue_[thumbnailBatchNextIndex_++];
  thumbnailBatchState_.currentPlugin = entry.name;
  juce::Logger::writeToLog("[VST3] Batch capturing '" + entry.name + "' (" +
                           juce::String(thumbnailBatchState_.completed + 1) + "/" +
                           juce::String(thumbnailBatchState_.total) + ")");

  juce::String error;
  thumbnailBatchInstance_ = createInstance(entry, 48000.0, 512, error);
  if (thumbnailBatchInstance_ == nullptr) {
    ++thumbnailBatchState_.completed;
    ++thumbnailBatchState_.failed;
    juce::Logger::writeToLog("[VST3] Batch could not instantiate '" + entry.name + "': " + error);
    const std::weak_ptr<int> weakLife(lifetimeToken_);
    juce::Timer::callAfterDelay(200, [this, weakLife] {
      if (!weakLife.expired())
        startNextThumbnailBatchItem();
    });
    return;
  }

  thumbnailBatchBlockId_ =
      "thumbnail-batch-" + juce::Uuid().toString().toStdString();
  const auto blockId = thumbnailBatchBlockId_;
  const std::weak_ptr<int> weakLife(lifetimeToken_);

  const bool opened = openEditor(
      blockId, entry.name, thumbnailBatchInstance_.get(),
      [this, weakLife, blockId] {
        if (!weakLife.expired())
          finishThumbnailBatchItem(blockId, false);
      },
      [this, weakLife, blockId](bool captured) {
        if (!weakLife.expired())
          finishThumbnailBatchItem(blockId, captured);
      });

  if (!opened)
    finishThumbnailBatchItem(blockId, false);
}

void HostManager::finishThumbnailBatchItem(const std::string& blockId, bool captured) {
  if (!thumbnailBatchState_.running || blockId != thumbnailBatchBlockId_)
    return;

  closeEditor(blockId);
  thumbnailBatchBlockId_.clear();
  if (thumbnailBatchInstance_ != nullptr) {
    thumbnailBatchInstance_->releaseResources();
    thumbnailBatchInstance_.reset();
  }

  ++thumbnailBatchState_.completed;
  if (captured)
    ++thumbnailBatchState_.captured;
  else
    ++thumbnailBatchState_.failed;
  thumbnailBatchState_.currentPlugin.clear();

  const std::weak_ptr<int> weakLife(lifetimeToken_);
  juce::Timer::callAfterDelay(250, [this, weakLife] {
    if (!weakLife.expired())
      startNextThumbnailBatchItem();
  });
}

void HostManager::deleteThumbnail(const juce::String& identifier) {
  const juce::File file = getThumbnailFile(identifier);
  if (file.existsAsFile() && !file.deleteFile())
    juce::Logger::writeToLog("[VST3] Could not delete cached thumbnail: " +
                             file.getFullPathName());
}

bool HostManager::hideEditorAsync(const std::string& blockId) {
  jassert(juce::MessageManager::existsAndIsCurrentThread());

  auto it = editorWindows_.find(blockId);
  if (it == editorWindows_.end() || !it->second->isVisible())
    return false;

  auto* const expectedWindow = it->second.get();
  const auto requestVersion = expectedWindow->beginHideRequest();
  const std::weak_ptr<int> weakLife(lifetimeToken_);

  // The actual native visibility change can synchronously spend time inside
  // a third-party editor's window procedure. Queue it so the Quick Slot's
  // chain/cache splice is completed before that work runs.
  return juce::MessageManager::callAsync(
      [this, weakLife, blockId, expectedWindow, requestVersion] {
        if (weakLife.expired())
          return;

        const auto current = editorWindows_.find(blockId);
        if (current == editorWindows_.end() || current->second.get() != expectedWindow ||
            !expectedWindow->isHideRequestCurrent(requestVersion) ||
            !current->second->isVisible())
          return;

        hideEditor(blockId);
      });
}

bool HostManager::closeEditorsAsync(const std::vector<std::string>& blockIds,
                                     std::shared_ptr<void> keepAlive) {
  jassert(juce::MessageManager::existsAndIsCurrentThread());
  if (blockIds.empty())
    return false;

  const std::weak_ptr<int> weakLife(lifetimeToken_);
  return juce::MessageManager::callAsync(
      [this, weakLife, blockIds, keepAlive = std::move(keepAlive)] {
        if (weakLife.expired())
          return;

        // keepAlive intentionally remains captured until all editor windows
        // have been destroyed, so no editor can outlive its AudioProcessor.
        for (const auto& id : blockIds)
          closeEditor(id);
      });
}

bool HostManager::hideEditor(const std::string& blockId) {
  auto it = editorWindows_.find(blockId);
  if (it == editorWindows_.end() || !it->second->isVisible())
    return false;

  // Invalidate older queued requests, then hide without destroying the editor.
  it->second->cancelPendingHide();
  it->second->setVisible(false);
  return true;
}

bool HostManager::closeEditor(const std::string& blockId) {
  auto it = editorWindows_.find(blockId);
  if (it == editorWindows_.end())
    return false;
  // Resetting the window destroys the editor component cleanly before any
  // caller tears down the AudioPluginInstance.
  editorWindows_.erase(it);
  return true;
}

void HostManager::closeAllEditors() {
  editorWindows_.clear();
}

bool HostManager::hasEditorWindow(const std::string& blockId) const {
  return editorWindows_.find(blockId) != editorWindows_.end();
}

bool HostManager::isEditorOpen(const std::string& blockId) const {
  const auto it = editorWindows_.find(blockId);
  return it != editorWindows_.end() && it->second->isVisible();
}

}  // namespace t3k::vst3
