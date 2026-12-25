#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <vector>
#include <unordered_set>

namespace t3k::vst3 {

struct PluginEntry {
  juce::String identifier;
  juce::String name;
  juce::String manufacturer;
  juce::String version;
  juce::String category;
  juce::String filePath;
  juce::String pluginXml;
  bool isInstrument{false};
  bool isFavorite{false};
  bool hasThumbnail{false};

  juce::var toVar() const;
};

struct ScanState {
  bool scanning{false};
  float progress{0.0f};
  int foundCount{0};
  int failedCount{0};
  juce::String currentPlugin;
  juce::String lastError;
  juce::Array<juce::var> customFolders;
};

struct ThumbnailBatchState {
  bool running{false};
  bool cancelled{false};
  int total{0};
  int completed{0};
  int captured{0};
  int failed{0};
  juce::String currentPlugin;
  juce::String message;
};

// Manages VST3 plugin discovery, caching, instantiation, and native editor
// windows. Message-thread API unless noted otherwise.
class HostManager {
public:
  HostManager();
  ~HostManager();

  // Plugin list persistence (t3k::appdata::root() / "vst3-plugins.xml").
  static juce::File getPluginListFile();
  static juce::File getSettingsFile();
  void loadPluginList();
  void savePluginList() const;

  // Custom search folders added by the user (in addition to OS defaults).
  juce::StringArray getCustomFolders() const;
  bool addCustomFolder(const juce::File& folder);
  bool removeCustomFolder(const juce::File& folder);
  juce::FileSearchPath getSearchPath() const;

  // Favorites management
  std::vector<juce::String> getFavorites() const;
  bool isFavorite(const juce::String& identifier) const;
  void setFavorite(const juce::String& identifier, bool favorite);

  // Thumbnails management
  static juce::File getThumbnailDir();
  static juce::File getThumbnailFile(const juce::String& identifier);
  bool hasThumbnail(const juce::String& identifier) const;
  juce::Image getThumbnail(const juce::String& identifier) const;
  static bool saveThumbnail(const juce::String& identifier, const juce::Image& image);
  int clearAllThumbnails();
  void deleteThumbnail(const juce::String& identifier);
  bool startThumbnailCaptureBatch();
  void cancelThumbnailCaptureBatch();
  ThumbnailBatchState getThumbnailCaptureBatchState() const;

  // Async scanning of VST3 search paths. Progress updates are safe to poll
  // via getScanState().
  void startScan(std::function<void()> onChanged = nullptr);
  void cancelScan();
  bool isScanning() const { return scanning_.load(); }
  ScanState getScanState() const;

  // Synchronous scan of a single .vst3 bundle/file (useful for tests or
  // direct loading of a file outside the cached list).
  bool scanFile(const juce::File& vst3File, std::vector<PluginEntry>* outEntries = nullptr);

  // Discovered plugins (sorted by name, effects only by default).
  std::vector<PluginEntry> getPlugins(bool effectsOnly = true) const;
  juce::var getPluginsVar(bool effectsOnly = true) const;
  bool findByIdentifier(const juce::String& identifier, PluginEntry& out) const;

  // Instantiate a hosted VST3 plugin. Caller takes ownership and must close any
  // open editor window and destroy the instance on the message thread (never
  // on the audio thread).
  std::unique_ptr<juce::AudioPluginInstance> createInstance(
      const PluginEntry& entry, double sampleRate, int maxBlockSize, juce::String& outError);

  std::unique_ptr<juce::AudioPluginInstance> createInstanceByIdentifier(
      const juce::String& identifier, const juce::String& fallbackXml,
      const juce::String& fallbackFilePath, double sampleRate, int maxBlockSize,
      bool& outMissing, juce::String& outError);

  // Native editor window management (message thread).
  bool openEditor(const std::string& blockId, const juce::String& title,
                  juce::AudioPluginInstance* instance, std::function<void()> onClose = nullptr,
                  std::function<void(bool)> onCaptureComplete = nullptr);
  // Hide an editor while retaining its component and native window for a
  // parked Quick Slot. Reopening the same block shows the existing window.
  bool hideEditor(const std::string& blockId);
  // Queue native window hiding for the next message-loop turn so Quick Slot
  // activation does not synchronously wait for a third-party editor window.
  bool hideEditorAsync(const std::string& blockId);
  // Close retired editors on the next message-loop turn. keepAlive must own
  // the corresponding plugin instances until their editor components are gone.
  bool closeEditorsAsync(const std::vector<std::string>& blockIds,
                         std::shared_ptr<void> keepAlive);
  bool closeEditor(const std::string& blockId);
  void closeAllEditors();
  // True while a window is still owned by the host, including when hidden.
  bool hasEditorWindow(const std::string& blockId) const;
  // True only while the host-owned editor window is visible.
  bool isEditorOpen(const std::string& blockId) const;

  // Parse a serialized PluginDescription XML string.
  static bool descriptionFromXml(const juce::String& xmlString, juce::PluginDescription& out);
  static juce::String descriptionToXml(const juce::PluginDescription& desc);
  static PluginEntry entryFromDescription(const juce::PluginDescription& desc);

private:
  class ScanThread;
  class EditorWindow;

  void loadCustomFolders();
  void saveCustomFolders() const;
  void loadFavorites();
  void saveFavorites() const;

  mutable juce::CriticalSection lock_;
  juce::AudioPluginFormatManager formatManager_;
  juce::KnownPluginList knownPlugins_;
  juce::StringArray customFolders_;
  std::unordered_set<juce::String> favoriteIdentifiers_;

  std::atomic<bool> scanning_{false};
  std::atomic<bool> cancelRequested_{false};
  float scanProgress_{0.0f};
  int scanFoundCount_{0};
  int scanFailedCount_{0};
  juce::String scanCurrentPlugin_;
  juce::String scanLastError_;

  std::unique_ptr<ScanThread> scanThread_;
  std::map<std::string, std::unique_ptr<EditorWindow>> editorWindows_;

  std::vector<PluginEntry> thumbnailBatchQueue_;
  size_t thumbnailBatchNextIndex_{0};
  std::unique_ptr<juce::AudioPluginInstance> thumbnailBatchInstance_;
  std::string thumbnailBatchBlockId_;
  ThumbnailBatchState thumbnailBatchState_;
  std::shared_ptr<int> lifetimeToken_{std::make_shared<int>(0)};

  void startNextThumbnailBatchItem();
  void finishThumbnailBatchItem(const std::string& blockId, bool captured);

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HostManager)
};

}  // namespace t3k::vst3
