#include <gtest/gtest.h>
#include <cmath>
#include <vector>
#include "Processor.h"
#include "Vst3Host.h"

namespace {

// Find a simple, reliable installed VST3 effect on this machine for real
// end-to-end hosting tests. Falls back gracefully if none exist.
juce::File findTestableVst3Effect() {
#if JUCE_WINDOWS
  const std::vector<const char*> preferred = {
      "C:\\Program Files\\Common Files\\VST3\\Focusrite Red 2 EQ.vst3",
      "C:\\Program Files\\Common Files\\VST3\\Saturation Knob.vst3",
      "C:\\Program Files\\Common Files\\VST3\\TONE3000.vst3",
  };
  for (const auto* path : preferred) {
    juce::File f(path);
    if (f.exists())
      return f;
  }
#endif
  return {};
}

juce::var findBlockInChain(const juce::var& chainState, const std::string& blockId) {
  const auto* arr = chainState["chain"].getArray();
  if (arr == nullptr)
    return {};
  for (const auto& item : *arr) {
    if (item["blockId"].toString().toStdString() == blockId)
      return item;
  }
  return {};
}

}  // namespace

TEST(Vst3HostTest, HostingManagerIsAvailableAndSerializesMissingPlugin) {
  TONE3000Processor proc;
  proc.prepareToPlay(48000.0, 256);

#if T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3
  EXPECT_TRUE(proc.isVst3HostingEnabled());
  ASSERT_NE(proc.getVst3Host(), nullptr);

  // Verify missing plugin detection via HostManager directly.
  bool missing = false;
  juce::String error;
  auto inst = proc.getVst3Host()->createInstanceByIdentifier(
      "VST3-nonexistent-00000000-00000000", {},
      "C:\\nonexistent\\path\\MissingEffect.vst3", 48000.0, 256, missing, error);
  EXPECT_EQ(inst, nullptr);
  EXPECT_TRUE(missing);
  EXPECT_TRUE(error.isNotEmpty());
#else
  EXPECT_FALSE(proc.isVst3HostingEnabled());
#endif
}

TEST(Vst3HostTest, LoadProcessSaveRestoreAndRemoveRealVst3Effect) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  const juce::File vst3File = findTestableVst3Effect();
  if (!vst3File.exists())
    GTEST_SKIP() << "No local VST3 effect found for integration test";

  TONE3000Processor proc;
  proc.setRateAndBufferSizeDetails(48000.0, 256);
  proc.prepareToPlay(48000.0, 256);
  // Bypass input gate and tone stack for clean signal checks.
  if (auto* p = proc.parameters.getParameter("gateEnabled"))
    p->setValueNotifyingHost(0.0f);
  if (auto* p = proc.parameters.getParameter("toneEqEnabled"))
    p->setValueNotifyingHost(0.0f);

  std::vector<t3k::vst3::PluginEntry> entries;
  ASSERT_TRUE(proc.getVst3Host()->scanFile(vst3File, &entries));
  ASSERT_FALSE(entries.empty());

  const auto& chosen = entries[0];
  const std::string blockId = proc.loadVst3Plugin(chosen.identifier);
  ASSERT_FALSE(blockId.empty()) << "Failed to load " << chosen.name;

  // Verify chain state exposes VST3 metadata.
  const juce::var state1 = proc.getChainState(-1);
  const juce::var blockVar = findBlockInChain(state1, blockId);
  ASSERT_TRUE(blockVar.isObject());
  EXPECT_EQ(blockVar["kind"].toString(), "tone");
  EXPECT_EQ(blockVar["tone"]["format"].toString(), "vst3");
  EXPECT_EQ(blockVar["tone"]["title"].toString(), chosen.name);
  EXPECT_TRUE(static_cast<bool>(blockVar["loaded"]));
  EXPECT_FALSE(static_cast<bool>(blockVar["vst3Missing"]));

  // Process several blocks of a 440 Hz sine wave and verify finite, non-silent output.
  juce::AudioBuffer<float> buf(2, 256);
  juce::MidiBuffer midi;
  double phase = 0.0;
  const double dPhase = 2.0 * juce::MathConstants<double>::pi * 440.0 / 48000.0;
  float maxAbs = 0.0f;
  for (int block = 0; block < 16; ++block) {
    for (int i = 0; i < 256; ++i) {
      const float s = static_cast<float>(0.25 * std::sin(phase));
      phase += dPhase;
      buf.setSample(0, i, s);
      buf.setSample(1, i, s);
    }
    proc.processBlock(buf, midi);
    for (int ch = 0; ch < 2; ++ch) {
      for (int i = 0; i < 256; ++i) {
        const float y = buf.getSample(ch, i);
        ASSERT_TRUE(std::isfinite(y)) << "Non-finite output sample at block " << block;
        maxAbs = std::max(maxAbs, std::abs(y));
      }
    }
  }
  EXPECT_GT(maxAbs, 0.001f) << "Expected non-silent audio through " << chosen.name;

  // Verify state save/restore round-trips the VST3 block.
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ASSERT_GT(saved.getSize(), 0u);

  TONE3000Processor restored;
  restored.prepareToPlay(48000.0, 256);
  restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  // Pump message loop so async VST3 restore runs.
  juce::MessageManager::getInstance()->runDispatchLoopUntil(250);

  const juce::var restoredState = restored.getChainState(-1);
  const juce::var restoredBlock = findBlockInChain(restoredState, blockId);
  ASSERT_TRUE(restoredBlock.isObject());
  EXPECT_EQ(restoredBlock["vst3Identifier"].toString(), chosen.identifier);
  EXPECT_EQ(restoredBlock["tone"]["title"].toString(), chosen.name);

  // Verify removal cleanly detaches the hosted VST3 block.
  EXPECT_TRUE(proc.removeChainBlock(blockId));
  EXPECT_FALSE(findBlockInChain(proc.getChainState(-1), blockId).isObject());
  EXPECT_EQ(proc.computeVst3LatencySamples(), 0);
#endif
}

TEST(Vst3HostTest, AsyncEditorCloseRetainsPluginInstanceUntilWindowIsDestroyed) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  const juce::File vst3File = findTestableVst3Effect();
  if (!vst3File.exists())
    GTEST_SKIP() << "No local VST3 effect found for async editor teardown test";

  TONE3000Processor proc;
  proc.setRateAndBufferSizeDetails(48000.0, 256);
  proc.prepareToPlay(48000.0, 256);
  auto* host = proc.getVst3Host();
  ASSERT_NE(host, nullptr);

  std::vector<t3k::vst3::PluginEntry> entries;
  ASSERT_TRUE(host->scanFile(vst3File, &entries));
  ASSERT_FALSE(entries.empty());

  juce::String error;
  auto instance = host->createInstance(entries.front(), 48000.0, 256, error);
  ASSERT_NE(instance, nullptr) << error;
  instance->setRateAndBufferSizeDetails(48000.0, 256);
  instance->prepareToPlay(48000.0, 256);

  auto retainedInstance = std::make_shared<std::unique_ptr<juce::AudioPluginInstance>>(
      std::move(instance));
  std::weak_ptr<std::unique_ptr<juce::AudioPluginInstance>> weakInstance = retainedInstance;
  const std::string blockId = "async-editor-close-test";
  ASSERT_TRUE(host->openEditor(blockId, entries.front().name, retainedInstance->get()));
  ASSERT_TRUE(host->hasEditorWindow(blockId));

  ASSERT_TRUE(host->closeEditorsAsync({blockId}, retainedInstance));
  retainedInstance.reset();
  EXPECT_FALSE(weakInstance.expired());
  EXPECT_TRUE(host->hasEditorWindow(blockId));

  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_FALSE(host->hasEditorWindow(blockId));
  EXPECT_TRUE(weakInstance.expired());
#endif
}

TEST(Vst3HostTest, MissingPluginStateIsPreservedAndFlaggedOnRestore) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  // Build a binary TONE3000State containing a VST3 block whose file does not exist.
  juce::ValueTree state("TONE3000State");
  state.setProperty("schemaVersion", 1, nullptr);

  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", false, nullptr);

  juce::ValueTree blocks("ChainBlocks");
  juce::ValueTree vst3Block("ChainBlock");
  const std::string fakeId = "missing-vst3-block-001";
  vst3Block.setProperty("id", juce::String(fakeId), nullptr);
  vst3Block.setProperty("type", "vst3", nullptr);
  vst3Block.setProperty("enabled", true, nullptr);
  vst3Block.setProperty("inputGain", 0.5, nullptr);
  vst3Block.setProperty("outputGain", 0.5, nullptr);
  vst3Block.setProperty("mix", 0.75, nullptr);
  vst3Block.setProperty("vst3Identifier", "VST3-GonePlugin-deadbeef-01020304", nullptr);
  vst3Block.setProperty("vst3Name", "Gone Delay", nullptr);
  vst3Block.setProperty("vst3Manufacturer", "Acme Audio", nullptr);
  vst3Block.setProperty("vst3FilePath", "C:\\Nonexistent\\Gone Delay.vst3", nullptr);

  juce::MemoryBlock fakePluginState;
  const char payload[] = "FAKE_VST3_STATE_V1";
  fakePluginState.append(payload, sizeof(payload));
  juce::ValueTree stateNode("Vst3State");
  stateNode.setProperty("data", juce::var(fakePluginState), nullptr);
  vst3Block.appendChild(stateNode, nullptr);
  blocks.appendChild(vst3Block, nullptr);
  snapshot.appendChild(blocks, nullptr);
  state.appendChild(snapshot, nullptr);

  juce::MemoryBlock serialized;
  {
    juce::MemoryOutputStream out(serialized, false);
    const char magic[] = {'T', '3', 'K', 'B'};
    out.write(magic, sizeof(magic));
    state.writeToStream(out);
  }

  TONE3000Processor proc;
  proc.setRateAndBufferSizeDetails(48000.0, 256);
  proc.prepareToPlay(48000.0, 256);
  proc.setStateInformation(serialized.getData(), static_cast<int>(serialized.getSize()));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(250);

  const juce::var cs = proc.getChainState(-1);
  const juce::var blockVar = findBlockInChain(cs, fakeId);
  ASSERT_TRUE(blockVar.isObject());
  EXPECT_EQ(blockVar["tone"]["title"].toString(), "Gone Delay");
  EXPECT_TRUE(static_cast<bool>(blockVar["vst3Missing"]));
  EXPECT_TRUE(static_cast<bool>(blockVar["loadFailed"]));
  EXPECT_FALSE(static_cast<bool>(blockVar["loaded"]));
  EXPECT_TRUE(blockVar["vst3Error"].toString().isNotEmpty());

  // Re-saving must preserve the missing block's identity and original state bytes.
  juce::MemoryBlock resaved;
  proc.getStateInformation(resaved);
  ASSERT_GT(resaved.getSize(), 4u);
  const juce::ValueTree reparsed = juce::ValueTree::readFromData(
      static_cast<const char*>(resaved.getData()) + 4, resaved.getSize() - 4);
  ASSERT_TRUE(reparsed.isValid());
  const auto savedBlock =
      reparsed.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  EXPECT_EQ(savedBlock.getProperty("vst3Name").toString(), "Gone Delay");
  EXPECT_EQ(savedBlock.getProperty("vst3Identifier").toString(),
            "VST3-GonePlugin-deadbeef-01020304");
  const auto* savedRaw = savedBlock.getChildWithName("Vst3State")["data"].getBinaryData();
  ASSERT_NE(savedRaw, nullptr);
  EXPECT_EQ(savedRaw->getSize(), sizeof(payload));
  EXPECT_EQ(std::memcmp(savedRaw->getData(), payload, sizeof(payload)), 0);

  // Audio must still pass cleanly (dry/bypass) without NaNs or crashes.
  juce::AudioBuffer<float> buf(2, 256);
  juce::MidiBuffer midi;
  for (int i = 0; i < 256; ++i) {
    buf.setSample(0, i, 0.25f);
    buf.setSample(1, i, 0.25f);
  }
  proc.processBlock(buf, midi);
  for (int i = 0; i < 256; ++i) {
    EXPECT_TRUE(std::isfinite(buf.getSample(0, i))) << "sample0=" << buf.getSample(0, i);
    EXPECT_TRUE(std::isfinite(buf.getSample(1, i))) << "sample1=" << buf.getSample(1, i);
  }
#endif
}

TEST(Vst3HostTest, RealVst3ProcessesAtOversampledChainRateAndMixBypass) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  const juce::File vst3File = findTestableVst3Effect();
  if (!vst3File.exists())
    GTEST_SKIP() << "No local VST3 effect found for integration test";

  TONE3000Processor proc;
  proc.setRateAndBufferSizeDetails(48000.0, 256);
  proc.prepareToPlay(48000.0, 256);
  if (auto* p = proc.parameters.getParameter("gateEnabled"))
    p->setValueNotifyingHost(0.0f);
  if (auto* p = proc.parameters.getParameter("toneEqEnabled"))
    p->setValueNotifyingHost(0.0f);
  if (auto* p = proc.parameters.getParameter("osEnabled"))
    p->setValueNotifyingHost(1.0f);
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);

  std::vector<t3k::vst3::PluginEntry> entries;
  ASSERT_TRUE(proc.getVst3Host()->scanFile(vst3File, &entries));
  ASSERT_FALSE(entries.empty());

  const std::string blockId = proc.loadVst3Plugin(entries[0].identifier);
  ASSERT_FALSE(blockId.empty());

  // Process under 2x oversampling (VST3 runs inside its 48 kHz base-rate island).
  juce::AudioBuffer<float> buf(2, 256);
  juce::MidiBuffer midi;
  double phase = 0.0;
  const double dPhase = 2.0 * juce::MathConstants<double>::pi * 440.0 / 48000.0;
  float maxAbs = 0.0f;
  for (int block = 0; block < 12; ++block) {
    for (int i = 0; i < 256; ++i) {
      const float s = static_cast<float>(0.25 * std::sin(phase));
      phase += dPhase;
      buf.setSample(0, i, s);
      buf.setSample(1, i, s);
    }
    proc.processBlock(buf, midi);
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < 256; ++i) {
        ASSERT_TRUE(std::isfinite(buf.getSample(ch, i)));
        maxAbs = std::max(maxAbs, std::abs(buf.getSample(ch, i)));
      }
  }
  EXPECT_GT(maxAbs, 0.001f);

  // Bypass toggle & mix change must keep output clean and finite.
  EXPECT_TRUE(proc.setBlockParam(blockId, "mix", 0.5));
  EXPECT_TRUE(proc.setBlockParam(blockId, "enabled", 0.0));
  for (int block = 0; block < 8; ++block) {
    buf.clear();
    proc.processBlock(buf, midi);
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < 256; ++i)
        ASSERT_TRUE(std::isfinite(buf.getSample(ch, i)));
  }

  EXPECT_TRUE(proc.removeChainBlock(blockId));
#endif
}

TEST(Vst3HostTest, RealVst3EditorCanOpenAndCloseOnMessageThread) {
#if !(T3K_VST3_HOSTING && JUCE_PLUGINHOST_VST3)
  GTEST_SKIP() << "VST3 hosting disabled in this build";
#else
  const juce::File vst3File = findTestableVst3Effect();
  if (!vst3File.exists())
    GTEST_SKIP() << "No local VST3 effect found for integration test";

  TONE3000Processor proc;
  proc.prepareToPlay(48000.0, 256);

  std::vector<t3k::vst3::PluginEntry> entries;
  ASSERT_TRUE(proc.getVst3Host()->scanFile(vst3File, &entries));
  ASSERT_FALSE(entries.empty());

  const std::string blockId = proc.loadVst3Plugin(entries[0].identifier);
  ASSERT_FALSE(blockId.empty());

  EXPECT_TRUE(proc.openVst3Editor(blockId));
  EXPECT_TRUE(proc.isVst3EditorOpen(blockId));
  juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
  EXPECT_TRUE(proc.closeVst3Editor(blockId));
  EXPECT_FALSE(proc.isVst3EditorOpen(blockId));
  EXPECT_TRUE(proc.removeChainBlock(blockId));
#endif
}
