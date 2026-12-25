// Quick tone slot tests
//
// Quick slots are machine-local snapshots, separate from the normal preset
// list. These tests re-root their files into a temporary directory, then
// exercise the real processor serialization and restore paths.
#include "Processor.h"
#include "Vst3Host.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

namespace {

juce::File findQuickSlotTestVst3Effect() {
#if JUCE_WINDOWS
  const std::vector<const char*> preferred = {
      "C:\\Program Files\\Common Files\\VST3\\Focusrite Red 2 EQ.vst3",
      "C:\\Program Files\\Common Files\\VST3\\Saturation Knob.vst3",
      "C:\\Program Files\\Common Files\\VST3\\UADx Pure Plate Reverb.vst3",
      "C:\\Program Files\\Common Files\\VST3\\TONE3000.vst3",
  };
  for (const auto* path : preferred) {
    juce::File file(path);
    if (file.exists())
      return file;
  }
#endif
  return {};
}


struct TempQuickSlotDir {
  TempQuickSlotDir()
      : dir(juce::File::getSpecialLocation(juce::File::tempDirectory)
                .getChildFile("t3k-quick-slot-tests-" + juce::Uuid().toString())),
        presets(dir.getChildFile("Presets")),
        slots(dir.getChildFile("QuickSlots")) {
    dir.createDirectory();
    presets.createDirectory();
    slots.createDirectory();
  }

  ~TempQuickSlotDir() { dir.deleteRecursively(); }

  juce::File dir;
  juce::File presets;
  juce::File slots;
};

juce::ValueTree makeQuickSlotRig(const juce::String& suffix, int seed) {
  juce::ValueTree snapshot("ChainSnapshot");
  juce::ValueTree lane("ChainBlocks");
  lane.appendChild(makeNamBlockTree("amp-" + suffix, seed, seed * 100,
                                    "a2-amp-test.nam"),
                   nullptr);
  lane.appendChild(makeIrBlockTree("cab-" + suffix, seed + 1, seed * 100 + 1,
                                   "cab-ir-test.wav"),
                   nullptr);
  snapshot.appendChild(lane, nullptr);
  return snapshot;
}

void configureTestProcessor(ChainTestProcessor& processor, const TempQuickSlotDir& paths) {
  processor.setPresetStoreForTesting(paths.presets);
  processor.setQuickSlotStoreForTesting(paths.slots);
  processor.setPlayConfigDetails(2, 2, kFs, 256);
  processor.prepareToPlay(kFs, 256);
}

TEST(QuickSlotTest, StoresAndRecallsCompleteRigAndFaceplateParameters) {
  TempQuickSlotDir paths;
  ChainTestProcessor processor;
  configureTestProcessor(processor, paths);

  processor.restoreFromTree(makeQuickSlotRig("original", 1));
  ASSERT_TRUE(waitForChainLoaded(processor));

  auto* bass = processor.parameters.getParameter("toneBass");
  ASSERT_NE(bass, nullptr);
  bass->setValueNotifyingHost(0.73f);
  const float savedBass = bass->getValue();

  ASSERT_TRUE(processor.storeQuickSlot(1));
  const auto savedState = processor.getQuickSlotState();
  EXPECT_EQ(static_cast<int>(savedState.getProperty("active", 0)), 1);

  const juce::var savedSlotsValue = savedState.getProperty("slots", juce::var());
  const auto* slots = savedSlotsValue.getArray();
  ASSERT_NE(slots, nullptr);
  ASSERT_EQ(slots->size(), 4);
  EXPECT_TRUE(static_cast<bool>((*slots)[0].getProperty("stored", false)));
  EXPECT_EQ((*slots)[0].getProperty("name", juce::var()).toString(), juce::String("Quick Slot 1"));

  // Quick slots must not become normal presets or MIDI/host programs.
  const auto presetState = processor.getPresetList();
  const juce::var presetArrayValue = presetState.getProperty("presets", juce::var());
  const auto* presets = presetArrayValue.getArray();
  ASSERT_NE(presets, nullptr);
  EXPECT_TRUE(presets->isEmpty());

  // Replace the live chain and alter the parameter; recall must restore both.
  processor.restoreFromTree(makeQuickSlotRig("other", 3));
  ASSERT_TRUE(waitForChainLoaded(processor));
  bass->setValueNotifyingHost(0.21f);
  const auto otherLane = laneOf(processor.getChainState(-1), "chain");
  ASSERT_FALSE(otherLane.empty());
  EXPECT_EQ(otherLane.front(), "amp-other");

  ASSERT_TRUE(processor.loadQuickSlot(1));
  ASSERT_TRUE(waitForChainLoaded(processor));

  const auto restoredLane = laneOf(processor.getChainState(-1), "chain");
  ASSERT_FALSE(restoredLane.empty());
  EXPECT_EQ(restoredLane.front(), "amp-original");
  EXPECT_NEAR(bass->getValue(), savedBass, 1.0e-4f);
  EXPECT_EQ(static_cast<int>(processor.getQuickSlotState().getProperty("active", 0)), 1);

  // The slot contents outlive the processor instance that wrote them.
  ChainTestProcessor reopened;
  configureTestProcessor(reopened, paths);
  ASSERT_TRUE(reopened.loadQuickSlot(1));
  ASSERT_TRUE(waitForChainLoaded(reopened));
  const auto reopenedLane = laneOf(reopened.getChainState(-1), "chain");
  ASSERT_FALSE(reopenedLane.empty());
  EXPECT_EQ(reopenedLane.front(), "amp-original");
  auto* reopenedBass = reopened.parameters.getParameter("toneBass");
  ASSERT_NE(reopenedBass, nullptr);
  EXPECT_NEAR(reopenedBass->getValue(), savedBass, 1.0e-4f);

  // Clearing an active slot removes only the saved copy, not the live rig.
  const auto liveBeforeClear = laneOf(processor.getChainState(-1), "chain");
  ASSERT_TRUE(processor.clearQuickSlot(1));
  EXPECT_EQ(laneOf(processor.getChainState(-1), "chain"), liveBeforeClear);
  EXPECT_EQ(static_cast<int>(processor.getQuickSlotState().getProperty("active", 0)), 0);
  EXPECT_FALSE(processor.loadQuickSlot(1));
}

TEST(QuickSlotTest, ParksPreparedRigsAndReactivatesThemWithoutReloadingModels) {
  TempQuickSlotDir paths;
  ChainTestProcessor processor;
  configureTestProcessor(processor, paths);

  processor.restoreFromTree(makeQuickSlotRig("cache-one", 31));
  ASSERT_TRUE(waitForChainLoaded(processor));
  juce::Thread::sleep(450);
  processor.getChainState(-1);
  ASSERT_TRUE(processor.storeQuickSlot(1));

  processor.restoreFromTree(makeQuickSlotRig("cache-two", 41));
  ASSERT_TRUE(waitForChainLoaded(processor));
  juce::Thread::sleep(450);
  processor.getChainState(-1);
  ASSERT_TRUE(processor.storeQuickSlot(2));

  // The first recall builds the inactive slot from embedded model bytes
  // while the currently active slot is parked.
  ASSERT_TRUE(processor.loadQuickSlot(1));
  ASSERT_TRUE(waitForChainLoaded(processor));
  EXPECT_TRUE(processor.isQuickSlotRigCachedForTesting(2));
  EXPECT_FALSE(processor.isQuickSlotRigCachedForTesting(1));

  // Recalling slot two should activate its existing NAM/IR engines rather
  // than queueing another model restore. Slot one is parked in turn.
  ASSERT_TRUE(processor.loadQuickSlot(2));
  ASSERT_TRUE(waitForChainLoaded(processor));
  EXPECT_TRUE(processor.isQuickSlotRigCachedForTesting(1));
  EXPECT_FALSE(processor.isQuickSlotRigCachedForTesting(2));
  EXPECT_FALSE(processor.getLastChainEditMute().waitedOnLoads);

  ASSERT_TRUE(processor.loadQuickSlot(1));
  ASSERT_TRUE(waitForChainLoaded(processor));
  EXPECT_TRUE(processor.isQuickSlotRigCachedForTesting(2));
  EXPECT_FALSE(processor.isQuickSlotRigCachedForTesting(1));

  // Clearing an inactive slot also releases its prepared runtime copy.
  ASSERT_TRUE(processor.clearQuickSlot(2));
  EXPECT_FALSE(processor.isQuickSlotRigCachedForTesting(2));
}


TEST(QuickSlotTest, ParksAndReactivatesTheSameVst3Instance) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  const auto vst3File = findQuickSlotTestVst3Effect();
  if (!vst3File.exists())
    GTEST_SKIP() << "No local VST3 effect found for quick-slot cache integration test";

  TempQuickSlotDir paths;
  ChainTestProcessor processor;
  configureTestProcessor(processor, paths);
  ASSERT_NE(processor.getVst3Host(), nullptr);

  // Save an empty destination slot, then load a real installed effect into
  // slot 1. This lets the test switch away and back without replacing the
  // VST3 instance through an unrelated chain edit.
  ASSERT_TRUE(processor.storeQuickSlot(2));

  std::vector<t3k::vst3::PluginEntry> entries;
  ASSERT_TRUE(processor.getVst3Host()->scanFile(vst3File, &entries));
  ASSERT_FALSE(entries.empty());
  const auto blockId = processor.loadVst3Plugin(entries.front().identifier);
  ASSERT_FALSE(blockId.empty());

  const auto* originalInstance = processor.getVst3InstanceForTesting(blockId);
  ASSERT_NE(originalInstance, nullptr);
  ASSERT_TRUE(processor.storeQuickSlot(1));
  ASSERT_EQ(processor.getVst3InstanceForTesting(blockId), originalInstance);

  // Leave the native editor open. Switching slots must hide, not destroy,
  // the editor window so its component stays attached to the parked instance.
  ASSERT_TRUE(processor.openVst3Editor(blockId));
  EXPECT_TRUE(processor.isVst3EditorOpen(blockId));
  ASSERT_TRUE(processor.getVst3Host()->hasEditorWindow(blockId));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);

  ASSERT_TRUE(processor.loadQuickSlot(2));
  // The chain/cache switch returns while the retained native editor is still
  // visible; its hide runs on the following message-loop turn.
  EXPECT_TRUE(processor.isVst3EditorOpen(blockId));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_FALSE(processor.isVst3EditorOpen(blockId));
  EXPECT_TRUE(processor.getVst3Host()->hasEditorWindow(blockId));
  EXPECT_TRUE(processor.isQuickSlotRigCachedForTesting(1));
  EXPECT_EQ(processor.getVst3InstanceForTesting(blockId), nullptr);

  // Returning to slot 1 restores the same instance and still-owned editor.
  ASSERT_TRUE(processor.loadQuickSlot(1));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_FALSE(processor.isQuickSlotRigCachedForTesting(1));
  EXPECT_EQ(processor.getVst3InstanceForTesting(blockId), originalInstance);
  EXPECT_TRUE(processor.getVst3Host()->hasEditorWindow(blockId));
  EXPECT_FALSE(processor.isVst3EditorOpen(blockId));

  // Opening the editor again should show the retained window. Park it once
  // more, then clear the slot to verify hidden editor cleanup is not leaked.
  ASSERT_TRUE(processor.openVst3Editor(blockId));
  EXPECT_TRUE(processor.isVst3EditorOpen(blockId));
  ASSERT_TRUE(processor.loadQuickSlot(2));
  // The chain/cache switch returns while the retained native editor is still
  // visible; its hide runs on the following message-loop turn.
  EXPECT_TRUE(processor.isVst3EditorOpen(blockId));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_FALSE(processor.isVst3EditorOpen(blockId));
  EXPECT_TRUE(processor.getVst3Host()->hasEditorWindow(blockId));
  ASSERT_TRUE(processor.clearQuickSlot(1));
  EXPECT_TRUE(processor.getVst3Host()->hasEditorWindow(blockId));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_FALSE(processor.getVst3Host()->hasEditorWindow(blockId));
#endif
}

TEST(QuickSlotTest, EmptyInvalidAndCorruptSlotsFailWithoutChangingTheRig) {
  TempQuickSlotDir paths;
  ChainTestProcessor processor;
  configureTestProcessor(processor, paths);

  processor.restoreFromTree(makeQuickSlotRig("live", 5));
  ASSERT_TRUE(waitForChainLoaded(processor));
  const auto before = laneOf(processor.getChainState(-1), "chain");

  EXPECT_FALSE(processor.loadQuickSlot(1));
  EXPECT_FALSE(processor.storeQuickSlot(0));
  EXPECT_FALSE(processor.loadQuickSlot(5));

  const auto corrupt = paths.slots.getChildFile("slot-2.t3kquick");
  ASSERT_TRUE(corrupt.replaceWithText("not a TONE3000 quick-slot tree"));
  EXPECT_FALSE(processor.loadQuickSlot(2));
  EXPECT_EQ(laneOf(processor.getChainState(-1), "chain"), before);

  EXPECT_TRUE(processor.clearQuickSlot(2));
  EXPECT_FALSE(corrupt.existsAsFile());
}

TEST(QuickSlotTest, FourSlotsPersistIndependentlyAndCanBeCleared) {
  TempQuickSlotDir paths;
  ChainTestProcessor processor;
  configureTestProcessor(processor, paths);

  for (int slot = 1; slot <= TONE3000Processor::kQuickSlotCount; ++slot) {
    processor.restoreFromTree(makeQuickSlotRig("slot-" + juce::String(slot), slot * 2));
    ASSERT_TRUE(waitForChainLoaded(processor));
    ASSERT_TRUE(processor.storeQuickSlot(slot));
  }

  const auto state = processor.getQuickSlotState();
  const juce::var allSlotsValue = state.getProperty("slots", juce::var());
  const auto* slots = allSlotsValue.getArray();
  ASSERT_NE(slots, nullptr);
  ASSERT_EQ(slots->size(), 4);
  for (const auto& slot : *slots)
    EXPECT_TRUE(static_cast<bool>(slot.getProperty("stored", false)));

  // Each number recalls its own saved rig, not just a shared "last saved" copy.
  for (int slot = 1; slot <= TONE3000Processor::kQuickSlotCount; ++slot) {
    ASSERT_TRUE(processor.loadQuickSlot(slot));
    ASSERT_TRUE(waitForChainLoaded(processor));
    const auto restored = laneOf(processor.getChainState(-1), "chain");
    ASSERT_FALSE(restored.empty());
    EXPECT_EQ(restored.front(), "amp-slot-" + juce::String(slot));
  }

  ASSERT_TRUE(processor.clearQuickSlot(2));
  const auto afterClear = processor.getQuickSlotState();
  const juce::var remainingValue = afterClear.getProperty("slots", juce::var());
  const auto* remaining = remainingValue.getArray();
  ASSERT_NE(remaining, nullptr);
  EXPECT_FALSE(static_cast<bool>((*remaining)[1].getProperty("stored", true)));
  EXPECT_TRUE(static_cast<bool>((*remaining)[0].getProperty("stored", false)));
  EXPECT_TRUE(static_cast<bool>((*remaining)[2].getProperty("stored", false)));
  EXPECT_TRUE(static_cast<bool>((*remaining)[3].getProperty("stored", false)));
}

}  // namespace
