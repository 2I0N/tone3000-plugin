// Channel-local parallel routing tests.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

void seedMonoChain(ChainTestProcessor& proc, const std::vector<juce::String>& ids) {
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", false, nullptr);
  juce::ValueTree chain("ChainBlocks");
  int toneId = 1, modelId = 100;
  for (const auto& id : ids)
    chain.appendChild(makeIrBlockTree(id, toneId++, modelId++), nullptr);
  snapshot.appendChild(chain, nullptr);
  proc.restoreFromTree(snapshot);
}

}  // namespace

TEST(ChainLatencyCompensationTest, ConvertsBaseRateLatencyIntoChainRateSamples) {
  for (const int factor : {1, 2, 4, 8}) {
    EXPECT_EQ(vst3_latency_compensation::ringCapacity(factor), 96000 * factor);
    EXPECT_EQ(vst3_latency_compensation::toChainSamples(0, factor), 0);
    EXPECT_EQ(vst3_latency_compensation::toChainSamples(37, factor), 37 * factor);
    EXPECT_EQ(vst3_latency_compensation::toChainSamples(96000, factor), 96000 * factor);
    EXPECT_EQ(vst3_latency_compensation::toChainSamples(120000, factor), 96000 * factor);
  }

}

TEST(ChainParallelTest, MissingSnapshotClearsThePreviousRoutingGraph) {
  ChainTestProcessor proc;
  seedMonoChain(proc, {"blk-a", "blk-b"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  auto before = proc.getChainState(-1);
  ASSERT_TRUE(before["branch"].isObject());
  ASSERT_TRUE(before["chainHead"].isArray());

  // A state/preset created without the current ChainSnapshot child must not
  // retain routing flags or lane contents from the chain that was open first.
  juce::ValueTree missingSnapshot;
  proc.restoreFromTree(missingSnapshot);

  const auto after = proc.getChainState(-1);
  EXPECT_FALSE(after["branch"].isObject());
  EXPECT_FALSE(after["branchRight"].isObject());
  EXPECT_FALSE(after["merge"].isObject());
  EXPECT_FALSE(after["mergeRight"].isObject());
  EXPECT_EQ(laneOf(after, "chain"), (LaneIds{"+", "+", "+", "+", "+"}));
  EXPECT_FALSE(after["chainHead"].isArray());
  EXPECT_FALSE(after["chainParallel"].isArray());
  EXPECT_FALSE(after["chainTail"].isArray());
}

TEST(ChainParallelTest, CleanSlateResetsAnEmptyButStillBranchedRig) {
  ChainTestProcessor proc;
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", false, nullptr);
  snapshot.setProperty("branched", true, nullptr);
  snapshot.setProperty("branchSide", "left", nullptr);
  snapshot.appendChild(juce::ValueTree("ChainBlocks"), nullptr);
  snapshot.appendChild(juce::ValueTree("HeadChainBlocks"), nullptr);
  snapshot.appendChild(juce::ValueTree("ParallelChainBlocks"), nullptr);
  proc.restoreFromTree(snapshot);

  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  EXPECT_FALSE(static_cast<bool>(state["atDefault"]));

  ASSERT_TRUE(proc.resetToDefault());
  state = proc.getChainState(-1);
  EXPECT_TRUE(static_cast<bool>(state["atDefault"]));
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_FALSE(state["branchRight"].isObject());
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["mergeRight"].isObject());
  EXPECT_FALSE(state["chainHead"].isArray());
  EXPECT_FALSE(state["chainParallel"].isArray());
  EXPECT_FALSE(state["chainTail"].isArray());
}

TEST(ChainParallelTest, BothStereoParallelRoutesProcessAndRecombineIndependently) {
  ChainTestProcessor baseline;
  ChainTestProcessor parallel;

  // Each reference channel is Head -> one IR. The parallel rig has the same
  // Head, then identical IRs on Main and Parallel; a centred crossfade must
  // reconstruct the reference signal on each channel independently.
  seedStereoChains(baseline, {"base-left-head", "base-left-main"},
                   {"base-right-head", "base-right-main"});
  seedStereoChains(parallel, {"test-left-head", "test-left-main", "test-left-parallel"},
                   {"test-right-head", "test-right-main", "test-right-parallel"});
  ASSERT_TRUE(waitForChainLoaded(baseline));
  ASSERT_TRUE(waitForChainLoaded(parallel));

  ASSERT_TRUE(parallel.setChainBranch("left", "test-left-head"));
  ASSERT_TRUE(parallel.setChainBranch("right", "test-right-head"));
  ASSERT_TRUE(parallel.moveBlockToChain("test-left-parallel", "parallel", 0));
  ASSERT_TRUE(parallel.moveBlockToChain("test-right-parallel", "parallelRight", 0));
  ASSERT_TRUE(parallel.setChainMerge("left", "test-left-main"));
  ASSERT_TRUE(parallel.setChainMerge("right", "test-right-main"));

  baseline.setPlayConfigDetails(2, 2, kFs, 512);
  parallel.setPlayConfigDetails(2, 2, kFs, 512);
  baseline.prepareToPlay(kFs, 512);
  parallel.prepareToPlay(kFs, 512);
  ASSERT_TRUE(waitForChainLoaded(baseline));
  ASSERT_TRUE(waitForChainLoaded(parallel));

  const auto inputLeft = makeNoise(192 * 512, 901, 0.20f);
  const auto inputRight = makeNoise(192 * 512, 902, 0.20f);
  const auto [referenceLeft, referenceRight] =
      processStereoLR(baseline, inputLeft, inputRight);
  const auto [parallelLeft, parallelRight] =
      processStereoLR(parallel, inputLeft, inputRight);

  float maxLeftDiff = 0.0f, maxRightDiff = 0.0f;
  float leftPeak = 0.0f, rightPeak = 0.0f;
  constexpr size_t kSettleSamples = 48000;
  for (size_t i = kSettleSamples; i < inputLeft.size(); ++i) {
    maxLeftDiff = std::max(maxLeftDiff, std::abs(parallelLeft[i] - referenceLeft[i]));
    maxRightDiff = std::max(maxRightDiff, std::abs(parallelRight[i] - referenceRight[i]));
    leftPeak = std::max(leftPeak, std::abs(parallelLeft[i]));
    rightPeak = std::max(rightPeak, std::abs(parallelRight[i]));
  }

  EXPECT_GT(leftPeak, 1.0e-3f);
  EXPECT_GT(rightPeak, 1.0e-3f);
  EXPECT_LT(maxLeftDiff, 3.0e-4f)
      << "Left Main/Parallel failed to recombine to the reference channel";
  EXPECT_LT(maxRightDiff, 3.0e-4f)
      << "Right Main/Parallel failed to recombine to the reference channel";

  // A local merge must not disable the global Left/Right image stage. The
  // post-merge Right polarity control should still invert only the Right
  // stereo output, while Left remains unchanged.
  const auto [referenceLeftAgain, referenceRightAgain] =
      processStereoLR(baseline, inputLeft, inputRight);
  parallel.parameters.getParameter("chainInvertRight")->setValueNotifyingHost(1.0f);
  const auto [invertedLeft, invertedRight] =
      processStereoLR(parallel, inputLeft, inputRight);
  float maxImageLeftDiff = 0.0f, maxImageRightDiff = 0.0f;
  for (size_t i = kSettleSamples; i < inputLeft.size(); ++i) {
    maxImageLeftDiff = std::max(maxImageLeftDiff,
                                std::abs(invertedLeft[i] - referenceLeftAgain[i]));
    maxImageRightDiff = std::max(maxImageRightDiff,
                                 std::abs(invertedRight[i] + referenceRightAgain[i]));
  }
  EXPECT_LT(maxImageLeftDiff, 3.0e-4f)
      << "Left output changed when only Right polarity was inverted";
  EXPECT_LT(maxImageRightDiff, 3.0e-4f)
      << "Right polarity control was bypassed by channel-local merges";
}

TEST(ChainParallelTest, CanSplitAMonoChainAndClearWithoutDroppingEffects) {
  ChainTestProcessor proc;
  seedMonoChain(proc, {"blk-a", "blk-b"});

  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  EXPECT_EQ(state["branch"]["home"].toString(), "left");
  EXPECT_EQ(laneOf(state, "chainHead"), (LaneIds{"blk-a"}));
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-b", "+", "+", "+"}));
  EXPECT_TRUE(state["chainParallel"].isArray());

  ASSERT_TRUE(proc.clearChainBranch());
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_FALSE(state["chainHead"].isArray());
  EXPECT_FALSE(state["chainParallel"].isArray());
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-a", "blk-b", "+", "+", "+"}));
}

TEST(ChainParallelTest, ClearingASplitAlsoClearsItsMergeAndKeepsEveryBlock) {
  ChainTestProcessor proc;
  seedMonoChain(proc, {"blk-head", "blk-main", "blk-tail"});

  ASSERT_TRUE(proc.setChainBranch("left", "blk-head"));
  ASSERT_TRUE(proc.setChainMerge("left", "blk-main"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_EQ(laneOf(state, "chainTail").front(), "blk-tail");

  ASSERT_TRUE(proc.clearChainBranch());
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainHead"].isArray());
  EXPECT_FALSE(state["chainParallel"].isArray());
  EXPECT_FALSE(state["chainTail"].isArray());
  const auto flattened = laneOf(state, "chain");
  for (const auto* id : {"blk-head", "blk-main", "blk-tail"})
    EXPECT_NE(std::find(flattened.begin(), flattened.end(), id), flattened.end()) << id;
}

TEST(ChainParallelTest, SplittingEitherStereoChannelLeavesTheOtherLaneUntouched) {
  for (const bool splitRight : {false, true}) {
    SCOPED_TRACE(splitRight ? "right channel" : "left channel");
    ChainTestProcessor proc;
    seedStereoChains(proc, {"left-a", "left-b"}, {"right-a", "right-b"});

    const auto before = proc.getChainState(-1);
    const auto leftBefore = laneOf(before, "chain");
    const auto rightBefore = laneOf(before, "chainRight");
    ASSERT_TRUE(proc.setChainBranch(splitRight ? "right" : "left",
                                    splitRight ? "right-a" : "left-a"));

    const auto state = proc.getChainState(-1);
    if (splitRight) {
      ASSERT_TRUE(state["branchRight"].isObject());
      EXPECT_EQ(state["branchRight"]["home"].toString(), "right");
      EXPECT_EQ(laneOf(state, "chainHeadRight"), (LaneIds{"right-a"}));
      EXPECT_EQ(laneOf(state, "chain"), leftBefore);
      EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"right-b", "+", "+", "+"}));
      EXPECT_TRUE(state["chainParallelRight"].isArray());
    } else {
      ASSERT_TRUE(state["branch"].isObject());
      EXPECT_EQ(state["branch"]["home"].toString(), "left");
      EXPECT_EQ(laneOf(state, "chainHead"), (LaneIds{"left-a"}));
      EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"left-b", "+", "+", "+"}));
      EXPECT_EQ(laneOf(state, "chainRight"), rightBefore);
      EXPECT_TRUE(state["chainParallel"].isArray());
    }
  }
}

TEST(ChainParallelTest, MovingBlocksIntoParallelKeepsBothPathsDistinct) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-shared", "blk-main", "blk-main-tail"},
                   {"blk-parallel", "blk-unselected"});

  ASSERT_TRUE(proc.setChainBranch("left", "blk-shared"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel", "parallel", 0));

  const auto split = proc.getChainState(-1);
  EXPECT_EQ(laneOf(split, "chainHead"), (LaneIds{"blk-shared"}));
  EXPECT_EQ(laneOf(split, "chain"), (LaneIds{"blk-main", "blk-main-tail", "+", "+"}));
  EXPECT_EQ(laneOf(split, "chainParallel"), (LaneIds{"blk-parallel", "+", "+", "+"}));
  EXPECT_EQ(laneOf(split, "chainRight"), (LaneIds{"blk-unselected", "+", "+", "+", "+"}));

  ASSERT_TRUE(proc.clearChainBranch());
  const auto flattened = laneOf(proc.getChainState(-1), "chain");
  for (const auto* id : {"blk-shared", "blk-main", "blk-main-tail", "blk-parallel"})
    EXPECT_NE(std::find(flattened.begin(), flattened.end(), id), flattened.end()) << id;
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainRight"),
            (LaneIds{"blk-unselected", "+", "+", "+", "+"}));
}

TEST(ChainParallelTest, RightOriginSplitRemainsTheActiveMonoChainWhenStereoIsDisabled) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-left"}, {"blk-right", "blk-right-tail"});
  ASSERT_TRUE(proc.setChainBranch("right", "blk-right"));

  proc.setStereoMode(false);
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["branchRight"].isObject());
  EXPECT_EQ(state["branchRight"]["home"].toString(), "right");
  EXPECT_EQ(state["activeSide"].toString(), "right");
  EXPECT_EQ(laneOf(state, "chainHeadRight"), (LaneIds{"blk-right"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"blk-right-tail", "+", "+", "+"}));

  proc.setStereoMode(true);
  state = proc.getChainState(-1);
  EXPECT_TRUE(static_cast<bool>(state["stereoEnabled"]));
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-left", "+", "+", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"blk-right-tail", "+", "+", "+"}));
}

TEST(ChainParallelTest, ClearingARightOriginSplitInMonoKeepsTheSelectedRouteAudible) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-left"}, {"blk-right", "blk-right-tail"});
  ASSERT_TRUE(proc.setChainBranch("right", "blk-right"));

  proc.setStereoMode(false);
  ASSERT_TRUE(proc.clearChainBranch());

  auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["branchRight"].isObject());
  EXPECT_EQ(laneOf(state, "chain"),
            (LaneIds{"blk-right", "blk-right-tail", "+", "+", "+"}));

  proc.setStereoMode(true);
  state = proc.getChainState(-1);
  EXPECT_EQ(laneOf(state, "chain"),
            (LaneIds{"blk-right", "blk-right-tail", "+", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"blk-left", "+", "+", "+", "+"}));
}

TEST(ChainParallelTest, SplitBalanceChangesTheBlendBeforeDifferentPathProcessing) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, 512);
  proc.prepareToPlay(kFs, 512);

  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree("split-head", 1, 100, "cab-ir-test.wav"), nullptr);
  left.appendChild(makeIrBlockTree("split-main", 2, 101, "cab-ir-test.wav"), nullptr);
  left.appendChild(makeIrBlockTree("split-parallel", 3, 102, "reverb-ir-mono-test.wav"), nullptr);
  snapshot.appendChild(left, nullptr);
  snapshot.appendChild(juce::ValueTree("RightChainBlocks"), nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));

  ASSERT_TRUE(proc.setChainBranch("left", "split-head"));
  ASSERT_TRUE(proc.moveBlockToChain("split-parallel", "parallel", 0));
  ASSERT_TRUE(proc.setChainMerge("left", "split-main"));
  ASSERT_TRUE(waitForChainLoaded(proc));

  const auto inputLeft = makeNoise(192 * 512, 904, 0.20f);
  const std::vector<float> inputRight(inputLeft.size(), 0.0f);

  ASSERT_TRUE(proc.setChainBranchBalance(0.20f, "left"));
  const auto mainFavoured = processStereoLR(proc, inputLeft, inputRight);

  ASSERT_TRUE(proc.setChainBranchBalance(0.80f, "left"));
  const auto parallelFavoured = processStereoLR(proc, inputLeft, inputRight);

  float maxDifference = 0.0f;
  constexpr size_t kSettleSamples = 48000;
  for (size_t i = kSettleSamples; i < inputLeft.size(); ++i)
    maxDifference = std::max(maxDifference,
                             std::abs(mainFavoured.first[i] - parallelFavoured.first[i]));

  EXPECT_GT(maxDifference, 1.0e-3f)
      << "Changing split balance must change the blend when Main and Parallel use different IRs";
}

TEST(ChainParallelTest, SplitBalanceSweepDoesNotDropIdenticalPaths) {
  constexpr int blockSize = 512;
  constexpr int numBlocks = 192;
  const auto input = makeNoise(numBlocks * blockSize, 714, 0.20f);
  const std::vector<float> silence(input.size(), 0.0f);

  ChainTestProcessor reference;
  ChainTestProcessor parallel;
  seedMonoChain(reference, {"balance-ref-head", "balance-ref-main"});
  seedMonoChain(parallel, {"balance-test-head", "balance-test-main", "balance-test-parallel"});
  ASSERT_TRUE(waitForChainLoaded(reference));
  ASSERT_TRUE(waitForChainLoaded(parallel));

  ASSERT_TRUE(parallel.setChainBranch("left", "balance-test-head"));
  ASSERT_TRUE(parallel.moveBlockToChain("balance-test-parallel", "parallel", 0));
  ASSERT_TRUE(waitForChainLoaded(parallel));

  reference.setPlayConfigDetails(2, 2, kFs, blockSize);
  parallel.setPlayConfigDetails(2, 2, kFs, blockSize);
  reference.prepareToPlay(kFs, blockSize);
  parallel.prepareToPlay(kFs, blockSize);
  ASSERT_TRUE(waitForChainLoaded(reference));
  ASSERT_TRUE(waitForChainLoaded(parallel));

  const auto [referenceLeft, referenceRight] =
      processStereoLR(reference, input, silence, blockSize);

  std::vector<float> actual(input.size(), 0.0f);
  juce::AudioBuffer<float> buffer(2, blockSize);
  juce::MidiBuffer midi;
  for (int block = 0; block < numBlocks; ++block) {
    // Sweep from fully Main to fully Parallel. Both branches use the same
    // linear IR, so complementary split sends plus the centred merge must
    // reconstruct the reference without a level dip during the drag.
    const float balance = static_cast<float>(block) / static_cast<float>(numBlocks - 1);
    parallel.setChainBranchBalance(balance, "left");
    const int offset = block * blockSize;
    buffer.copyFrom(0, 0, input.data() + offset, blockSize);
    buffer.copyFrom(1, 0, silence.data() + offset, blockSize);
    parallel.processBlock(buffer, midi);
    std::copy(buffer.getReadPointer(0), buffer.getReadPointer(0) + blockSize,
              actual.begin() + offset);
  }

  float maxDiff = 0.0f;
  constexpr size_t settle = 48000;
  for (size_t i = settle; i < actual.size(); ++i)
    maxDiff = std::max(maxDiff, std::abs(actual[i] - referenceLeft[i]));

  EXPECT_LT(maxDiff, 3.0e-4f)
      << "Moving split balance should not create a dropout when both paths are identical";
}

TEST(ChainParallelTest, SplitBalanceEndpointsIsolateTheSelectedPath) {
  constexpr int blockSize = 512;
  const auto input = makeNoise(192 * blockSize, 913, 0.20f);
  const std::vector<float> silence(input.size(), 0.0f);

  const auto preparePath = [&](ChainTestProcessor& proc, const char* headId,
                               const char* secondId, const char* secondIr) {
    proc.setPlayConfigDetails(2, 2, kFs, blockSize);
    proc.prepareToPlay(kFs, blockSize);
    juce::ValueTree snapshot("ChainSnapshot");
    snapshot.setProperty("stereoEnabled", false, nullptr);
    juce::ValueTree chain("ChainBlocks");
    chain.appendChild(makeIrBlockTree(headId, 1, 100, "cab-ir-test.wav"), nullptr);
    chain.appendChild(makeIrBlockTree(secondId, 2, 101, secondIr), nullptr);
    snapshot.appendChild(chain, nullptr);
    proc.restoreFromTree(snapshot);
    EXPECT_TRUE(waitForChainLoaded(proc));
  };

  ChainTestProcessor mainReference;
  preparePath(mainReference, "ref-main-head", "ref-main", "cab-ir-test.wav");

  ChainTestProcessor parallelReference;
  preparePath(parallelReference, "ref-par-head", "ref-parallel", "reverb-ir-mono-test.wav");

  ChainTestProcessor mainEndpoint;
  preparePath(mainEndpoint, "split-main-head", "split-main", "cab-ir-test.wav");
  ASSERT_TRUE(mainEndpoint.setChainBranch("left", "split-main-head"));
  ASSERT_TRUE(mainEndpoint.setChainBranchBalance(0.0f, "left"));

  ChainTestProcessor parallelEndpoint;
  preparePath(parallelEndpoint, "split-par-head", "split-parallel", "reverb-ir-mono-test.wav");
  ASSERT_TRUE(parallelEndpoint.setChainBranch("left", "split-par-head"));
  ASSERT_TRUE(parallelEndpoint.moveBlockToChain("split-parallel", "parallel", 0));
  ASSERT_TRUE(parallelEndpoint.setChainBranchBalance(1.0f, "left"));

  const auto [refMain, refMainRight] = processStereoLR(mainReference, input, silence);
  const auto [refParallel, refParallelRight] = processStereoLR(parallelReference, input, silence);
  const auto [onlyMain, onlyMainRight] = processStereoLR(mainEndpoint, input, silence);
  const auto [onlyParallel, onlyParallelRight] = processStereoLR(parallelEndpoint, input, silence);

  float mainError = 0.0f, parallelError = 0.0f;
  constexpr size_t settle = 48000;
  for (size_t i = settle; i < input.size(); ++i) {
    mainError = std::max(mainError, std::abs(onlyMain[i] - refMain[i]));
    parallelError = std::max(parallelError, std::abs(onlyParallel[i] - refParallel[i]));
    EXPECT_NEAR(onlyMainRight[i], refMainRight[i], 1.0e-5f);
    EXPECT_NEAR(onlyParallelRight[i], refParallelRight[i], 1.0e-5f);
  }

  EXPECT_LT(mainError, 3.0e-4f)
      << "At split balance 0, only Main should contribute to the merge";
  EXPECT_LT(parallelError, 3.0e-4f)
      << "At split balance 1, only Parallel should contribute to the merge";
}

TEST(ChainParallelTest, SplitAndMergeBalancesAreIndependentUndoableState) {
  ChainTestProcessor proc;
  seedMonoChain(proc, {"blk-a"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));

  ASSERT_TRUE(proc.setChainBranchBalance(0.25f));
  ASSERT_TRUE(proc.setChainMergeBalance(0.80f));
  auto state = proc.getChainState(-1);
  EXPECT_NEAR(static_cast<double>(state["branch"]["splitBalance"]), 0.25, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.80, 1e-6);

  ASSERT_TRUE(proc.undoChain());
  state = proc.getChainState(-1);
  EXPECT_NEAR(static_cast<double>(state["branch"]["splitBalance"]), 0.25, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.50, 1e-6);

  ASSERT_TRUE(proc.redoChain());
  state = proc.getChainState(-1);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.80, 1e-6);
}


TEST(ChainParallelTest, MonoModeSelectsLeftWhenBothStereoRoutesWereSplit) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"left-prefix", "left-main"}, {"right-prefix", "right-main"});
  ASSERT_TRUE(proc.setChainBranch("left", "left-prefix"));
  ASSERT_TRUE(proc.setChainBranch("right", "right-prefix"));
  proc.setActiveEditChain("right");

  proc.setStereoMode(false);
  const auto state = proc.getChainState(-1);
  EXPECT_EQ(state["activeSide"].toString(), "left");
  EXPECT_TRUE(state["branch"].isObject());
  EXPECT_TRUE(state["branchRight"].isObject());
}

TEST(ChainParallelTest, BothStereoChannelsCanSplitMergeAndPersistIndependently) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"left-prefix", "left-main"}, {"right-prefix", "right-main"});

  ASSERT_TRUE(proc.setChainBranch("left", "left-prefix"));
  ASSERT_TRUE(proc.setChainBranch("right", "right-prefix"));

  auto state = proc.getChainState(-1);
  EXPECT_EQ(state["activeSide"].toString(), "right");
  ASSERT_TRUE(state["branch"].isObject());
  ASSERT_TRUE(state["branchRight"].isObject());
  EXPECT_EQ(laneOf(state, "chainHead"), (LaneIds{"left-prefix"}));
  EXPECT_EQ(laneOf(state, "chainHeadRight"), (LaneIds{"right-prefix"}));
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"left-main", "+", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"right-main", "+", "+", "+"}));
  EXPECT_TRUE(state["chainParallel"].isArray());
  EXPECT_TRUE(state["chainParallelRight"].isArray());

  ASSERT_TRUE(proc.setChainMerge("left", "left-main"));
  ASSERT_TRUE(proc.setChainMerge("right", "right-main"));
  ASSERT_TRUE(proc.setChainBranchBalance(0.20f, "left"));
  ASSERT_TRUE(proc.setChainBranchBalance(0.80f, "right"));
  ASSERT_TRUE(proc.setChainMergeBalance(0.30f, "left"));
  ASSERT_TRUE(proc.setChainMergeBalance(0.70f, "right"));

  state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  ASSERT_TRUE(state["mergeRight"].isObject());
  EXPECT_NEAR(static_cast<double>(state["branch"]["splitBalance"]), 0.20, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["splitBalance"]), 0.80, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.30, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["mergeBalance"]), 0.70, 1e-6);
  EXPECT_TRUE(state["chainTail"].isArray());
  EXPECT_TRUE(state["chainTailRight"].isArray());

  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor restored;
  restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  state = restored.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  ASSERT_TRUE(state["branchRight"].isObject());
  ASSERT_TRUE(state["merge"].isObject());
  ASSERT_TRUE(state["mergeRight"].isObject());
  EXPECT_NEAR(static_cast<double>(state["branch"]["splitBalance"]), 0.20, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["splitBalance"]), 0.80, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.30, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["mergeBalance"]), 0.70, 1e-6);

  ASSERT_TRUE(restored.clearChainMerge("right"));
  ASSERT_TRUE(restored.clearChainBranch("right"));
  state = restored.getChainState(-1);
  EXPECT_TRUE(state["branch"].isObject());
  EXPECT_TRUE(state["merge"].isObject());
  EXPECT_FALSE(state["branchRight"].isObject());
  EXPECT_FALSE(state["mergeRight"].isObject());
}

TEST(ChainParallelTest, ParallelLaneAndBalancesSurviveAStateRoundTrip) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-shared", "blk-main"}, {"blk-parallel", "blk-leftover"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-shared"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel", "parallel", 0));
  ASSERT_TRUE(proc.setChainMergeBalance(0.72f));
  ASSERT_TRUE(proc.setChainBranchBalance(0.31f));

  juce::MemoryBlock saved;
  proc.getStateInformation(saved);

  ChainTestProcessor restored;
  restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  const auto state = restored.getChainState(-1);
  ASSERT_TRUE(state["branch"].isObject());
  EXPECT_EQ(state["branch"]["home"].toString(), "left");
  EXPECT_NEAR(static_cast<double>(state["branch"]["splitBalance"]), 0.31, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branch"]["mergeBalance"]), 0.72, 1e-6);
  EXPECT_EQ(laneOf(state, "chainHead"), (LaneIds{"blk-shared"}));
  EXPECT_EQ(laneOf(state, "chainParallel"), (LaneIds{"blk-parallel", "+", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"blk-leftover", "+", "+", "+", "+"}));
}
