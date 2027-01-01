#include "Processor.h"
#include "ChainSnapshotMigration.h"

#include "AppData.h"
#include "LegacyParamIds.h"

#if JUCE_LINUX
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

// The stage thread yields to the audio threads. presetStagePool asks JUCE for
// a low-priority thread, which covers macOS and Windows; JUCE's priorities
// don't reach non-realtime threads on Linux, where the thread's own nice
// value does it (nice is per-thread there).
void lowerStageThreadPriority() {
#if JUCE_LINUX
  static thread_local bool done = false;
  if (!done) {
    done = true;
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 15);
  }
#endif
}


}  // namespace

bool TONE3000Processor::isQuickSlotRigCachedForTesting(int slot) const {
  if (!validQuickSlot(slot))
    return false;
  juce::ScopedLock lock(chainMutex);
  return quickSlotRigCache[static_cast<size_t>(slot)].ready;
}

const juce::AudioPluginInstance* TONE3000Processor::getVst3InstanceForTesting(
    const std::string& blockId) const {
  juce::ScopedLock lock(chainMutex);
  for (const auto& laneBlocks : lanes) {
    for (const auto& block : laneBlocks) {
      if (block != nullptr && block->type == ChainBlockType::VST3 && block->id == blockId)
        return block->vst3Instance.get();
    }
  }
  return nullptr;
}

bool TONE3000Processor::validQuickSlot(int slot) const {
  return slot >= 1 && slot <= kQuickSlotCount;
}

bool TONE3000Processor::quickSlotRigIsReadyForCache(
    const std::array<Lane, kNumLanes>& rig, bool stereo, bool spreadBefore, bool branched) const {
  InputMode mode = getInputMode();
  if (branched && stereo && isStereoFeed(mode))
    mode = InputMode::Left;

  const int wantedVoices = !stereo && (mode == InputMode::DualMono || spreadBefore) ? 2 : 1;
  const int wantedFactor = resolvedOversampleFactor();
  const int baseBlockSize = chainBaseBlockSize();

  for (const auto& laneBlocks : rig) {
    for (const auto& block : laneBlocks) {
      if (block == nullptr || block->type == ChainBlockType::INSERT)
        continue;
      if (!block->loaded || block->modelLoading || block->loadFailed ||
          block->rtProcessingFailed.load(std::memory_order_relaxed))
        return false;

      switch (block->type) {
        case ChainBlockType::NAM:
          if (block->namEngine == nullptr ||
              block->namEngine->getOversampleFactor() != wantedFactor ||
              block->namEngine->getVoiceCount() != wantedVoices)
            return false;
          break;
        case ChainBlockType::IR:
          if (block->convolverMono == nullptr ||
              block->irBaseRateIsland.getFactor() != wantedFactor)
            return false;
          break;
        case ChainBlockType::VST3:
          // An open editor or a changed VST3 parameter means the live state
          // may no longer be the exact state stored in the quick-slot file.
          if (block->vst3Instance == nullptr || block->vst3EditorOpen.load() ||
              block->vst3StateDirty.load(std::memory_order_relaxed) ||
              block->vst3BaseRateIsland.getFactor() != wantedFactor ||
              block->vst3Scratch.getNumSamples() != baseBlockSize)
            return false;
          break;
        case ChainBlockType::INSERT:
          break;
      }
    }
  }
  return true;
}

bool TONE3000Processor::activeQuickSlotCanBeParked() const {
  if (!validQuickSlot(activeQuickSlot) || !quickSlotActiveRevisionValid ||
      quickSlotActiveRevision != chainRevision.load(std::memory_order_relaxed) ||
      pendingParamBumpAt.load(std::memory_order_relaxed) != 0 ||
      chainBranchRight.active || chainMergeRight.active ||
      (chainMerge.active && chainMerge.stereoMerge))
    return false;

  return quickSlotRigIsReadyForCache(lanes, stereoEnabled.load(), spreadPre.load(),
                                     chainBranch.active);
}

bool TONE3000Processor::cachedQuickSlotCanBeActivated(
    int slot, const juce::ValueTree& storedSnapshot) const {
  if (!validQuickSlot(slot))
    return false;

  const auto& cached = quickSlotRigCache[static_cast<size_t>(slot)];
  if (!cached.ready)
    return false;

  const juce::ValueTree snapshot = chain_snapshot::migrated(storedSnapshot);
  // Cached quick-slot engines currently describe one route. Use the normal
  // staged restore for snapshots containing a separate Right-side graph.
  if (static_cast<bool>(snapshot.getProperty("branchedRight", false)) ||
      static_cast<bool>(snapshot.getProperty("mergedRight", false)) ||
      static_cast<bool>(snapshot.getProperty("mergeGlobal", false)))
    return false;
  const bool stereo = static_cast<bool>(snapshot.getProperty("stereoEnabled", false));
  const bool spreadBefore = static_cast<bool>(snapshot.getProperty("spreadPre", false));
  const bool branched = static_cast<bool>(snapshot.getProperty("branched", false));
  const bool merged = static_cast<bool>(snapshot.getProperty("merged", false));
  const auto homeOf = [&](const char* property) {
    return snapshot.getProperty(property).toString() == "right" ? ChainSide::Right
                                                                : ChainSide::Left;
  };

  // A parked engine is prepared for one exact chain-domain configuration.
  // Never run it with buffers or NAM voice counts from another audio setup.
  if (cached.baseBlockSize != chainBaseBlockSize() ||
      cached.domainBlockSize != chainDomainBlockSize() ||
      cached.irBlockSize != irConvolverBlockSize() ||
      cached.oversampleFactor != chainOversampleFactor.load() ||
      cached.stereo != stereo || cached.spreadPre != spreadBefore ||
      cached.branched != branched || cached.merged != merged ||
      (branched && cached.branchHome != homeOf("branchSide")) ||
      (merged && cached.mergeHome != homeOf("mergeSide")) ||
      !quickSlotRigIsReadyForCache(cached.lanes, stereo, spreadBefore, branched))
    return false;

  // Verify every block, its identity, model and order against the persisted
  // snapshot. This also protects against a stale in-memory cache if a slot
  // file was replaced outside the normal storeQuickSlot path.
  for (const ChainSide side : kChainSides) {
    const auto& laneBlocks = cached.lanes[static_cast<size_t>(laneIndex(side))];
    const juce::ValueTree laneTree = snapshot.getChildWithName(chainSideTreeName(side));
    int expectedCount = 0;
    for (int i = 0; i < laneTree.getNumChildren(); ++i)
      if (laneTree.getChild(i).hasType("ChainBlock"))
        ++expectedCount;
    if (expectedCount != static_cast<int>(laneBlocks.size()))
      return false;

    int blockIndex = 0;
    for (int i = 0; i < laneTree.getNumChildren(); ++i) {
      const auto blockState = laneTree.getChild(i);
      if (!blockState.hasType("ChainBlock"))
        continue;
      const auto& block = laneBlocks[static_cast<size_t>(blockIndex++)];
      if (block == nullptr ||
          block->id != blockState.getProperty("id").toString().toStdString())
        return false;

      const auto type = chainBlockTypeFromString(blockState.getProperty("type").toString());
      const int toneId = static_cast<int>(blockState.getProperty("toneId", 0));
      const juce::String vst3Id = blockState.getProperty("vst3Identifier").toString();
      if (!block->holdsTone(type, toneId, vst3Id))
        return false;

      if (type == ChainBlockType::NAM || type == ChainBlockType::IR) {
        const int modelId = static_cast<int>(blockState.getProperty("activeModelId", 0));
        if (block->activeModelId != modelId)
          return false;

        const juce::ValueTree cacheState = blockState.getChildWithName("ModelCache");
        const juce::MemoryBlock* storedData = nullptr;
        for (int j = 0; j < cacheState.getNumChildren(); ++j) {
          const auto cachedModel = cacheState.getChild(j);
          if (static_cast<int>(cachedModel.getProperty("modelId")) == modelId) {
            storedData = cachedModel.getProperty("data").getBinaryData();
            break;
          }
        }
        const auto liveData = block->modelCache.find(modelId);
        if (storedData != nullptr &&
            (liveData == block->modelCache.end() ||
             liveData->second.size() != storedData->getSize()))
          return false;
      } else if (type == ChainBlockType::VST3) {
        const juce::ValueTree vst3State = blockState.getChildWithName("Vst3State");
        const auto* storedData = vst3State["data"].getBinaryData();
        if (storedData == nullptr) {
          if (block->vst3StateData.getSize() != 0)
            return false;
        } else if (block->vst3StateData.getSize() != storedData->getSize()) {
          return false;
        }
      }
    }
  }
  return true;
}

void TONE3000Processor::refreshQuickSlotActiveRevision() {
  // A baseline already established by a successful slot load/store may be
  // refreshed after a VST3 editor closes without changing any plugin state.
  // Normal edits clear both flags and can never be re-blessed here.
  if (!quickSlotBaselineRefreshPending && !quickSlotActiveRevisionValid)
    return;

  if (validQuickSlot(activeQuickSlot) &&
      pendingParamBumpAt.load(std::memory_order_relaxed) == 0 &&
      !chainBranchRight.active && !chainMergeRight.active &&
      quickSlotRigIsReadyForCache(lanes, stereoEnabled.load(), spreadPre.load(),
                                  chainBranch.active)) {
    quickSlotActiveRevision = chainRevision.load(std::memory_order_relaxed);
    quickSlotActiveRevisionValid = true;
    quickSlotBaselineRefreshPending = false;
  } else {
    quickSlotActiveRevisionValid = false;
  }
}

void TONE3000Processor::disposeQuickSlotRig(std::array<Lane, kNumLanes>& rig) {
  // Detach listeners before the blocks leave processor ownership. A hosted
  // editor must be destroyed before its AudioProcessor, but doing that inline
  // can block an audio callback waiting for chainMutex during a slot splice.
  std::vector<std::string> editorBlockIds;
  for (auto& laneBlocks : rig) {
    for (auto& block : laneBlocks) {
      if (block != nullptr && block->type == ChainBlockType::VST3) {
        if (vst3Host_ != nullptr && vst3Host_->hasEditorWindow(block->id))
          editorBlockIds.push_back(block->id);
        block->vst3EditorOpen.store(false);
        if (block->vst3Instance != nullptr && block->vst3Listener != nullptr) {
          block->vst3Instance->removeListener(block->vst3Listener.get());
          block->vst3Listener.reset();
        }
      }
    }
  }

  if (!editorBlockIds.empty() && vst3Host_ != nullptr) {
    // The host window owns an editor component that references its processor.
    // Keep every retired block alive until the queued window destruction ends.
    auto retainedRig = std::make_shared<std::array<Lane, kNumLanes>>(std::move(rig));
    if (vst3Host_->closeEditorsAsync(editorBlockIds, retainedRig)) {
      juce::Logger::writeToLog("[QuickSlots] Deferred teardown of " +
                               juce::String(static_cast<int>(editorBlockIds.size())) +
                               " VST3 editor(s)");
      return;
    }

    // A shutting-down message manager cannot accept the deferred operation.
    // Fall back to ordered synchronous cleanup while retainedRig owns the blocks.
    for (const auto& blockId : editorBlockIds)
      vst3Host_->closeEditor(blockId);
    retainedRig.reset();
    return;
  }

  for (auto& laneBlocks : rig)
    laneBlocks.clear();
}

void TONE3000Processor::resetCachedQuickSlotRigForActivation() {
  // Called on the message thread with chainMutex held and the chain muted.
  // The models and VST3 instances stay allocated; only their streaming
  // history and per-block filters/fades are re-primed for this activation.
  const double rate = chainSampleRate();
  for (auto& laneBlocks : lanes) {
    for (auto& block : laneBlocks) {
      if (block == nullptr || block->type == ChainBlockType::INSERT)
        continue;

      if (block->type == ChainBlockType::NAM && block->namEngine != nullptr) {
        block->namEngine->reset();
      } else if (block->type == ChainBlockType::IR) {
        block->resetIr();
        block->irBaseRateIsland.reset();
      } else if (block->type == ChainBlockType::VST3) {
        block->resetVst3();
        block->vst3StateDirty.store(false, std::memory_order_relaxed);
      }

      prepareBlockForChainRate(*block);

      block->inputGainSmoother.reset(rate, 0.05f);
      block->outputGainSmoother.reset(rate, 0.05f);
      block->mixSmoother.reset(rate, 0.05f);
      block->namNormalizationSmoother.reset(rate, 0.05f);
      block->inputGainSmoother.setCurrentAndTargetValue(1.0f);
      block->outputGainSmoother.setCurrentAndTargetValue(1.0f);
      block->mixSmoother.setCurrentAndTargetValue(block->mixNormalized);
      block->namNormalizationSmoother.setCurrentAndTargetValue(1.0f);

      block->irNormalizationSmoother.reset(rate, 0.05f);
      block->irNormalizationSmoother.setCurrentAndTargetValue(block->irNormalizationGainLinear);
      block->wetFadeGain.reset(rate, kWetFadeSeconds);
      block->wetFadeGain.setCurrentAndTargetValue(block->enabled ? 1.0f : 0.0f);
      block->swapWetMuteGain.reset(rate, kSwitchFadeSeconds);
      block->swapWetMuteGain.setCurrentAndTargetValue(1.0f);
      block->swapFadePending.store(false);
      block->swapFadeDone.store(false);
      block->swapMuteWet.store(false);
      block->modelLoading = false;
    }
  }

  preVoices = PreVoices::Asleep;
  preVoiceCountdown = 0;
  mergeMixerSnapPending = true;
  refreshIrTailLength();
  refreshVst3LatencyCompensation();
}

// #############################
// INTERNAL PRESETS
// #############################
//
// A preset is a self-contained tone: the full chain snapshot (same tree the
// undo system uses, plus embedded model bytes so it loads offline) and the
// faceplate parameter values. Loading goes through the same reconciling
// restore as undo/redo (engines are reused where possible, everything else
// loads in the background seeded from the embedded bytes) and records one
// undo step, so a preset load is itself undoable.

const std::vector<juce::String>& TONE3000Processor::presetParameterIds() {
  // chainSolo* stays out on purpose: solo is monitoring state, not tone,
  // and a preset saved mid-audition must not load with a chain muted.
  static const std::vector<juce::String> ids = {
      "inputLevel",     "outputLevel",      "outputBalance",
      "toneBass",       "toneMid",          "toneTreble",
      "gateThreshold",  "gateEnabled",      "gateRelease",
      "gateHold",       "gateRange",        "toneEqEnabled",
      "pitchEnabled",   "pitchSemitones",   "pitchStep",
      "pitchTonality",  "pitchWindow",      "pitchMix",
      "spreadEnabled",  "spreadOffset",     "spreadWobble",
      "spreadWobbleEnabled", "spreadCrossover", "spreadCrossoverEnabled",
      "spreadDiffuseEnabled",
      "alignEnabled",   "alignOffset",      "alignWobble",
      "alignWobbleEnabled", "alignCrossover", "alignCrossoverEnabled",
      "alignDiffuseEnabled",
      "chainPanLeft",   "chainPanRight",    "chainPanLinked",
      "chainInvertLeft", "chainInvertRight",
  };
  return ids;
}

void TONE3000Processor::setActivePreset(const juce::String& id, const juce::String& name) {
  juce::ScopedLock lock(chainMutex);
  activePresetId = id;
  activePresetName = name;
  activeQuickSlot = 0;
  quickSlotActiveRevisionValid = false;
  quickSlotBaselineRefreshPending = false;
  bumpChainRevision();
}

juce::var TONE3000Processor::getPresetList() const {
  juce::Array<juce::var> presetArray;
  for (const auto& info : presetManager.list()) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("id", info.id);
    obj->setProperty("name", info.name);
    obj->setProperty("factory", info.factory);
    presetArray.add(juce::var(obj.get()));
  }
  juce::DynamicObject::Ptr root = new juce::DynamicObject();
  root->setProperty("presets", presetArray);
  return root.get();
}


juce::File TONE3000Processor::quickSlotsDirectory() const {
  return quickSlotsDirForTesting != juce::File()
             ? quickSlotsDirForTesting
             : t3k::appdata::root().getChildFile("QuickSlots");
}

juce::File TONE3000Processor::quickSlotFile(int slot) const {
  return quickSlotsDirectory().getChildFile("slot-" + juce::String(slot) + ".t3kquick");
}

juce::File TONE3000Processor::quickSlotMetadataFile(int slot) const {
  return quickSlotsDirectory().getChildFile("slot-" + juce::String(slot) + ".json");
}

// #############################
// QUICK TONE SLOTS
// #############################
//
// Quick slots are private, machine-local snapshots, not normal presets:
// they do not appear in the preset browser or the MIDI/host program list.
// Their payload uses the same self-contained schema as an internal preset
// (full chain snapshot, embedded model bytes, VST3 state and Params), and
// loading goes through the staged preset-switch path below.

juce::var TONE3000Processor::getQuickSlotState() const {
  int active = 0;
  {
    juce::ScopedLock lock(chainMutex);
    active = activeQuickSlot;
  }
  if (active > 0 && !quickSlotFile(active).existsAsFile())
    active = 0;

  juce::Array<juce::var> slots;
  for (int slot = 1; slot <= kQuickSlotCount; ++slot) {
    const bool stored = quickSlotFile(slot).existsAsFile();
    juce::String name = "Quick Slot " + juce::String(slot);
    const auto metadata = quickSlotMetadataFile(slot);
    if (stored && metadata.existsAsFile()) {
      const auto parsed = juce::JSON::parse(metadata.loadFileAsString());
      if (parsed.isString() && parsed.toString().isNotEmpty())
        name = parsed.toString();
    }

    juce::DynamicObject::Ptr item = new juce::DynamicObject();
    item->setProperty("slot", slot);
    item->setProperty("stored", stored);
    item->setProperty("name", name);
    slots.add(juce::var(item.get()));
  }

  juce::DynamicObject::Ptr root = new juce::DynamicObject();
  root->setProperty("active", active);
  root->setProperty("slots", slots);
  return root.get();
}

bool TONE3000Processor::storeQuickSlot(int oneBasedSlot) {
  if (!validQuickSlot(oneBasedSlot))
    return false;

  std::array<Lane, kNumLanes> retiredCache;
  juce::String name;
  int previousQuickSlot = 0;
  {
    juce::ScopedLock lock(chainMutex);
    // Do not snapshot the old rig in the middle of a staged switch.
    if (pendingPresetId.isNotEmpty() || pendingQuickSlot != 0)
      return false;
    name = activePresetName.trim();
    previousQuickSlot = activeQuickSlot;
    captureVst3StatesUnderLock();
  }

  // Keep the sidecar lookup outside chainMutex; it is a disk operation.
  if (name.isEmpty() && previousQuickSlot > 0) {
    const auto previousMetadata = quickSlotMetadataFile(previousQuickSlot);
    if (previousMetadata.existsAsFile()) {
      const auto parsed = juce::JSON::parse(previousMetadata.loadFileAsString());
      if (parsed.isString())
        name = parsed.toString().trim();
    }
  }
  if (name.isEmpty())
    name = "Quick Slot " + juce::String(oneBasedSlot);

  const auto directory = quickSlotsDirectory();
  if (!ensureWritableDir(directory))
    return false;

  juce::ValueTree preset(PresetManager::kPresetTag);
  preset.setProperty("schemaVersion", 1, nullptr);
  preset.setProperty("name", name, nullptr);
  juce::uint32 snapshotRevision = 0;
  {
    juce::ScopedLock lock(chainMutex);
    // Capture after VST3 state has been copied into each block. This mirrors
    // getStateInformation / normal preset saving and embeds local model data.
    preset.appendChild(captureChainSnapshot(true), nullptr);
    snapshotRevision = chainRevision.load(std::memory_order_relaxed);
  }

  juce::ValueTree params("Params");
  for (const auto& paramId : presetParameterIds()) {
    if (auto* parameter = parameters.getParameter(paramId)) {
      juce::ValueTree paramTree("Param");
      paramTree.setProperty("id", paramId, nullptr);
      paramTree.setProperty(
          "value", static_cast<double>(parameter->convertFrom0to1(parameter->getValue())), nullptr);
      params.appendChild(paramTree, nullptr);
    }
  }
  preset.appendChild(params, nullptr);

  juce::MemoryOutputStream data;
  preset.writeToStream(data);
  const auto file = quickSlotFile(oneBasedSlot);
  if (!file.replaceWithData(data.getData(), data.getDataSize())) {
    juce::Logger::writeToLog("[QuickSlots] Failed to write " + file.getFullPathName());
    return false;
  }

  // Small metadata sidecar: the toolbar can refresh labels without reading
  // a slot's potentially multi-megabyte embedded model payload.
  const auto metadata = quickSlotMetadataFile(oneBasedSlot);
  if (!metadata.replaceWithText(juce::JSON::toString(juce::var(name))))
    juce::Logger::writeToLog("[QuickSlots] Could not update slot name metadata for slot " +
                             juce::String(oneBasedSlot));

  {
    juce::ScopedLock lock(chainMutex);
    auto& cached = quickSlotRigCache[static_cast<size_t>(oneBasedSlot)];
    retiredCache = std::move(cached.lanes);
    cached.ready = false;
    activeQuickSlot = oneBasedSlot;
    bumpChainRevision();
    quickSlotActiveRevisionValid = false;
    quickSlotBaselineRefreshPending = true;
    if (chainRevision.load(std::memory_order_relaxed) == snapshotRevision + 1 &&
        pendingParamBumpAt.load(std::memory_order_relaxed) == 0)
      refreshQuickSlotActiveRevision();
  }
  disposeQuickSlotRig(retiredCache);
  juce::Logger::writeToLog("[QuickSlots] Stored slot " + juce::String(oneBasedSlot) + ": " + name);
  return true;
}

bool TONE3000Processor::loadQuickSlot(int oneBasedSlot) {
  if (!validQuickSlot(oneBasedSlot))
    return false;

  const auto file = quickSlotFile(oneBasedSlot);
  if (!file.existsAsFile())
    return false;

  juce::FileInputStream input(file);
  if (!input.openedOk())
    return false;
  const auto preset = juce::ValueTree::readFromStream(input);
  if (!preset.hasType(PresetManager::kPresetTag) ||
      !preset.getChildWithName("ChainSnapshot").isValid())
    return false;

  // An editor window is owned by the VST3 host, while the processor instance
  // belongs to its ChainBlock. Queue native window hiding before evaluating
  // the outgoing rig for parking. The host performs the actual visibility
  // change on the next message-loop turn, after this Quick Slot transition
  // has completed its synchronous chain/cache splice.
  std::vector<std::string> openEditorBlockIds;
  {
    juce::ScopedLock lock(chainMutex);
    for (const auto& laneBlocks : lanes) {
      for (const auto& block : laneBlocks) {
        if (block != nullptr && block->type == ChainBlockType::VST3 &&
            block->vst3EditorOpen.load(std::memory_order_relaxed))
          openEditorBlockIds.push_back(block->id);
      }
    }
  }

  if (!openEditorBlockIds.empty()) {
    if (!juce::MessageManager::existsAndIsCurrentThread()) {
      juce::Logger::writeToLog(
          "[QuickSlots] Cannot hide VST3 editors off the message thread; slot switch cancelled");
      return false;
    }

    int queuedEditorCount = 0;
    for (const auto& blockId : openEditorBlockIds)
      if (queueHideVst3Editor(blockId))
        ++queuedEditorCount;

    if (queuedEditorCount > 0)
      juce::Logger::writeToLog("[QuickSlots] Queued hide for " +
                               juce::String(queuedEditorCount) +
                               " VST3 editor(s); retaining them with the parked rig");
  }

  return loadPresetTree({}, preset, oneBasedSlot);
}

bool TONE3000Processor::clearQuickSlot(int oneBasedSlot) {
  if (!validQuickSlot(oneBasedSlot))
    return false;

  std::array<Lane, kNumLanes> retiredCache;
  const auto file = quickSlotFile(oneBasedSlot);
  const auto metadata = quickSlotMetadataFile(oneBasedSlot);
  const bool hadFile = file.existsAsFile();
  const bool hadMetadata = metadata.existsAsFile();
  if (!hadFile && !hadMetadata)
    return false;
  if (hadFile && !file.deleteFile())
    return false;
  if (hadMetadata && !metadata.deleteFile())
    juce::Logger::writeToLog("[QuickSlots] Could not remove metadata for slot " +
                             juce::String(oneBasedSlot));

  {
    juce::ScopedLock lock(chainMutex);
    auto& cached = quickSlotRigCache[static_cast<size_t>(oneBasedSlot)];
    retiredCache = std::move(cached.lanes);
    cached.ready = false;
    if (activeQuickSlot == oneBasedSlot) {
      activeQuickSlot = 0;
      quickSlotActiveRevisionValid = false;
      quickSlotBaselineRefreshPending = false;
    }
    bumpChainRevision();
  }
  disposeQuickSlotRig(retiredCache);
  return true;
}
juce::var TONE3000Processor::savePreset(const juce::String& rawName) {
  const juce::String name = rawName.trim();
  if (name.isEmpty())
    return {};

  juce::ValueTree preset(PresetManager::kPresetTag);
  preset.setProperty("schemaVersion", 1, nullptr);

  {
    juce::ScopedLock lock(chainMutex);
    captureVst3StatesUnderLock();
    preset.appendChild(captureChainSnapshot(true), nullptr);
  }

  // Values are stored denormalized (real dB/ratio units), so preset files
  // stay meaningful if a parameter's range is ever retuned.
  juce::ValueTree params("Params");
  for (const auto& paramId : presetParameterIds()) {
    if (auto* p = parameters.getParameter(paramId)) {
      juce::ValueTree paramTree("Param");
      paramTree.setProperty("id", paramId, nullptr);
      paramTree.setProperty("value", static_cast<double>(p->convertFrom0to1(p->getValue())),
                            nullptr);
      params.appendChild(paramTree, nullptr);
    }
  }
  preset.appendChild(params, nullptr);

  const PresetManager::Info info = presetManager.save(name, preset);
  if (info.id.isEmpty())
    return {};

  setActivePreset(info.id, info.name);
  // The list gained/renamed an entry and the active program index may have
  // moved with it: refresh host program names and displays.
  hostProgramInfoCache.clear();
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
  juce::Logger::writeToLog("[Presets] Saved preset: " + info.name);

  juce::DynamicObject::Ptr obj = new juce::DynamicObject();
  obj->setProperty("id", info.id);
  obj->setProperty("name", info.name);
  return obj.get();
}

bool TONE3000Processor::loadPresetAtIndex(int index) {
  const auto presets = presetManager.list();
  if (index < 0 || index >= static_cast<int>(presets.size()))
    return false;  // controller sent a program beyond the list: ignore
  return loadPreset(presets[static_cast<size_t>(index)].id);
}

bool TONE3000Processor::stepPreset(int delta) {
  const auto presets = presetManager.list();
  const int count = static_cast<int>(presets.size());
  if (count == 0 || delta == 0)
    return false;

  // Steps count from the preset being switched to, so two quick presses
  // land two presets on.
  juce::String currentId;
  {
    juce::ScopedLock lock(chainMutex);
    currentId = targetPresetId();
  }
  int index = -1;
  for (int i = 0; i < count; ++i) {
    if (presets[static_cast<size_t>(i)].id == currentId) {
      index = i;
      break;
    }
  }

  // Mirrors the preset bar's ‹ › buttons: wrap at the ends; with nothing
  // active (or a deleted preset), next starts at the first and previous at
  // the last.
  const int next = index < 0 ? (delta > 0 ? 0 : count - 1)
                             : ((index + delta) % count + count) % count;
  return loadPreset(presets[static_cast<size_t>(next)].id);
}

// #############################
// GAPLESS PRESET SWITCHING
// #############################
//
// A preset switch never waits on a model under the mute:
//
//   1. loadPreset plans the engines the new chain needs (planStagedEngines).
//   2. The stage thread builds them while the current rig keeps playing
//      (buildStagedPreset).
//   3. The message thread splices: mute over the switch ramp, restore the
//      chain with the ready engines installed under the lock, set the
//      faceplate parameters, release (applyPreset).
//
// The audible gap is the two switch ramps plus the splice, whatever the
// models cost to build; a slower machine switches later, not longer. Peak
// load during a switch is the playing rig plus one low-priority core.
//
// The restore loads whatever was not staged in the background and holds the
// mute until it lands: bytes that need a network fetch, and engines the
// restore itself outdates (it changes the voice count or oversampling they
// were built for). With no audio running, and in offline renders, the switch
// has nothing to keep playing and applies at once.

bool TONE3000Processor::loadPresetTree(const juce::String& presetId,
                                        const juce::ValueTree& preset, int quickSlotIndex) {
  if (!preset.hasType(PresetManager::kPresetTag) || quickSlotIndex < 0 ||
      quickSlotIndex > kQuickSlotCount)
    return false;
  const juce::ValueTree snapshot = preset.getChildWithName("ChainSnapshot");
  if (!snapshot.isValid())
    return false;

  auto staged = std::make_shared<StagedPreset>();
  staged->generation = supersedeStagedPreset();
  staged->presetId = presetId;
  staged->preset = preset;
  staged->quickSlotIndex = quickSlotIndex;
  staged->requestedAtMs = juce::Time::getMillisecondCounter();

  const bool rigIsPlaying = isAudioActive() && !isNonRealtime() &&
                            juce::MessageManager::getInstanceWithoutCreating() != nullptr;
  std::array<Lane, kNumLanes> staleCache;
  {
    juce::ScopedLock lock(chainMutex);
    staged->sourceQuickSlot = activeQuickSlot;
    staged->parkCurrentRig =
        quickSlotIndex > 0 && activeQuickSlot > 0 && activeQuickSlot != quickSlotIndex &&
        activeQuickSlotCanBeParked();

    if (quickSlotIndex > 0) {
      auto& cached = quickSlotRigCache[static_cast<size_t>(quickSlotIndex)];
      staged->useQuickSlotCache =
          cachedQuickSlotCanBeActivated(quickSlotIndex, snapshot);
      if (cached.ready && !staged->useQuickSlotCache) {
        staleCache = std::move(cached.lanes);
        cached.ready = false;
      }
    }

    if (rigIsPlaying && !staged->useQuickSlotCache) {
      // If the current slot will be parked, stage an independent copy of the
      // incoming models. Otherwise preserve the existing live-block reuse.
      staged->engines = planStagedEngines(snapshot, !staged->parkCurrentRig);
      if (!staged->engines.empty()) {
        if (quickSlotIndex > 0)
          pendingQuickSlot = quickSlotIndex;
        else
          pendingPresetId = presetId;
      }
    }
  }
  disposeQuickSlotRig(staleCache);

  // Keep the staging context even on the immediate path so applyPreset can
  // distinguish a quick-slot recall from a normal preset load.
  if (staged->engines.empty())
    applyPreset(presetId, preset, staged.get());
  else
    presetStagePool.addJob([this, staged] { buildStagedPreset(staged); });
  return true;
}

bool TONE3000Processor::loadPreset(const juce::String& presetId) {
  return loadPresetTree(presetId, presetManager.load(presetId), 0);
}

std::map<std::string, TONE3000Processor::StagedEngine> TONE3000Processor::planStagedEngines(
    const juce::ValueTree& stored, bool reuseLiveBlocks) const {
  std::map<std::string, StagedEngine> engines;
  const juce::ValueTree snapshot = chain_snapshot::migrated(stored);

  // The live block the restore keeps for an id, from whichever lane holds
  // it (restoreChainSnapshot pools them the same way).
  const auto liveBlock = [this](const std::string& blockId) -> const ChainBlock* {
    for (const auto& l : lanes)
      for (const auto& b : l)
        if (b && b->id == blockId)
          return b.get();
    return nullptr;
  };

  for (const ChainSide side : kChainSides) {
    for (const auto& blockState : snapshot.getChildWithName(chainSideTreeName(side))) {
      if (!blockState.hasType("ChainBlock"))
        continue;
      StagedEngine engine;
      engine.type = chainBlockTypeFromString(blockState.getProperty("type").toString());
      if (engine.type == ChainBlockType::INSERT)
        continue;
      engine.toneId = blockState.getProperty("toneId", 0);
      engine.modelId = blockState.getProperty("activeModelId", 0);
      engine.slimSize =
          juce::jlimit(0.0, 1.0, static_cast<double>(blockState.getProperty("slimSize", 0.0)));

      // The live block the restore will keep for this entry, if any. Its
      // engine carries over when it already runs the right model.
      const std::string blockId = blockState.getProperty("id").toString().toStdString();
      const ChainBlock* kept = reuseLiveBlocks ? liveBlock(blockId) : nullptr;
      if (kept != nullptr && !kept->holdsTone(engine.type, engine.toneId))
        kept = nullptr;
      if (kept != nullptr && kept->loaded && kept->activeModelId == engine.modelId)
        continue;

      // Bytes in hand: embedded in the preset, else cached on the kept block.
      for (const auto& cached : blockState.getChildWithName("ModelCache"))
        if (static_cast<int>(cached.getProperty("modelId")) == engine.modelId)
          if (const auto* raw = cached.getProperty("data").getBinaryData()) {
            const auto* data = static_cast<const uint8_t*>(raw->getData());
            engine.bytes.assign(data, data + raw->getSize());
          }
      if (engine.bytes.empty() && kept != nullptr)
        if (auto it = kept->modelCache.find(engine.modelId); it != kept->modelCache.end())
          engine.bytes = it->second;

      if (!engine.bytes.empty())
        engines[blockId] = std::move(engine);
    }
  }

  return engines;
}

void TONE3000Processor::buildStagedPreset(const std::shared_ptr<StagedPreset>& staged) {
  lowerStageThreadPriority();

  for (auto& [blockId, engine] : staged->engines) {
    if (presetStageGeneration.load() != staged->generation)
      return;  // superseded
    const juce::String filename = "model " + juce::String(engine.modelId) +
                                  (engine.type == ChainBlockType::NAM ? ".nam" : ".wav");
    engine.prepared =
        prepareBlockModelOffThread(engine.type, engine.bytes, filename, engine.slimSize);
    std::vector<uint8_t>().swap(engine.bytes);
  }
  staged->buildMs =
      static_cast<int>(juce::Time::getMillisecondCounter() - staged->requestedAtMs);

  {
    juce::ScopedLock lock(stagedPresetLock);
    readyStagedPreset = staged;
  }
  triggerAsyncUpdate();
}

bool TONE3000Processor::installStagedEngine(ChainBlock& block) {
  if (stagedEngines == nullptr)
    return false;
  const auto it = stagedEngines->find(block.id);
  if (it == stagedEngines->end())
    return false;
  StagedEngine& engine = it->second;
  if (!engine.prepared.success || !block.holdsTone(engine.type, engine.toneId) ||
      block.activeModelId != engine.modelId)
    return false;

  // The block's outgoing engines land in `engine.prepared`, and die with the
  // staged preset once chainMutex is released. An engine the restore has
  // outdated is re-queued by the apply itself.
  applyPreparedModelToChainBlock(block, engine.type, engine.prepared);

  // The apply arms the block's own entry fade from dry, the right entry for
  // a block loading into a sounding chain. This chain is muted and comes
  // back up on the finished rig, so the block enters fully wet.
  if (block.loaded)
    block.wetFadeGain.setCurrentAndTargetValue(block.enabled ? 1.0f : 0.0f);
  return true;
}

int TONE3000Processor::supersedeStagedPreset() {
  juce::ScopedLock lock(chainMutex);
  pendingPresetId.clear();
  pendingQuickSlot = 0;
  quickSlotBaselineRefreshPending = false;
  return presetStageGeneration.fetch_add(1) + 1;
}

void TONE3000Processor::applyPreset(const juce::String& presetId, const juce::ValueTree& preset,
                                    StagedPreset* staged) {
  // The whole chain is replaced and the faceplate parameters jump with it,
  // so the output is muted across the splice.
  ChainEditFade editFade(*this, kSwitchFadeSeconds);
  const int quickSlotIndex = staged != nullptr ? staged->quickSlotIndex : 0;

  std::array<Lane, kNumLanes> retired;  // disposed after the chain lock is released
  bool activatedCachedRig = false;
  {
    juce::ScopedLock lock(chainMutex);
    // This history entry records the outgoing rig because a quick-slot switch
    // is undoable; it is not itself a user edit of that rig. Preserve the
    // eligibility decision made before staging. Real edits already clear the
    // flag in pushChainHistory/deferredRevisionBump before this switch begins.
    const bool outgoingQuickSlotWasCacheable =
        quickSlotActiveRevisionValid.load(std::memory_order_relaxed);
    pushChainHistory();
    quickSlotActiveRevisionValid.store(outgoingQuickSlotWasCacheable,
                                       std::memory_order_relaxed);

    auto retireCachedRig = [&](std::array<Lane, kNumLanes>& rig) {
      for (size_t laneIndex = 0; laneIndex < rig.size(); ++laneIndex) {
        auto& laneBlocks = rig[laneIndex];
        for (auto& block : laneBlocks) {
          if (block && block->type == ChainBlockType::VST3) {
            block->vst3EditorOpen.store(false);
            if (block->vst3Instance != nullptr && block->vst3Listener != nullptr) {
              block->vst3Instance->removeListener(block->vst3Listener.get());
              block->vst3Listener.reset();
            }
          }
          if (block)
            retired[laneIndex].push_back(std::move(block));
        }
        laneBlocks.clear();
      }
    };

    auto retireLiveRig = [&] {
      for (size_t laneIndex = 0; laneIndex < lanes.size(); ++laneIndex) {
        auto& laneBlocks = lanes[laneIndex];
        for (auto& block : laneBlocks) {
          if (block && block->type == ChainBlockType::VST3) {
            block->vst3EditorOpen.store(false);
            if (block->vst3Instance != nullptr && block->vst3Listener != nullptr) {
              block->vst3Instance->removeListener(block->vst3Listener.get());
              block->vst3Listener.reset();
            }
          }
          if (block)
            retired[laneIndex].push_back(std::move(block));
        }
        laneBlocks.clear();
      }
    };

    if (quickSlotIndex > 0) {
      const int previousSlot = activeQuickSlot;
      const bool canParkCurrent =
          staged != nullptr && staged->parkCurrentRig &&
          previousSlot == staged->sourceQuickSlot &&
          previousSlot > 0 && previousSlot != quickSlotIndex &&
          validQuickSlot(previousSlot) &&
          !quickSlotRigCache[static_cast<size_t>(previousSlot)].ready &&
          activeQuickSlotCanBeParked();

      auto& targetCache = quickSlotRigCache[static_cast<size_t>(quickSlotIndex)];
      const bool canActivateCached =
          staged != nullptr && staged->useQuickSlotCache &&
          cachedQuickSlotCanBeActivated(quickSlotIndex,
                                        preset.getChildWithName("ChainSnapshot"));

      auto parkCurrentRig = [&] {
        auto& currentCache = quickSlotRigCache[static_cast<size_t>(previousSlot)];
        currentCache.lanes = std::move(lanes);
        currentCache.baseBlockSize = chainBaseBlockSize();
        currentCache.domainBlockSize = chainDomainBlockSize();
        currentCache.irBlockSize = irConvolverBlockSize();
        currentCache.oversampleFactor = chainOversampleFactor.load();
        currentCache.stereo = stereoEnabled.load();
        currentCache.spreadPre = spreadPre.load();
        currentCache.branched = chainBranch.active;
        currentCache.merged = chainMerge.active;
        currentCache.branchHome = chainBranch.home;
        currentCache.mergeHome = chainMerge.home;
        currentCache.ready = true;
        quickSlotActiveRevisionValid = false;
        juce::Logger::writeToLog("[QuickSlots] Parked active rig in slot " +
                                 juce::String(previousSlot));
      };

      if (canActivateCached) {
        if (canParkCurrent)
          parkCurrentRig();
        else
          retireLiveRig();

        lanes = std::move(targetCache.lanes);
        targetCache.ready = false;
        activatedCachedRig = true;
        juce::Logger::writeToLog("[QuickSlots] Activated cached rig from slot " +
                                 juce::String(quickSlotIndex));
      } else {
        // A cache may become incompatible between request and apply (for
        // example, if the audio device or oversampling setting changed).
        if (targetCache.ready) {
          retireCachedRig(targetCache.lanes);
          targetCache.ready = false;
        }

        if (canParkCurrent)
          parkCurrentRig();
      }
    }

    stagedEngines = staged != nullptr ? &staged->engines : nullptr;
    Lane restoredRetired =
        restoreChainSnapshot(preset.getChildWithName("ChainSnapshot"), activatedCachedRig);
    for (auto& block : restoredRetired)
      if (block)
        retired[0].push_back(std::move(block));
    stagedEngines = nullptr;

    if (activatedCachedRig)
      resetCachedQuickSlotRigForActivation();

    if (quickSlotIndex > 0) {
      // Quick slots are not entries in the normal preset list.
      activePresetId.clear();
      activePresetName.clear();
      activeQuickSlot = quickSlotIndex;
    } else {
      activePresetId = presetId;
      activePresetName = preset.getProperty("name").toString();
      activeQuickSlot = 0;
    }
    quickSlotActiveRevisionValid = false;
    quickSlotBaselineRefreshPending = false;
    pendingPresetId.clear();
    pendingQuickSlot = 0;
  }
  disposeQuickSlotRig(retired);

  // Under the mute, after the splice: the outgoing rig never plays with the
  // incoming rig's settings.
  applyPresetParameters(preset.getChildWithName("Params"));
  {
    juce::ScopedLock lock(chainMutex);
    quickSlotBaselineRefreshPending = quickSlotIndex > 0;
  }

  const auto loadedName = quickSlotIndex > 0
      ? "Quick Slot " + juce::String(quickSlotIndex) + " (" + preset.getProperty("name").toString() + ")"
      : activePresetName;
  juce::Logger::writeToLog(
      "[Presets] Loaded " + loadedName +
      (activatedCachedRig ? " (warm rig cache)" :
       (staged != nullptr && !staged->engines.empty()
           ? " (" + juce::String(static_cast<int>(staged->engines.size())) +
                 " engines built ahead in " + juce::String(staged->buildMs) + " ms)"
           : juce::String())));

  // A quick-slot recall is not a host/MIDI program change. Normal presets
  // continue to notify hosts exactly as before.
  if (quickSlotIndex == 0)
    updateHostDisplay(ChangeDetails{}.withProgramChanged(true));

  editFade.releaseWhenChainLoadsSettle();
}

void TONE3000Processor::applyPresetParameters(juce::ValueTree params) {
  // Ids an older build wrote are renamed first (in this copy of the tree;
  // the file is rewritten with the current ids on its next save).
  t3k::legacy_ids::migrateParamIds(params, "id");

  // Every preset-managed id is set, so a preset always restores the same
  // rig: entries missing from the tree (saved before a parameter existed, or
  // no tree at all for a reset) land on the parameter default. Gestured so
  // hosts treat this like a user edit (automation write modes record it
  // instead of fighting it).
  for (const auto& paramId : presetParameterIds()) {
    auto* p = parameters.getParameter(paramId);
    if (p == nullptr)
      continue;
    const juce::ValueTree paramTree = params.getChildWithProperty("id", paramId);
    const float norm =
        paramTree.isValid()
            ? p->convertTo0to1(
                  static_cast<float>(static_cast<double>(paramTree.getProperty("value"))))
            : p->getDefaultValue();
    p->beginChangeGesture();
    p->setValueNotifyingHost(norm);
    p->endChangeGesture();
  }
  pendingParamBumpAt.store(0, std::memory_order_relaxed);
}

bool TONE3000Processor::renamePreset(const juce::String& presetId, const juce::String& newName) {
  if (!presetManager.rename(presetId, newName))
    return false;
  hostProgramInfoCache.clear();  // host program names follow the rename
  {
    juce::ScopedLock lock(chainMutex);
    if (activePresetId == presetId) {
      activePresetName = newName.trim();
      bumpChainRevision();
    }
  }
  // A rename can reorder the list (name order within a section), moving the
  // active preset's program index.
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
  return true;
}

bool TONE3000Processor::deletePreset(const juce::String& presetId) {
  if (!presetManager.remove(presetId))
    return false;
  hostProgramInfoCache.clear();
  {
    juce::ScopedLock lock(chainMutex);
    if (activePresetId == presetId) {
      activePresetId.clear();
      activePresetName.clear();
      bumpChainRevision();
    }
  }
  // Every preset after the deleted one shifted down a program slot (and the
  // active one may be gone entirely), so host program state moved.
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
  return true;
}

bool TONE3000Processor::movePreset(const juce::String& presetId, int delta) {
  // Pure list-order change: nothing about the loaded chain moves, so no
  // revision bump; the UI re-pulls the preset list after the call. Program
  // numbers follow the list order though, so host displays must refresh.
  if (!presetManager.move(presetId, delta))
    return false;
  hostProgramInfoCache.clear();
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
  return true;
}

void TONE3000Processor::presetsImported() {
  hostProgramInfoCache.clear();
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
}

bool TONE3000Processor::isChainAtDefault() const {
  // A route graph is part of the rig even when every tone has since been
  // removed. Without these flags the New/Clean action could be disabled or
  // return early while split/merge junctions were still active.
  if (activePresetId.isNotEmpty() || activeQuickSlot > 0 || stereoEnabled.load() || isSpreadPre() ||
      chainBranch.active || chainBranchRight.active || chainMerge.active || chainMergeRight.active)
    return false;
  for (const auto& l : lanes)
    for (const auto& b : l)
      if (b->type != ChainBlockType::INSERT)
        return false;
  // Normalized-space tolerance: UI resets and preset loads land exactly on
  // the default, but a knob dragged back or host automation can be a hair
  // off. 1e-4 of a ±24 dB range is 0.005 dB, far below any UI step.
  for (const auto& paramId : presetParameterIds())
    if (auto* p = parameters.getParameter(paramId))
      if (std::abs(p->getValue() - p->getDefaultValue()) > 1.0e-4f)
        return false;
  return true;
}

bool TONE3000Processor::resetToDefault() {
  {
    juce::ScopedLock lock(chainMutex);
    if (isChainAtDefault())
      return false;  // nothing to reset; spare the audio the edit fade
  }

  supersedeStagedPreset();

  // The whole chain is replaced, so mute-splice the swap like a preset load.
  ChainEditFade editFade(*this);

  Lane retired;  // destroyed after the lock; see restoreChainSnapshot
  {
    juce::ScopedLock lock(chainMutex);
    pushChainHistory();
    // A bare snapshot *is* the default state: the restore retires every
    // block (lanes pad back to fresh insert slots), turns stereo off and
    // clears the routing, in one undoable step.
    retired = restoreChainSnapshot(juce::ValueTree("ChainSnapshot"));
    activePresetId.clear();
    activePresetName.clear();
    activeQuickSlot = 0;
    quickSlotActiveRevisionValid = false;
    quickSlotBaselineRefreshPending = false;
    pendingQuickSlot = 0;
  }
  retired.clear();

  applyPresetParameters({});  // every parameter to its default

  juce::Logger::writeToLog("[Presets] Reset to default");
  // The active preset is gone, so the host program index fell back (see
  // getCurrentProgram); keep host program displays in step.
  updateHostDisplay(ChangeDetails{}.withProgramChanged(true));
  // No deferred fade release: an empty chain queues no model loads.
  return true;
}

// #############################
// HOST PROGRAM API
// #############################
//
// The internal preset list, exposed as the JUCE/host program list. This is
// what makes MIDI program changes work in VST3 hosts (Cubase, Ableton, VST
// Live; GitHub issue #38): VST3 never delivers PC as MIDI. JUCE's wrapper
// reconstructs CCs/notes/pitch bend/aftertouch from IMidiMapping emulation
// parameters, but a program change can only arrive as a change of the
// wrapper's program parameter, which exists only when getNumPrograms() > 1.
// Hosts map incoming PC n onto that parameter and the wrapper lands it in
// setCurrentProgram(n) on the message thread. Raw-MIDI formats (Standalone,
// AU, LV2, CLAP) keep delivering PC through MidiMapper::processMidi →
// loadPresetAtIndex; both routes load the preset at index n in list order,
// so a preset's PC number (shown in the preset browser) means the same tone
// everywhere.
//
// Known wrapper edge, accepted: on an instance that never had a preset
// active, getCurrentProgram() necessarily reports 0, and JUCE's VST3
// wrapper drops program changes that match the current program, so the
// very first PC targeting program 0 is swallowed until any other program
// (or any preset via UI/MIDI) has been selected. Every JUCE plugin with
// programs shares this; the alternative (reserving slot 0) would shift the
// advertised "PC n = nth preset" numbering.

int TONE3000Processor::getNumPrograms() {
  return kNumHostPrograms;
}

int TONE3000Processor::getCurrentProgram() {
  juce::String id;
  {
    juce::ScopedLock lock(chainMutex);
    id = activePresetId;
  }
  if (id.isEmpty())
    return 0;  // no active preset; the API still needs a valid index
  // Fresh list, not the name cache: guards compare against this (see
  // applyHostProgram and the wrapper's own echo suppression), so it must
  // track the store exactly. One scan per call, event-rate only.
  const auto presets = presetManager.list();
  const int count = juce::jmin(static_cast<int>(presets.size()), kNumHostPrograms);
  for (int i = 0; i < count; ++i)
    if (presets[static_cast<size_t>(i)].id == id)
      return i;
  return 0;  // active preset deleted elsewhere or beyond the program range
}

void TONE3000Processor::setCurrentProgram(int index) {
  if (index < 0 || index >= kNumHostPrograms)
    return;
  // Preset loads are heavyweight message-thread work (chain lock, undo
  // history, background model builds). VST3 lands here on the message
  // thread, but the AudioProcessor contract doesn't promise one, so defer
  // exactly like MidiMapper defers its PC deliveries.
  if (juce::MessageManager::existsAndIsCurrentThread()) {
    applyHostProgram(index);
  } else {
    pendingHostProgram.store(index);
    triggerAsyncUpdate();
  }
}

void TONE3000Processor::applyHostProgram(int index) {
  const auto presets = presetManager.list();
  if (index < 0 || index >= static_cast<int>(presets.size()))
    return;  // empty program slot: ignore, like an out-of-range PC
  {
    juce::ScopedLock lock(chainMutex);
    // Already active, or already on its way in: a host echo or re-select
    // must not reload (and wipe knob tweaks).
    if (targetPresetId() == presets[static_cast<size_t>(index)].id)
      return;
  }
  loadPreset(presets[static_cast<size_t>(index)].id);
}

const juce::String TONE3000Processor::getProgramName(int index) {
  // Mutations clear the snapshot; the 500 ms expiry re-reads names saved by
  // another instance sharing the preset folder.
  const auto now = juce::Time::getMillisecondCounter();
  if (hostProgramInfoCache.empty() || now - hostProgramInfoCacheTime > 500) {
    hostProgramInfoCache = presetManager.list();
    hostProgramInfoCacheTime = now;
  }
  if (index >= 0 && index < static_cast<int>(hostProgramInfoCache.size()))
    return hostProgramInfoCache[static_cast<size_t>(index)].name;
  return "(empty)";
}

void TONE3000Processor::changeProgramName(int, const juce::String&) {
  // Preset renames go through renamePreset (the preset browser); host
  // program-name edits are not supported.
}
