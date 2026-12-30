// The UI's only door to the audio engine. State blobs stay `juce::var`,
// exactly as the processor ships them (and as the testbed's JSON fixtures
// hold them); the model/ layer parses them into structs. Two
// implementations: ProcessorBackend (the plugin) and the testbed's
// MockBackend (fixture driven), so every view can render without audio.
//
// Every method is called on the message thread and completes inline. Async
// work (file choosers, HTTP) lives in services/.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <string>
#include <vector>

namespace t3k::ui {

class Backend {
public:
  virtual ~Backend() = default;

  // Push notifications from the processor. Chain changes are polled by
  // revision instead (see chainRevision), which is cheaper than an event per
  // edit.
  struct Listener {
    virtual ~Listener() = default;
    virtual void audioDeviceChanged() {}
    virtual void midiMapChanged() {}
    // A MIDI control mapped to the tuner fired: open or close the screen.
    virtual void tunerToggleRequested() {}
  };
  void addListener(Listener* l) { listeners.add(l); }
  void removeListener(Listener* l) { listeners.remove(l); }

  // Parameters (APVTS ids; nullptr for an unknown id)
  virtual juce::RangedAudioParameter* parameter(const juce::String& id) = 0;

  // Chain state / history
  virtual juce::var getChainState(int knownRevision) = 0;
  virtual juce::uint32 chainRevision() = 0;
  virtual bool undoChain() = 0;
  virtual bool redoChain() = 0;
  virtual bool resetToDefault() = 0;

  // Chain mutations
  // Returns the new block id, "" on failure.
  virtual std::string loadTone(const juce::String& toneJson, const std::string& targetInsertId) = 0;
  // { blockId } or a user-facing { error }.
  virtual juce::var loadLocalTonePath(const juce::File& source, const std::string& targetInsertId) = 0;
  virtual juce::var loadLocalToneUrls(const juce::Array<juce::URL>& sources,
                                      const std::string& targetInsertId) = 0;
  virtual bool swapTone(const std::string& blockId, const juce::String& toneJson) = 0;
  // Audition (see ToneAudition): play a tone at `targetId` (an insert slot
  // or a tone block) without making it part of the chain, then keep it or
  // put the chain back. Each says whether it applied.
  virtual bool beginAudition(const juce::String& toneJson, const std::string& targetId) = 0;
  virtual bool commitAudition() = 0;
  virtual bool cancelAudition() = 0;
  virtual bool refreshToneMetadata(const juce::String& toneJson) = 0;
  virtual bool switchModel(const std::string& blockId, int modelId, const juce::var& model) = 0;
  virtual bool retryModelLoad(const std::string& blockId) = 0;
  virtual bool removeChainBlock(const std::string& blockId) = 0;
  virtual bool reorderChainBlocks(const std::vector<std::string>& newOrder) = 0;
  virtual bool moveBlockToChain(const std::string& blockId, const juce::String& side, int index) = 0;
  virtual std::string duplicateChainBlock(const std::string& blockId, const juce::String& side,
                                          int index) = 0;
  virtual bool copyChainBlock(const std::string& blockId) = 0;
  virtual std::string pasteChainBlock(const juce::String& side, int index) = 0;
  virtual bool swapChains() = 0;
  virtual bool setChainBranch(const juce::String& side, const std::string& afterBlockId) = 0;
  virtual bool clearChainBranch(const juce::String& side) = 0;
  virtual bool setChainMerge(const juce::String& side, const std::string& afterBlockId) = 0;
  virtual bool clearChainMerge(const juce::String& side) = 0;
  virtual bool setChainBranchBalance(float balance, const juce::String& side) { return false; }
  virtual bool setChainMergeBalance(float balance, const juce::String& side) { return false; }
  virtual void setStereoMode(bool enabled) = 0;
  virtual void setInputMode(const juce::String& mode) = 0;
  // Spread before the chain (true) or after it (see Processor.h, setSpreadPre).
  virtual void setSpreadPre(bool pre) = 0;
  virtual void setActiveEditChain(const juce::String& side) = 0;
  virtual void setNamSlimSizeDefault(double slimSize) = 0;
  virtual void setMultiCore(bool enabled) = 0;
  // Store a Settings-page parameter's current value (calibration,
  // oversampling) as the machine-wide default new instances start from. The
  // parameter itself is set through ParamBinding as usual; this is the
  // extra step a user edit takes that a host restore never does.
  virtual void persistParamAsMachineDefault(const juce::String& id) = 0;

  // Per-block params / EQ / spectrum
  virtual bool setBlockParam(const std::string& blockId, const juce::String& param, double value) = 0;
  virtual bool setBlockSlimSize(const std::string& blockId, double slimSize) = 0;
  virtual bool setBlockIrStereo(const std::string& blockId, bool stereo) = 0;
  virtual bool setBlockEqBand(const std::string& blockId, int bandIndex, const juce::var& band) = 0;
  virtual bool setBlockEqEnabled(const std::string& blockId, bool enabled) = 0;
  virtual bool setBlockEqPre(const std::string& blockId, bool pre) = 0;
  virtual bool resetBlockEq(const std::string& blockId) = 0;
  virtual bool setBlockSpectrumEnabled(const std::string& blockId, bool enabled) = 0;
  virtual juce::var getBlockSpectrum(const std::string& blockId) = 0;

  // Presets
  virtual juce::var getPresetList() = 0;
  virtual juce::var savePreset(const juce::String& name) = 0;
  virtual bool loadPreset(const juce::String& presetId) = 0;
  virtual bool renamePreset(const juce::String& presetId, const juce::String& newName) = 0;
  virtual bool deletePreset(const juce::String& presetId) = 0;
  virtual bool movePreset(const juce::String& presetId, int delta) = 0;

  // Four machine-local full-rig quick slots (not part of the preset browser).
  virtual juce::var getQuickSlotState() { return {}; }
  virtual bool storeQuickSlot(int) { return false; }
  virtual bool loadQuickSlot(int) { return false; }
  virtual bool clearQuickSlot(int) { return false; }

  // Completion runs on the message thread. File work runs in the background.
  using PresetTransferDone = std::function<void(juce::Result)>;
  virtual void exportPresetBackup(const juce::File&, PresetTransferDone done) {
    done(juce::Result::fail("Preset backup is unavailable in this preview."));
  }
  // Backup ZIPs and preset files; their presets are added.
  virtual void importPresets(const juce::Array<juce::URL>&, PresetTransferDone done) {
    done(juce::Result::fail("Preset backup is unavailable in this preview."));
  }

  // Audio device settings (standalone only; void var elsewhere)
  virtual juce::var getAudioDeviceState() = 0;
  virtual juce::var setAudioDeviceType(const juce::String& typeName) = 0;
  virtual juce::var setAudioDevice(const juce::String& kind, const juce::String& name) = 0;
  virtual juce::var setAudioInputChannels(const juce::Array<juce::var>& indices) = 0;
  virtual juce::var setAudioOutputPair(int pairIndex) = 0;
  virtual juce::var setAudioSampleRate(double rate) = 0;
  virtual juce::var setAudioBufferSize(int samples) = 0;
  virtual juce::var setHearYourself(bool hear) = 0;
  virtual juce::var playTestTone() = 0;
  virtual juce::var openAudioControlPanel() = 0;
  virtual juce::var restartAudioDevice() = 0;
  virtual juce::var openMicSettings() = 0;
  virtual juce::var setMidiInputEnabled(const juce::String& id, bool enabled) = 0;
  virtual juce::var openBluetoothMidiPairing() = 0;
  virtual void setAudioInputMetering(bool enabled) = 0;
  virtual juce::var getAudioInputLevels() = 0;

  // MIDI mapping (every build)
  virtual juce::var getMidiMapState() = 0;
  virtual void setMidiChannelFilter(int channel) = 0;
  virtual void startMidiLearn(const juce::String& targetId) = 0;
  virtual void cancelMidiLearn() = 0;
  virtual bool removeMidiMapping(const juce::String& targetId) = 0;
  virtual bool setMidiCcMapping(const juce::String& targetId, int cc) = 0;

  // Meters / tuner / auto-measure
  virtual juce::var getMeterLevels() = 0;
  virtual void setTunerEnabled(bool enabled) = 0;
  virtual void setTunerMuted(bool muted) = 0;
  virtual juce::var getTunerReading() = 0;
  virtual void startAutoBalance() = 0;
  virtual void cancelAutoBalance() = 0;
  virtual juce::var pollAutoBalance() = 0;
  virtual void startAutoOffset() = 0;
  virtual void cancelAutoOffset() = 0;
  virtual juce::var pollAutoOffset() = 0;

  // Independent host-rate metronome. Preview backends default to an idle 120 BPM clock.
  virtual void startMetronome() {}
  virtual void startLooperTransport() { startMetronome(); }
  virtual void startMetronomeForLooperRecord() { startMetronome(); }
  virtual void stopMetronome() {}
  virtual void cancelMetronomeCountIn() {}
  virtual bool isMetronomeRunning() { return false; }
  virtual bool isMetronomeTransportRunning() { return isMetronomeRunning(); }
  virtual float getMetronomeBarPhase() { return 0.0f; }
  virtual int getMetronomeCountInBeatNumber() { return 0; }
  virtual int getMetronomeCountInBeatsTotal() { return 0; }
  // Shared-clock looper controls. Preview backends remain inert.
  virtual void requestLooperRecord() {}
  // Atomically hand off the looper-record + one-bar count-in request to the
  // processor's audio thread. Preview backends use the legacy direct calls.
  virtual void requestLooperRecordWithCountIn() {
    startMetronomeForLooperRecord();
    requestLooperRecord();
  }
  virtual void requestLooperClear() {}
  virtual void cancelLooperPendingCommand() {}
  virtual void requestLooperPlay() {}
  virtual void requestLooperStop() {}
  virtual void requestLooperStopImmediately() { requestLooperStop(); }
  virtual void requestLooperPause() {}
  // App-wide Space shortcut: toggles looper playback when a loop is available.
  virtual bool toggleLooperPlayback() { return false; }
  virtual void requestLooperStopAtPreviousBar() { requestLooperStop(); }
  virtual void requestLooperStopAtNearestBar() { requestLooperStop(); }
  virtual void resetLooperTransportBarPhase() {}
  virtual void requestLooperOverdub() {}
  virtual void requestLooperBeginOverdub() { requestLooperOverdub(); }
  virtual void requestLooperEndOverdub() { requestLooperOverdub(); }
  virtual void requestLooperEndOverdubAtPreviousBar() {
    requestLooperEndOverdub();
  }
  virtual void requestLooperEndOverdubAtNearestBar() {
    requestLooperEndOverdub();
  }
  virtual void setLooperLockTone(bool) {}
  virtual bool getLooperLockTone() { return false; }
  virtual bool isLooperLoopToneLocked() { return false; }
  virtual bool canTrimLooperToPreviousBar() { return false; }
  virtual int getLooperState() { return 0; }
  virtual bool hasLooperLoop() { return false; }
  virtual std::size_t getLooperLoopLengthSamples() { return 0; }
  virtual std::size_t getLooperDisplayLengthSamples() { return getLooperLoopLengthSamples(); }
  virtual float getLooperPlayheadNormalised() { return 0.0f; }
  virtual void copyLooperWaveform(float* output, int numPoints) {
    if (output != nullptr)
      std::fill(output, output + std::max(0, numPoints), 0.0f);
  }
  virtual bool isLooperCapacityReached() { return false; }
  virtual float getLooperFeedback() { return 1.0f; }
  virtual void setLooperFeedback(float) {}
  virtual float getLooperPlaybackLevel() { return 1.0f; }
  virtual void setLooperPlaybackLevel(float) {}
  virtual double getLooperSampleRate() { return 48000.0; }
  virtual void setMetronomeTempo(double) {}
  virtual double getMetronomeTempo() { return 120.0; }
  virtual bool tapMetronomeTempo() { return false; }
  virtual void setMetronomeTimeSignature(int, int) {}
  virtual int getMetronomeTimeSignatureNumerator() { return 4; }
  virtual int getMetronomeTimeSignatureDenominator() { return 4; }
  virtual void setMetronomeCountInBars(int) {}
  virtual int getMetronomeCountInBars() { return 0; }
  virtual void setMetronomeLevel(float) {}
  virtual float getMetronomeLevel() { return 1.0f; }
  virtual void setMetronomeSound(int) {}
  virtual int getMetronomeSound() { return 0; }

  // Native VST3 effect hosting (standalone only).
  virtual juce::var getVst3PluginList() { return juce::Array<juce::var>(); }
  virtual void startVst3Scan() {}
  virtual void cancelVst3Scan() {}
  virtual juce::var getVst3ScanState() { return {}; }
  virtual bool addVst3SearchFolder(const juce::File&) { return false; }
  virtual bool removeVst3SearchFolder(const juce::File&) { return false; }
  virtual std::string loadVst3Plugin(const juce::String&, const std::string&) { return {}; }
  virtual bool swapVst3Plugin(const std::string&, const juce::String&) { return false; }
  virtual bool reloadVst3Plugin(const std::string&) { return false; }
  virtual bool openVst3Editor(const std::string&) { return false; }
  virtual bool closeVst3Editor(const std::string&) { return false; }
  virtual void closeAllVst3Editors() {}
  virtual void setVst3Favorite(const juce::String&, bool) {}
  virtual juce::Image getVst3Thumbnail(const juce::String&) { return {}; }
  virtual void deleteVst3Thumbnail(const juce::String&) {}
  virtual int clearVst3Thumbnails() { return 0; }
  virtual void startVst3ThumbnailCaptureBatch() {}
  virtual void cancelVst3ThumbnailCaptureBatch() {}
  virtual juce::var getVst3ThumbnailCaptureBatchState() { return {}; }

  // Misc
  virtual juce::String pluginVersion() = 0;
  virtual juce::String uniqueDeviceId() = 0;
  // Bearer token for native model downloads (kept in sync by ToneSession);
  // only ever sent to the configured API origin.
  virtual void setAccessToken(const juce::String& token) = 0;
  virtual void copyToClipboard(const juce::String& text) = 0;
  virtual bool copyLogs() = 0;
  virtual juce::String revealLogs() = 0;
  // Open the user presets folder in the OS file browser (creating it if no
  // preset has been saved yet). False on platforms with no file browser to
  // open (iOS); the UI hides the section.
  virtual bool canOpenPresetsFolder() = 0;
  virtual bool openPresetsFolder() = 0;
  // False when the platform has no settings URI (the UI hides the button).
  virtual bool canOpenDateTimeSettings() = 0;
  virtual bool openDateTimeSettings() = 0;
  // Hand a transport key no control consumed to the host DAW (its play/stop
  // or return-to-start shortcut); false in standalone, where there is none.
  enum class HostKey { space, enter };
  virtual bool forwardKeyToHost(HostKey key) = 0;

protected:
  juce::ListenerList<Listener> listeners;
};

}  // namespace t3k::ui
