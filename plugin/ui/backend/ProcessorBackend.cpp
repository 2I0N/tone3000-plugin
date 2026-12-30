#include "ProcessorBackend.h"

#include "T3kConfig.h"

#include "WindowKeyEvents.h"

namespace t3k::ui {

ProcessorBackend::ProcessorBackend(TONE3000Processor& processor, juce::Component& peerHost)
    : processor_(processor), peerHost_(peerHost) {
  // Bespoke audio settings (standalone only): the controller listens to the
  // device manager and pushes changes; stores re-pull state on the event.
  if (StandaloneAudioSettings::isAvailable())
    audioSettings_ = std::make_unique<StandaloneAudioSettings>(processor_, [this] {
      listeners.call([](Listener& l) { l.audioDeviceChanged(); });
    });

  // MIDI map push (all builds): learn commits, removals and state restores
  // land as one event so the settings UI re-pulls instead of polling.
  processor_.midiMapper.onChanged = [this] {
    listeners.call([](Listener& l) { l.midiMapChanged(); });
  };
  processor_.midiMapper.onTunerToggle = [this] {
    listeners.call([](Listener& l) { l.tunerToggleRequested(); });
  };
}

ProcessorBackend::~ProcessorBackend() {
  masterReference.clear();
  // The mapper outlives the editor (it's the processor's): detach our hooks.
  processor_.midiMapper.onChanged = nullptr;
  processor_.midiMapper.onTunerToggle = nullptr;
  // Tear down the audio settings controller before the listeners it reports to.
  audioSettings_.reset();
  // The tuner and block spectrum analyzers are only useful while the UI is
  // visible; stop feeding them when the editor goes away.
  processor_.setTunerEnabled(false);
  processor_.disableAllBlockSpectrums();
}

juce::RangedAudioParameter* ProcessorBackend::parameter(const juce::String& id) {
  return processor_.parameters.getParameter(id);
}

// Chain state / history
juce::var ProcessorBackend::getChainState(int knownRevision) {
  return processor_.getChainState(knownRevision);
}
juce::uint32 ProcessorBackend::chainRevision() { return processor_.getCurrentChainRevision(); }
bool ProcessorBackend::undoChain() { return processor_.undoChain(); }
bool ProcessorBackend::redoChain() { return processor_.redoChain(); }
bool ProcessorBackend::resetToDefault() { return processor_.resetToDefault(); }

// Chain mutations
std::string ProcessorBackend::loadTone(const juce::String& toneJson,
                                       const std::string& targetInsertId) {
  return processor_.loadTone(toneJson, targetInsertId);
}
juce::var ProcessorBackend::loadLocalTonePath(const juce::File& source,
                                              const std::string& targetInsertId) {
  return processor_.loadLocalTonePath(source, targetInsertId);
}
juce::var ProcessorBackend::loadLocalToneUrls(const juce::Array<juce::URL>& sources,
                                              const std::string& targetInsertId) {
  return processor_.loadLocalToneUrls(sources, targetInsertId);
}
bool ProcessorBackend::swapTone(const std::string& blockId, const juce::String& toneJson) {
  return processor_.swapTone(blockId, toneJson);
}
bool ProcessorBackend::beginAudition(const juce::String& toneJson, const std::string& targetId) {
  return processor_.beginAudition(toneJson, targetId);
}
bool ProcessorBackend::commitAudition() { return processor_.commitAudition(); }
bool ProcessorBackend::cancelAudition() { return processor_.cancelAudition(); }
bool ProcessorBackend::refreshToneMetadata(const juce::String& toneJson) {
  return processor_.refreshToneMetadata(toneJson);
}
bool ProcessorBackend::switchModel(const std::string& blockId, int modelId, const juce::var& model) {
  return processor_.switchModel(blockId, modelId, model);
}
bool ProcessorBackend::retryModelLoad(const std::string& blockId) {
  return processor_.retryModelLoad(blockId);
}
bool ProcessorBackend::removeChainBlock(const std::string& blockId) {
  return processor_.removeChainBlock(blockId);
}
bool ProcessorBackend::reorderChainBlocks(const std::vector<std::string>& newOrder) {
  return processor_.reorderChainBlocks(newOrder);
}
bool ProcessorBackend::moveBlockToChain(const std::string& blockId, const juce::String& side,
                                        int index) {
  return processor_.moveBlockToChain(blockId, side, index);
}
std::string ProcessorBackend::duplicateChainBlock(const std::string& blockId,
                                                  const juce::String& side, int index) {
  return processor_.duplicateChainBlock(blockId, side, index);
}
bool ProcessorBackend::copyChainBlock(const std::string& blockId) {
  return processor_.copyChainBlock(blockId);
}
std::string ProcessorBackend::pasteChainBlock(const juce::String& side, int index) {
  return processor_.pasteChainBlock(side, index);
}
bool ProcessorBackend::swapChains() { return processor_.swapChains(); }
bool ProcessorBackend::setChainBranch(const juce::String& side, const std::string& afterBlockId) {
  return processor_.setChainBranch(side, afterBlockId);
}
bool ProcessorBackend::clearChainBranch(const juce::String& side) {
  return processor_.clearChainBranch(side);
}
bool ProcessorBackend::setChainMerge(const juce::String& side, const std::string& afterBlockId) {
  return processor_.setChainMerge(side, afterBlockId);
}
bool ProcessorBackend::clearChainMerge(const juce::String& side) {
  return processor_.clearChainMerge(side);
}
bool ProcessorBackend::setChainBranchBalance(float balance, const juce::String& side) {
  return processor_.setChainBranchBalance(balance, side);
}
bool ProcessorBackend::setChainMergeBalance(float balance, const juce::String& side) {
  return processor_.setChainMergeBalance(balance, side);
}
void ProcessorBackend::setStereoMode(bool enabled) { processor_.setStereoMode(enabled); }
void ProcessorBackend::setSpreadPre(bool pre) { processor_.setSpreadPre(pre); }
void ProcessorBackend::setInputMode(const juce::String& mode) {
  processor_.setInputMode(TONE3000Processor::inputModeFromString(mode));
}
void ProcessorBackend::setActiveEditChain(const juce::String& side) {
  processor_.setActiveEditChain(side);
}
void ProcessorBackend::setNamSlimSizeDefault(double slimSize) {
  processor_.setNamSlimSizeDefault(slimSize);
}
void ProcessorBackend::setMultiCore(bool enabled) { processor_.setMultiCoreEnabled(enabled); }
void ProcessorBackend::persistParamAsMachineDefault(const juce::String& id) {
  processor_.persistParameterAsMachineDefault(id);
}

// Per-block params / EQ / spectrum
bool ProcessorBackend::setBlockParam(const std::string& blockId, const juce::String& param,
                                     double value) {
  return processor_.setBlockParam(blockId, param, value);
}
bool ProcessorBackend::setBlockSlimSize(const std::string& blockId, double slimSize) {
  return processor_.setBlockSlimSize(blockId, slimSize);
}
bool ProcessorBackend::setBlockIrStereo(const std::string& blockId, bool stereo) {
  return processor_.setBlockIrStereo(blockId, stereo);
}
bool ProcessorBackend::setBlockEqBand(const std::string& blockId, int bandIndex,
                                      const juce::var& band) {
  return band.isObject() && processor_.setBlockEqBand(blockId, bandIndex, band);
}
bool ProcessorBackend::setBlockEqEnabled(const std::string& blockId, bool enabled) {
  return processor_.setBlockEqEnabled(blockId, enabled);
}
bool ProcessorBackend::setBlockEqPre(const std::string& blockId, bool pre) {
  return processor_.setBlockEqPre(blockId, pre);
}
bool ProcessorBackend::resetBlockEq(const std::string& blockId) {
  return processor_.resetBlockEq(blockId);
}
bool ProcessorBackend::setBlockSpectrumEnabled(const std::string& blockId, bool enabled) {
  return processor_.setBlockSpectrumEnabled(blockId, enabled);
}
juce::var ProcessorBackend::getBlockSpectrum(const std::string& blockId) {
  return processor_.getBlockSpectrum(blockId);
}

// Presets
juce::var ProcessorBackend::getPresetList() { return processor_.getPresetList(); }
juce::var ProcessorBackend::savePreset(const juce::String& name) {
  return processor_.savePreset(name);
}
bool ProcessorBackend::loadPreset(const juce::String& presetId) {
  return processor_.loadPreset(presetId);
}
bool ProcessorBackend::renamePreset(const juce::String& presetId, const juce::String& newName) {
  return processor_.renamePreset(presetId, newName);
}
bool ProcessorBackend::deletePreset(const juce::String& presetId) {
  return processor_.deletePreset(presetId);
}
bool ProcessorBackend::movePreset(const juce::String& presetId, int delta) {
  return processor_.movePreset(presetId, delta);
}
juce::var ProcessorBackend::getQuickSlotState() { return processor_.getQuickSlotState(); }
bool ProcessorBackend::storeQuickSlot(int oneBasedSlot) {
  return processor_.storeQuickSlot(oneBasedSlot);
}
bool ProcessorBackend::loadQuickSlot(int oneBasedSlot) {
  return processor_.loadQuickSlot(oneBasedSlot);
}
bool ProcessorBackend::clearQuickSlot(int oneBasedSlot) {
  return processor_.clearQuickSlot(oneBasedSlot);
}

void ProcessorBackend::exportPresetBackup(const juce::File& file, PresetTransferDone done) {
  // The worker owns a file-store copy, never an editor or processor pointer.
  juce::Thread::launch([store = processor_.presetStoreForTransfer(), file, done = std::move(done)] {
    const auto result = store.exportBackup(file);
    juce::MessageManager::callAsync([done, result] { done(result); });
  });
}

void ProcessorBackend::importPresets(const juce::Array<juce::URL>& urls, PresetTransferDone done) {
  juce::WeakReference<ProcessorBackend> self(this);
  juce::Thread::launch([store = processor_.presetStoreForTransfer(), urls, self, done = std::move(done)] {
    // Keep the bookmarked URLs alive and open them through URL, not File: on
    // iOS an iCloud/Files document may be outside the app's sandbox.
    const auto result = [&]() -> juce::Result {
      constexpr juce::int64 maxBytes = 2LL * 1024 * 1024 * 1024;
      juce::OwnedArray<juce::TemporaryFile> copies;
      juce::Array<juce::File> files;
      for (const auto& url : urls) {
        auto input = url.createInputStream(juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress));
        if (!input) return juce::Result::fail("Could not open " + url.getFileName());
        const auto local = copies.add(new juce::TemporaryFile())->getFile();
        juce::FileOutputStream output(local);
        if (!output.openedOk()) return juce::Result::fail("Could not create the import file.");
        const auto size = output.writeFromInputStream(*input, maxBytes + 1);
        output.flush();
        if (size > maxBytes || output.getStatus().failed())
          return juce::Result::fail(url.getFileName() + " is too large or could not be read.");
        files.add(local);
      }
      return store.importPresets(files);
    }();
    juce::MessageManager::callAsync([self, done, result] {
      if (self != nullptr && result.wasOk()) self->processor_.presetsImported();
      done(result);
    });
  });
}

// Audio device settings (standalone only)
juce::var ProcessorBackend::getAudioDeviceState() {
  return withAudioSettings([](auto& s) { return s.getState(); });
}
juce::var ProcessorBackend::setAudioDeviceType(const juce::String& typeName) {
  return withAudioSettings([&](auto& s) { return s.setDeviceType(typeName); });
}
juce::var ProcessorBackend::setAudioDevice(const juce::String& kind, const juce::String& name) {
  return withAudioSettings([&](auto& s) { return s.setDevice(kind, name); });
}
juce::var ProcessorBackend::setAudioInputChannels(const juce::Array<juce::var>& indices) {
  return withAudioSettings([&](auto& s) { return s.setInputChannels(indices); });
}
juce::var ProcessorBackend::setAudioOutputPair(int pairIndex) {
  return withAudioSettings([&](auto& s) { return s.setOutputPair(pairIndex); });
}
juce::var ProcessorBackend::setAudioSampleRate(double rate) {
  return withAudioSettings([&](auto& s) { return s.setSampleRate(rate); });
}
juce::var ProcessorBackend::setAudioBufferSize(int samples) {
  return withAudioSettings([&](auto& s) { return s.setBufferSize(samples); });
}
juce::var ProcessorBackend::setHearYourself(bool hear) {
  return withAudioSettings([&](auto& s) { return s.setHearYourself(hear); });
}
juce::var ProcessorBackend::playTestTone() {
  return withAudioSettings([](auto& s) { return s.playTestTone(); });
}
juce::var ProcessorBackend::openAudioControlPanel() {
  return withAudioSettings([](auto& s) { return s.openControlPanel(); });
}
juce::var ProcessorBackend::restartAudioDevice() {
  return withAudioSettings([](auto& s) { return s.restartDevice(); });
}
juce::var ProcessorBackend::openMicSettings() {
  return withAudioSettings([](auto& s) { return s.openMicSettings(); });
}
juce::var ProcessorBackend::setMidiInputEnabled(const juce::String& id, bool enabled) {
  return withAudioSettings([&](auto& s) { return s.setMidiInputEnabled(id, enabled); });
}
juce::var ProcessorBackend::openBluetoothMidiPairing() {
  return withAudioSettings([](auto& s) { return s.openBluetoothMidiPairing(); });
}
void ProcessorBackend::setAudioInputMetering(bool enabled) {
  if (audioSettings_ != nullptr) audioSettings_->setInputMetering(enabled);
}
juce::var ProcessorBackend::getAudioInputLevels() {
  return withAudioSettings([](auto& s) { return s.getInputLevels(); });
}

// MIDI mapping
juce::var ProcessorBackend::getMidiMapState() { return processor_.midiMapper.getState(); }
void ProcessorBackend::setMidiChannelFilter(int channel) {
  processor_.midiMapper.setChannelFilter(channel);
}
void ProcessorBackend::startMidiLearn(const juce::String& targetId) {
  processor_.midiMapper.startLearn(targetId);
}
void ProcessorBackend::cancelMidiLearn() { processor_.midiMapper.cancelLearn(); }
bool ProcessorBackend::removeMidiMapping(const juce::String& targetId) {
  return processor_.midiMapper.removeMapping(targetId);
}
bool ProcessorBackend::setMidiCcMapping(const juce::String& targetId, int cc) {
  return processor_.midiMapper.setCcMapping(targetId, cc);
}

// Meters / tuner / auto-measure
juce::var ProcessorBackend::getMeterLevels() { return processor_.getMeterLevels(); }
void ProcessorBackend::setTunerEnabled(bool enabled) { processor_.setTunerEnabled(enabled); }
void ProcessorBackend::setTunerMuted(bool muted) { processor_.setTunerMuted(muted); }
juce::var ProcessorBackend::getTunerReading() { return processor_.getTunerReading(); }
void ProcessorBackend::startAutoBalance() { processor_.startAutoBalance(); }
void ProcessorBackend::cancelAutoBalance() { processor_.cancelAutoBalance(); }
juce::var ProcessorBackend::pollAutoBalance() { return processor_.pollAutoBalance(); }
void ProcessorBackend::startAutoOffset() { processor_.startAutoOffset(); }
void ProcessorBackend::cancelAutoOffset() { processor_.cancelAutoOffset(); }
juce::var ProcessorBackend::pollAutoOffset() { return processor_.pollAutoOffset(); }

void ProcessorBackend::startMetronome() { processor_.startMetronome(); }
void ProcessorBackend::startLooperTransport() { processor_.startLooperTransport(); }
void ProcessorBackend::startMetronomeForLooperRecord() { processor_.startMetronomeForLooperRecord(); }
void ProcessorBackend::stopMetronome() { processor_.stopMetronome(); }
void ProcessorBackend::cancelMetronomeCountIn() { processor_.cancelMetronomeCountIn(); }
bool ProcessorBackend::isMetronomeRunning() { return processor_.isMetronomeRunning(); }
bool ProcessorBackend::isMetronomeTransportRunning() { return processor_.isMetronomeTransportRunning(); }
float ProcessorBackend::getMetronomeBarPhase() { return processor_.getMetronomeBarPhase(); }
int ProcessorBackend::getMetronomeCountInBeatNumber() { return processor_.getMetronomeCountInBeatNumber(); }
int ProcessorBackend::getMetronomeCountInBeatsTotal() { return processor_.getMetronomeCountInBeatsTotal(); }
void ProcessorBackend::setMetronomeTempo(double bpm) { processor_.setMetronomeTempo(bpm); }
double ProcessorBackend::getMetronomeTempo() { return processor_.getMetronomeTempo(); }
bool ProcessorBackend::tapMetronomeTempo() { return processor_.tapMetronomeTempo(); }
void ProcessorBackend::setMetronomeTimeSignature(int numerator, int denominator) {
  processor_.setMetronomeTimeSignature(numerator, denominator);
}
int ProcessorBackend::getMetronomeTimeSignatureNumerator() {
  return processor_.getMetronomeTimeSignatureNumerator();
}
int ProcessorBackend::getMetronomeTimeSignatureDenominator() {
  return processor_.getMetronomeTimeSignatureDenominator();
}
void ProcessorBackend::setMetronomeCountInBars(int bars) { processor_.setMetronomeCountInBars(bars); }
int ProcessorBackend::getMetronomeCountInBars() { return processor_.getMetronomeCountInBars(); }
void ProcessorBackend::setMetronomeLevel(float level) { processor_.setMetronomeLevel(level); }
float ProcessorBackend::getMetronomeLevel() { return processor_.getMetronomeLevel(); }
void ProcessorBackend::setMetronomeSound(int sound) { processor_.setMetronomeSound(sound); }
int ProcessorBackend::getMetronomeSound() { return processor_.getMetronomeSound(); }
void ProcessorBackend::requestLooperRecord() { processor_.requestLooperRecord(); }
void ProcessorBackend::requestLooperRecordWithCountIn() { processor_.requestLooperRecordWithCountIn(); }
void ProcessorBackend::requestLooperClear() { processor_.requestLooperClear(); }
void ProcessorBackend::cancelLooperPendingCommand() { processor_.cancelLooperPendingCommand(); }
void ProcessorBackend::requestLooperPlay() { processor_.requestLooperPlay(); }
void ProcessorBackend::requestLooperStop() { processor_.requestLooperStop(); }
void ProcessorBackend::requestLooperStopImmediately() { processor_.requestLooperStopImmediately(); }
void ProcessorBackend::requestLooperPause() { processor_.requestLooperPause(); }
bool ProcessorBackend::toggleLooperPlayback() {
  if (!processor_.hasLooperLoop())
    return false;

  switch (processor_.getLooperState()) {
    case LooperEngine::State::Playing:
      processor_.requestLooperPause();
      return true;
    case LooperEngine::State::Paused:
    case LooperEngine::State::Stopped:
      processor_.requestLooperPlay();
      return true;
    default:
      // Space does not interrupt recording or an active overdub.
      return false;
  }
}
void ProcessorBackend::requestLooperStopAtPreviousBar() { processor_.requestLooperStopAtPreviousBar(); }
void ProcessorBackend::requestLooperStopAtNearestBar() { processor_.requestLooperStopAtNearestBar(); }
void ProcessorBackend::resetLooperTransportBarPhase() { processor_.resetLooperTransportBarPhase(); }
void ProcessorBackend::requestLooperOverdub() { processor_.requestLooperOverdub(); }
void ProcessorBackend::requestLooperBeginOverdub() { processor_.requestLooperBeginOverdub(); }
void ProcessorBackend::requestLooperEndOverdub() { processor_.requestLooperEndOverdub(); }
void ProcessorBackend::requestLooperEndOverdubAtPreviousBar() { processor_.requestLooperEndOverdubAtPreviousBar(); }
void ProcessorBackend::requestLooperEndOverdubAtNearestBar() { processor_.requestLooperEndOverdubAtNearestBar(); }
void ProcessorBackend::setLooperLockTone(bool enabled) { processor_.setLooperLockTone(enabled); }
bool ProcessorBackend::getLooperLockTone() { return processor_.getLooperLockTone(); }
bool ProcessorBackend::isLooperLoopToneLocked() { return processor_.isLooperLoopToneLocked(); }
bool ProcessorBackend::canTrimLooperToPreviousBar() { return processor_.canTrimLooperToPreviousBar(); }
int ProcessorBackend::getLooperState() { return static_cast<int>(processor_.getLooperState()); }
bool ProcessorBackend::hasLooperLoop() { return processor_.hasLooperLoop(); }
std::size_t ProcessorBackend::getLooperLoopLengthSamples() { return processor_.getLooperLoopLengthSamples(); }
std::size_t ProcessorBackend::getLooperDisplayLengthSamples() { return processor_.getLooperDisplayLengthSamples(); }
float ProcessorBackend::getLooperPlayheadNormalised() { return processor_.getLooperPlayheadNormalised(); }
void ProcessorBackend::copyLooperWaveform(float* output, int numPoints) { processor_.copyLooperWaveform(output, numPoints); }
bool ProcessorBackend::isLooperCapacityReached() { return processor_.isLooperCapacityReached(); }
float ProcessorBackend::getLooperFeedback() { return processor_.getLooperFeedback(); }
void ProcessorBackend::setLooperFeedback(float feedback) { processor_.setLooperFeedback(feedback); }
float ProcessorBackend::getLooperPlaybackLevel() { return processor_.getLooperPlaybackLevel(); }
void ProcessorBackend::setLooperPlaybackLevel(float level) { processor_.setLooperPlaybackLevel(level); }
double ProcessorBackend::getLooperSampleRate() { return processor_.getLooperSampleRate(); }

// Native VST3 effect hosting
juce::var ProcessorBackend::getVst3PluginList() { return processor_.getVst3PluginList(); }
void ProcessorBackend::startVst3Scan() { processor_.startVst3Scan(); }
void ProcessorBackend::cancelVst3Scan() { processor_.cancelVst3Scan(); }
juce::var ProcessorBackend::getVst3ScanState() { return processor_.getVst3ScanState(); }
bool ProcessorBackend::addVst3SearchFolder(const juce::File& folder) {
  return processor_.addVst3SearchFolder(folder);
}
bool ProcessorBackend::removeVst3SearchFolder(const juce::File& folder) {
  return processor_.removeVst3SearchFolder(folder);
}

void ProcessorBackend::setVst3Favorite(const juce::String& identifier, bool favorite) {
  processor_.setVst3Favorite(identifier, favorite);
}
std::string ProcessorBackend::loadVst3Plugin(const juce::String& identifier,
                                             const std::string& targetInsertId) {
  return processor_.loadVst3Plugin(identifier, targetInsertId);
}
bool ProcessorBackend::swapVst3Plugin(const std::string& blockId,
                                      const juce::String& identifier) {
  return processor_.swapVst3Plugin(blockId, identifier);
}
bool ProcessorBackend::reloadVst3Plugin(const std::string& blockId) {
  return processor_.reloadVst3Plugin(blockId);
}
bool ProcessorBackend::openVst3Editor(const std::string& blockId) {
  return processor_.openVst3Editor(blockId);
}
bool ProcessorBackend::closeVst3Editor(const std::string& blockId) {
  return processor_.closeVst3Editor(blockId);
}
void ProcessorBackend::closeAllVst3Editors() {
  processor_.closeAllVst3Editors();
}

juce::Image ProcessorBackend::getVst3Thumbnail(const juce::String& identifier) {
  return processor_.getVst3Thumbnail(identifier);
}

void ProcessorBackend::deleteVst3Thumbnail(const juce::String& identifier) {
  processor_.deleteVst3Thumbnail(identifier);
}

int ProcessorBackend::clearVst3Thumbnails() {
  if (auto* host = processor_.getVst3Host())
    return host->clearAllThumbnails();
  return 0;
}

void ProcessorBackend::startVst3ThumbnailCaptureBatch() {
  if (auto* host = processor_.getVst3Host())
    host->startThumbnailCaptureBatch();
}

void ProcessorBackend::cancelVst3ThumbnailCaptureBatch() {
  if (auto* host = processor_.getVst3Host())
    host->cancelThumbnailCaptureBatch();
}

juce::var ProcessorBackend::getVst3ThumbnailCaptureBatchState() {
  juce::DynamicObject::Ptr state = new juce::DynamicObject();
  if (auto* host = processor_.getVst3Host()) {
    const auto batch = host->getThumbnailCaptureBatchState();
    state->setProperty("running", batch.running);
    state->setProperty("cancelled", batch.cancelled);
    state->setProperty("total", batch.total);
    state->setProperty("completed", batch.completed);
    state->setProperty("captured", batch.captured);
    state->setProperty("failed", batch.failed);
    state->setProperty("currentPlugin", batch.currentPlugin);
    state->setProperty("message", batch.message);
  } else {
    state->setProperty("running", false);
    state->setProperty("message", "VST3 hosting is unavailable in this mode.");
  }
  return state.get();
}

// Misc
juce::String ProcessorBackend::pluginVersion() { return config::kPluginVersion; }
juce::String ProcessorBackend::uniqueDeviceId() { return juce::SystemStats::getUniqueDeviceID(); }
void ProcessorBackend::setAccessToken(const juce::String& token) {
  processor_.setAccessToken(token, config::kApiOrigin);
}
void ProcessorBackend::copyToClipboard(const juce::String& text) {
  juce::SystemClipboard::copyTextToClipboard(text);
}

bool ProcessorBackend::copyLogs() {
  const juce::File logFile = TONE3000Processor::getLogFile();
  if (!logFile.existsAsFile()) return false;
  // Ship only the tail so we never dump a multi-MB file onto the clipboard.
  juce::String text = logFile.loadFileAsString();
  constexpr int maxChars = 200000;
  if (text.length() > maxChars) text = text.getLastCharacters(maxChars);
  juce::SystemClipboard::copyTextToClipboard(text);
  return true;
}

juce::String ProcessorBackend::revealLogs() {
  const juce::File logFile = TONE3000Processor::getLogFile();
  if (!logFile.existsAsFile()) return {};
  logFile.revealToUser();
  return logFile.getFullPathName();
}

bool ProcessorBackend::canOpenPresetsFolder() {
#if JUCE_IOS
  return false;
#else
  return true;
#endif
}

bool ProcessorBackend::openPresetsFolder() {
  const juce::File dir = processor_.getUserPresetsDir();
  // A fresh install has no folder until the first save; make it so the
  // user lands somewhere they can drop files into.
  if (!dir.isDirectory() && !dir.createDirectory()) return false;
  // startAsProcess opens the folder itself (Finder / Explorer / xdg-open);
  // revealToUser would select it inside its parent instead.
  return dir.startAsProcess();
}

bool ProcessorBackend::canOpenDateTimeSettings() {
#if JUCE_MAC || JUCE_WINDOWS
  return true;
#else
  // No reliable settings URI across Linux desktops; the UI hides the button.
  return false;
#endif
}

bool ProcessorBackend::openDateTimeSettings() {
#if JUCE_MAC
  // Ventura+ pane id; older systems fall back to the settings root.
  return juce::Process::openDocument(
      "x-apple.systempreferences:com.apple.Date-Time-Settings.extension", {});
#elif JUCE_WINDOWS
  return juce::Process::openDocument("ms-settings:dateandtime", {});
#else
  return false;
#endif
}

bool ProcessorBackend::forwardKeyToHost(HostKey key) {
  if (juce::JUCEApplicationBase::isStandaloneApp()) return false;
  if (auto* peer = peerHost_.getPeer())
    HostKeys::forwardKeyToHost(peer->getNativeHandle(),
                               key == HostKey::enter ? HostKeys::HostKey::enter : HostKeys::HostKey::space);
  return true;
}

}  // namespace t3k::ui
