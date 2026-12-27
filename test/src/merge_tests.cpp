// Parallel merge and old-snapshot migration tests.
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>

TEST(ChainStereoMergeTest, MergeWithoutASplitJoinsBothStereoChannelsIntoSharedTail) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-left", "blk-left-tail"}, {"blk-right", "blk-right-tail"});

  ASSERT_TRUE(proc.setChainMerge("left", "blk-left"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_TRUE(static_cast<bool>(state["merge"]["global"]));
  EXPECT_EQ(state["merge"]["home"].toString(), "left");
  EXPECT_EQ(laneOf(state, "chainTail").front(), "blk-left-tail");
  EXPECT_EQ(laneOf(state, "chain").front(), "blk-left");
  EXPECT_EQ(laneOf(state, "chainRight").front(), "blk-right");

  // A global stereo merge and channel-local splits are mutually exclusive.
  EXPECT_FALSE(proc.setChainBranch("left", "blk-left"));

  // The shared merge can be removed from its single junction even when the
  // caller identifies the other stereo lane.
  ASSERT_TRUE(proc.clearChainMerge("right"));
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainTail"].isArray());
  const auto leftAfterClear = laneOf(state, "chain");
  EXPECT_NE(std::find(leftAfterClear.begin(), leftAfterClear.end(), "blk-left-tail"),
            leftAfterClear.end());

  // Undo restores the global routing marker and the separate shared suffix.
  ASSERT_TRUE(proc.undoChain());
  state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_TRUE(static_cast<bool>(state["merge"]["global"]));
  EXPECT_EQ(laneOf(state, "chainTail").front(), "blk-left-tail");
}

TEST(ChainStereoMergeTest, LeavingStereoModeReturnsTheSharedTailToItsSourceChannel) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-left", "blk-left-tail"}, {"blk-right", "blk-right-tail"});
  ASSERT_TRUE(proc.setChainMerge("left", "blk-left"));

  proc.setStereoMode(false);
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainTail"].isArray());
  const auto left = laneOf(state, "chain");
  EXPECT_NE(std::find(left.begin(), left.end(), "blk-left-tail"), left.end());
}

TEST(ChainParallelMergeTest, MergeRejectsAJoinBeforeTheOtherPathHasReachedIt) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-shared", "blk-main", "blk-main-tail"},
                   {"blk-parallel-a", "blk-parallel-b", "blk-unselected"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-shared"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel-a", "parallel", 0));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel-b", "parallel", 1));

  EXPECT_FALSE(proc.setChainMerge("left", "blk-main"));
  EXPECT_FALSE(proc.getChainState(-1)["merge"].isObject());

  ASSERT_TRUE(proc.setChainMerge("left", "blk-main-tail"));
  const auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_FALSE(static_cast<bool>(state["merge"]["fromParallel"]));
  EXPECT_EQ(laneOf(state, "chainParallel"),
            (LaneIds{"blk-parallel-a", "blk-parallel-b"}));
  EXPECT_TRUE(state["chainTail"].isArray());
}

TEST(ChainParallelMergeTest, MergeCanBePlacedOnTheParallelPathAndRemoved) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-shared", "blk-main"}, {"blk-parallel", "blk-other"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-shared"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel", "parallel", 0));

  ASSERT_TRUE(proc.setChainMerge("parallel", "blk-parallel"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_TRUE(static_cast<bool>(state["merge"]["fromParallel"]));
  EXPECT_TRUE(state["chainTail"].isArray());

  ASSERT_TRUE(proc.clearChainMerge());
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainTail"].isArray());
  EXPECT_EQ(laneOf(state, "chainParallel"), (LaneIds{"blk-parallel", "+", "+", "+"}));

  ASSERT_TRUE(proc.undoChain());
  EXPECT_TRUE(proc.getChainState(-1)["merge"].isObject());
}

TEST(ChainParallelMergeTest, ClearingAMergeReturnsTheSuffixToItsOriginalPath) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-shared", "blk-main", "blk-tail"},
                   {"blk-parallel", "blk-unselected"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-shared"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-parallel", "parallel", 0));

  ASSERT_TRUE(proc.setChainMerge("left", "blk-main"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_EQ(laneOf(state, "chainTail").front(), "blk-tail");

  ASSERT_TRUE(proc.clearChainMerge());
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-main", "blk-tail", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainParallel"), (LaneIds{"blk-parallel", "+", "+", "+"}));
  EXPECT_TRUE(proc.clearChainBranch());
}

TEST(ChainStereoMergeTest, RightOriginTailIsPromotedIntoTheMonoChain) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-left", "blk-left-tail"}, {"blk-right", "blk-right-tail"});
  ASSERT_TRUE(proc.setChainMerge("right", "blk-right"));

  proc.setStereoMode(false);
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainTail"].isArray());

  const auto mono = laneOf(state, "chain");
  EXPECT_NE(std::find(mono.begin(), mono.end(), "blk-right"), mono.end());
  EXPECT_NE(std::find(mono.begin(), mono.end(), "blk-right-tail"), mono.end());
  EXPECT_EQ(laneOf(state, "chainRight").front(), "blk-left");
}

TEST(ChainSnapshotMigrationTest, NewGlobalStereoMergeKeepsItsSharedTailAndHome) {
  ChainTestProcessor proc;
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  snapshot.setProperty("merged", true, nullptr);
  snapshot.setProperty("mergeGlobal", true, nullptr);
  snapshot.setProperty("mergeSide", "right", nullptr);

  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree("left-main", 21, 221), nullptr);
  snapshot.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  right.appendChild(makeIrBlockTree("right-main", 22, 222), nullptr);
  snapshot.appendChild(right, nullptr);
  juce::ValueTree tail("TailChainBlocks");
  tail.appendChild(makeIrBlockTree("right-tail", 23, 223), nullptr);
  snapshot.appendChild(tail, nullptr);

  proc.restoreFromTree(snapshot);
  const auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["merge"].isObject());
  EXPECT_TRUE(static_cast<bool>(state["merge"]["global"]));
  EXPECT_EQ(state["merge"]["home"].toString(), "right");
  EXPECT_EQ(laneOf(state, "chainTail").front(), "right-tail");
  EXPECT_EQ(laneOf(state, "chainRight").front(), "right-main");
}

TEST(ChainSnapshotMigrationTest, OldSharedStereoRoutingIsFlattenedWithoutDroppingBlocks) {
  ChainTestProcessor proc;
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  snapshot.setProperty("branched", true, nullptr);
  snapshot.setProperty("branchSide", "left", nullptr);
  snapshot.setProperty("merged", true, nullptr);
  snapshot.setProperty("mergeSide", "left", nullptr);

  juce::ValueTree head("HeadChainBlocks");
  head.appendChild(makeIrBlockTree("blk-head", 1, 100), nullptr);
  snapshot.appendChild(head, nullptr);
  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree("blk-left", 2, 101), nullptr);
  snapshot.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  right.appendChild(makeIrBlockTree("blk-right", 3, 102), nullptr);
  snapshot.appendChild(right, nullptr);
  juce::ValueTree tail("TailChainBlocks");
  tail.appendChild(makeIrBlockTree("blk-tail", 4, 103), nullptr);
  snapshot.appendChild(tail, nullptr);

  proc.restoreFromTree(snapshot);
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_FALSE(state["merge"].isObject());
  EXPECT_FALSE(state["chainHead"].isArray());
  EXPECT_FALSE(state["chainTail"].isArray());
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-head", "blk-left", "blk-tail", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chainRight"), (LaneIds{"blk-right", "+", "+", "+", "+"}));
}

TEST(ChainParallelMergeTest, RightRouteCanMergeFromParallelAndRestoreItsOwnSuffix) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"left-a", "left-b"}, {"right-a", "right-parallel", "right-tail"});
  ASSERT_TRUE(proc.setChainBranch("left", "left-a"));
  ASSERT_TRUE(proc.setChainBranch("right", "right-a"));
  ASSERT_TRUE(proc.moveBlockToChain("right-parallel", "parallelRight", 0));
  ASSERT_TRUE(proc.moveBlockToChain("right-tail", "parallelRight", 1));

  ASSERT_TRUE(proc.setChainMerge("parallelRight", "right-parallel"));
  auto state = proc.getChainState(-1);
  ASSERT_TRUE(state["mergeRight"].isObject());
  EXPECT_TRUE(static_cast<bool>(state["mergeRight"]["fromParallel"]));
  EXPECT_EQ(laneOf(state, "chainTailRight").front(), "right-tail");
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"left-b", "+", "+", "+"}));

  ASSERT_TRUE(proc.clearChainMerge("right"));
  state = proc.getChainState(-1);
  EXPECT_FALSE(state["mergeRight"].isObject());
  EXPECT_EQ(laneOf(state, "chainParallelRight"),
            (LaneIds{"right-parallel", "right-tail", "+", "+"}));
  ASSERT_TRUE(proc.clearChainBranch("right"));
  state = proc.getChainState(-1);
  EXPECT_TRUE(state["branch"].isObject());
  EXPECT_FALSE(state["branchRight"].isObject());
  EXPECT_EQ(laneOf(state, "chainHead"), (LaneIds{"left-a"}));
  EXPECT_EQ(laneOf(state, "chain"),
            (LaneIds{"left-b", "+", "+", "+"}));
  const auto flattenedRight = laneOf(state, "chainRight");
  EXPECT_NE(std::find(flattenedRight.begin(), flattenedRight.end(), "right-a"),
            flattenedRight.end());
  EXPECT_NE(std::find(flattenedRight.begin(), flattenedRight.end(), "right-parallel"),
            flattenedRight.end());
  EXPECT_NE(std::find(flattenedRight.begin(), flattenedRight.end(), "right-tail"),
            flattenedRight.end());
}

TEST(ChainSnapshotMigrationTest, PreviousRightOriginParallelGraphMovesIntoRightLanes) {
  ChainTestProcessor proc;
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  snapshot.setProperty("branched", true, nullptr);
  snapshot.setProperty("branchSide", "right", nullptr);
  snapshot.setProperty("branchSplitBalance", 0.23f, nullptr);
  snapshot.setProperty("branchMergeBalance", 0.67f, nullptr);
  snapshot.setProperty("merged", true, nullptr);
  snapshot.setProperty("mergeFromParallel", true, nullptr);

  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree("left-main", 11, 211), nullptr);
  snapshot.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  right.appendChild(makeIrBlockTree("right-main", 12, 212), nullptr);
  snapshot.appendChild(right, nullptr);
  juce::ValueTree head("HeadChainBlocks");
  head.appendChild(makeIrBlockTree("right-head", 13, 213), nullptr);
  snapshot.appendChild(head, nullptr);
  juce::ValueTree parallel("ParallelChainBlocks");
  parallel.appendChild(makeIrBlockTree("right-parallel", 14, 214), nullptr);
  snapshot.appendChild(parallel, nullptr);
  juce::ValueTree tail("TailChainBlocks");
  tail.appendChild(makeIrBlockTree("right-tail", 15, 215), nullptr);
  snapshot.appendChild(tail, nullptr);

  proc.restoreFromTree(snapshot);
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_TRUE(state["branchRight"].isObject());
  EXPECT_TRUE(state["mergeRight"].isObject());
  EXPECT_EQ(laneOf(state, "chain").front(), "left-main");
  EXPECT_EQ(laneOf(state, "chainRight").front(), "right-main");
  EXPECT_EQ(laneOf(state, "chainHeadRight"), (LaneIds{"right-head"}));
  EXPECT_EQ(laneOf(state, "chainParallelRight"), (LaneIds{"right-parallel"}));
  EXPECT_EQ(laneOf(state, "chainTailRight").front(), "right-tail");
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["splitBalance"]), 0.23, 1e-6);
  EXPECT_NEAR(static_cast<double>(state["branchRight"]["mergeBalance"]), 0.67, 1e-6);
}

TEST(ChainSnapshotMigrationTest, OldTapBranchesAreFlattenedIntoTheirSourceChain) {
  ChainTestProcessor proc;
  juce::ValueTree snapshot("ChainSnapshot");
  snapshot.setProperty("stereoEnabled", true, nullptr);
  snapshot.setProperty("branchAfterBlockId", "blk-tap", nullptr);
  snapshot.setProperty("branchSide", "right", nullptr);

  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeIrBlockTree("blk-left", 5, 200), nullptr);
  snapshot.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  right.appendChild(makeIrBlockTree("blk-before", 6, 201), nullptr);
  right.appendChild(makeIrBlockTree("blk-tap", 7, 202), nullptr);
  right.appendChild(makeIrBlockTree("blk-after", 8, 203), nullptr);
  snapshot.appendChild(right, nullptr);

  proc.restoreFromTree(snapshot);
  const auto state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_EQ(laneOf(state, "chainRight"),
            (LaneIds{"blk-before", "blk-tap", "blk-after", "+", "+"}));
  EXPECT_EQ(laneOf(state, "chain"), (LaneIds{"blk-left", "+", "+", "+", "+"}));
}
