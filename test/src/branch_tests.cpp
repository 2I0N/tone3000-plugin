// Channel-local parallel routing tests.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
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
