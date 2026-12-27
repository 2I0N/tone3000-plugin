// Chain snapshots written before the head lane existed (presets, DAW
// projects) carry a branch as a tap on one chain. They are converted when
// they are restored (ChainSnapshotMigration.h). These tests pin the
// conversion itself, on bare trees, and the restore path that applies it.
#include <gtest/gtest.h>

#include "ChainSnapshotMigration.h"
#include "chain_test_helpers.h"

namespace {

using Ids = LaneIds;

juce::ValueTree block(const char* id, const char* type = "ir") {
  juce::ValueTree b("ChainBlock");
  b.setProperty("id", id, nullptr);
  b.setProperty("type", type, nullptr);
  return b;
}

// A snapshot in the legacy shape: those builds always wrote both branch
// properties, an empty tap id meaning unbranched.
juce::ValueTree legacy(bool stereo, const Ids& left, const Ids& right, const char* branchSide,
                       const char* tapId) {
  juce::ValueTree s("ChainSnapshot");
  s.setProperty("stereoEnabled", stereo, nullptr);
  s.setProperty("branchSide", branchSide, nullptr);
  s.setProperty("branchAfterBlockId", tapId, nullptr);
  juce::ValueTree l("ChainBlocks"), r("RightChainBlocks");
  for (const auto& id : left)
    l.appendChild(block(id.c_str(), juce::String(id).startsWith("ins") ? "insert" : "ir"), nullptr);
  for (const auto& id : right)
    r.appendChild(block(id.c_str(), juce::String(id).startsWith("ins") ? "insert" : "ir"), nullptr);
  s.appendChild(l, nullptr);
  s.appendChild(r, nullptr);
  return s;
}

Ids idsOf(const juce::ValueTree& snapshot, const char* lane) {
  Ids out;
  for (const auto& b : snapshot.getChildWithName(lane))
    out.push_back(b.getProperty("id").toString().toStdString());
  return out;
}

}  // namespace

TEST(ChainSnapshotMigration, CurrentSnapshotsPassThroughUntouched) {
  juce::ValueTree current("ChainSnapshot");
  current.setProperty("stereoEnabled", true, nullptr);
  current.setProperty("branchedRight", true, nullptr);
  current.appendChild(juce::ValueTree("HeadRightChainBlocks"), nullptr);
  current.appendChild(juce::ValueTree("ParallelRightChainBlocks"), nullptr);
  const auto out = chain_snapshot::migrated(current);
  EXPECT_TRUE(out == current);  // the same tree, not a copy
}

TEST(ChainSnapshotMigration, TrunkTapIsFlattenedBackIntoItsSourceChain) {
  const auto in = legacy(true, {"a", "b", "c", "ins-1"}, {"x", "ins-2"}, "left", "b");
  const auto out = chain_snapshot::migrated(in);

  // The former shared Head/Left/Right topology cannot be represented by
  // today's channel-local parallel graph. Migration preserves the original
  // signal order and removes only the obsolete routing metadata.
  EXPECT_FALSE(static_cast<bool>(out.getProperty("branched")));
  EXPECT_FALSE(out.hasProperty("branchSide"));
  EXPECT_FALSE(out.hasProperty("branchAfterBlockId"));
  EXPECT_FALSE(out.getChildWithName("HeadChainBlocks").isValid());
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"a", "b", "c", "ins-1"}));
  EXPECT_EQ(idsOf(out, "RightChainBlocks"), (Ids{"x", "ins-2"}));

  // The stored tree is not modified: migration works on a copy.
  EXPECT_TRUE(in.hasProperty("branchAfterBlockId"));
  EXPECT_EQ(idsOf(in, "ChainBlocks"), (Ids{"a", "b", "c", "ins-1"}));
}

TEST(ChainSnapshotMigration, RightTapIsFlattenedBackIntoTheRightChain) {
  const auto out = chain_snapshot::migrated(legacy(true, {"x"}, {"a", "b"}, "right", "a"));
  EXPECT_FALSE(static_cast<bool>(out.getProperty("branched")));
  EXPECT_FALSE(out.hasProperty("branchSide"));
  EXPECT_FALSE(out.hasProperty("branchAfterBlockId"));
  EXPECT_FALSE(out.getChildWithName("HeadChainBlocks").isValid());
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"x"}));
  EXPECT_EQ(idsOf(out, "RightChainBlocks"), (Ids{"a", "b"}));
}

TEST(ChainSnapshotMigration, EmptySlotsKeepTheirPositionWhenTheTapIsFlattened) {
  const auto out = chain_snapshot::migrated(legacy(true, {"ins-0", "a", "b"}, {}, "left", "a"));
  EXPECT_FALSE(static_cast<bool>(out.getProperty("branched")));
  EXPECT_FALSE(out.getChildWithName("HeadChainBlocks").isValid());
  EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"ins-0", "a", "b"}));
}

TEST(ChainSnapshotMigration, UnbranchedAndStaleTapsRestoreUnbranched) {
  for (const char* tap : {"", "gone", "ins-1"}) {  // no tap, missing block, an empty slot
    const auto out = chain_snapshot::migrated(legacy(true, {"a", "ins-1"}, {"x"}, "left", tap));
    EXPECT_FALSE(out.hasProperty("branched")) << tap;
    EXPECT_FALSE(out.hasProperty("branchSide")) << tap;
    EXPECT_FALSE(out.hasProperty("branchAfterBlockId")) << tap;
    EXPECT_FALSE(out.getChildWithName("HeadChainBlocks").isValid()) << tap;
    EXPECT_EQ(idsOf(out, "ChainBlocks"), (Ids{"a", "ins-1"})) << tap;
  }
  // A tap that names a block of the other chain is stale too.
  const auto out = chain_snapshot::migrated(legacy(true, {"a"}, {"x"}, "left", "x"));
  EXPECT_FALSE(out.hasProperty("branched"));
}

// Mono mode played the Left chain alone. A dormant branch on the Left chain
// keeps playing the same blocks through the head; one on the Right chain
// would add blocks mono mode never played, so it is dropped.
TEST(ChainSnapshotMigration, MonoSnapshotKeepsItsAudibleBlocksWithoutRestoringAnOldSplit) {
  const auto leftTrunk = chain_snapshot::migrated(legacy(false, {"a", "b"}, {"x"}, "left", "a"));
  EXPECT_FALSE(static_cast<bool>(leftTrunk.getProperty("branched")));
  EXPECT_FALSE(leftTrunk.getChildWithName("HeadChainBlocks").isValid());
  EXPECT_EQ(idsOf(leftTrunk, "ChainBlocks"), (Ids{"a", "b"}));
  EXPECT_EQ(idsOf(leftTrunk, "RightChainBlocks"), (Ids{"x"}));

  const auto rightTrunk = chain_snapshot::migrated(legacy(false, {"a"}, {"x", "y"}, "right", "x"));
  EXPECT_FALSE(static_cast<bool>(rightTrunk.getProperty("branched")));
  EXPECT_FALSE(rightTrunk.getChildWithName("HeadChainBlocks").isValid());
  EXPECT_EQ(idsOf(rightTrunk, "ChainBlocks"), (Ids{"a"}));
  EXPECT_EQ(idsOf(rightTrunk, "RightChainBlocks"), (Ids{"x", "y"}));
}

TEST(ChainSnapshotMigration, MigratingTwiceChangesNothing) {
  const auto once = chain_snapshot::migrated(legacy(true, {"a", "b"}, {"x"}, "left", "a"));
  const auto twice = chain_snapshot::migrated(once);
  EXPECT_TRUE(twice.isEquivalentTo(once));
}

// The restore path: a legacy shared-stereo tap is flattened on load, and
// the processor then saves the resulting current channel-local state.
TEST(ChainSnapshotMigration, LegacyStateRestoresFlattenedAndSavesInTheCurrentShape) {
  juce::ValueTree rig("ChainSnapshot");
  rig.setProperty("stereoEnabled", true, nullptr);
  rig.setProperty("branchSide", "left", nullptr);
  rig.setProperty("branchAfterBlockId", "blk-a", nullptr);
  juce::ValueTree left("ChainBlocks"), right("RightChainBlocks");
  left.appendChild(makeIrBlockTree("blk-a", 1, 100), nullptr);
  left.appendChild(makeIrBlockTree("blk-b", 2, 101), nullptr);
  right.appendChild(makeIrBlockTree("blk-x", 3, 102), nullptr);
  rig.appendChild(left, nullptr);
  rig.appendChild(right, nullptr);

  ChainTestProcessor proc;
  proc.restoreFromTree(rig, "stereo");

  const juce::var state = proc.getChainState(-1);
  EXPECT_FALSE(state["branch"].isObject());
  EXPECT_FALSE(state["chainHead"].isArray());
  EXPECT_EQ(state["inputMode"].toString(), "stereo");
  const auto leftNow = laneOf(state, "chain");
  ASSERT_GE(leftNow.size(), 2u);
  EXPECT_EQ(leftNow[0], "blk-a");
  EXPECT_EQ(leftNow[1], "blk-b");
  EXPECT_EQ(laneOf(state, "chainRight").front(), "blk-x");

  // Saving and restoring must keep the migrated order without reintroducing
  // the legacy split or losing the independent Right channel.
  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor reloaded;
  reloaded.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  const juce::var restored = reloaded.getChainState(-1);
  EXPECT_FALSE(restored["branch"].isObject());
  EXPECT_FALSE(restored["chainHead"].isArray());
  const auto roundTripped = laneOf(restored, "chain");
  ASSERT_GE(roundTripped.size(), 2u);
  EXPECT_EQ(roundTripped[0], "blk-a");
  EXPECT_EQ(roundTripped[1], "blk-b");
  EXPECT_EQ(laneOf(restored, "chainRight").front(), "blk-x");
}
