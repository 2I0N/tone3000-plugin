#pragma once
#include <juce_data_structures/juce_data_structures.h>

/**
 * Chain snapshots (presets, DAW state, undo entries) written by earlier
 * routing builds, brought to the current channel-local parallel model.
 *
 * The current format includes ParallelChainBlocks whenever a parallel split
 * is active. Earlier builds instead stored a shared Head and Tail around
 * Left/Right stereo lanes. Those lanes represented a split of the stereo
 * channels, not two paths processing the same selected channel, so they
 * cannot be interpreted as a valid current parallel graph.
 *
 * Migration preserves every old block but removes that unsupported topology:
 *   - Head is prepended to the source chain.
 *   - Tail is appended to the channel that owned the old merge suffix.
 *   - Old branch/merge flags are removed.
 *
 * This changes the old routing's signal topology, but avoids silently losing
 * its effects or loading a false parallel route. New snapshots are unchanged.
 */
namespace chain_snapshot {

inline juce::ValueTree migrated(const juce::ValueTree& snapshot) {
  static const juce::Identifier parallelLane("ParallelChainBlocks");
  static const juce::Identifier headLane("HeadChainBlocks");
  static const juce::Identifier tailLane("TailChainBlocks");
  static const juce::Identifier branchAfter("branchAfterBlockId");
  static const juce::Identifier branchSide("branchSide");

  const bool hasParallelLane = snapshot.getChildWithName(parallelLane).isValid();
  const bool legacyBranch = static_cast<bool>(snapshot.getProperty("branched", false));
  const bool legacyMerge = static_cast<bool>(snapshot.getProperty("merged", false));
  const bool legacyTap = snapshot.hasProperty(branchAfter);

  if (hasParallelLane || (!legacyBranch && !legacyMerge && !legacyTap))
    return snapshot;

  juce::ValueTree out = snapshot.createCopy();
  const bool stereo = static_cast<bool>(out.getProperty("stereoEnabled", false));
  const juce::String oldBranchSide = out.getProperty(branchSide, "left").toString();
  const juce::String oldMergeSide = out.getProperty("mergeSide", oldBranchSide).toString();

  auto chainFor = [&](const juce::String& side) {
    return out.getChildWithName(side == "right" ? "RightChainBlocks" : "ChainBlocks");
  };

  // In the old processor, mono mode always played Left even if a stale
  // dormant branch referenced Right. Stereo mode can preserve the selected
  // source lane exactly.
  const juce::String restoredSource = stereo && oldBranchSide == "right" ? "right" : "left";
  juce::ValueTree source = chainFor(restoredSource);

  if (legacyBranch) {
    juce::ValueTree head = out.getChildWithName(headLane);
    if (source.isValid() && head.isValid()) {
      for (int i = head.getNumChildren() - 1; i >= 0; --i)
        source.addChild(head.getChild(i).createCopy(), 0, nullptr);
    }
    if (head.isValid())
      out.removeChild(head, nullptr);
  }

  if (legacyMerge) {
    const juce::String restoredMerge = !stereo ? "left" : oldMergeSide;
    juce::ValueTree mergeTarget = chainFor(restoredMerge);
    juce::ValueTree tail = out.getChildWithName(tailLane);
    if (mergeTarget.isValid() && tail.isValid()) {
      for (int i = 0; i < tail.getNumChildren(); ++i)
        mergeTarget.addChild(tail.getChild(i).createCopy(), -1, nullptr);
    }
    if (tail.isValid())
      out.removeChild(tail, nullptr);
  }

  out.removeProperty("branched", nullptr);
  out.removeProperty("branchStereoSplit", nullptr);
  out.removeProperty(branchSide, nullptr);
  out.removeProperty("merged", nullptr);
  out.removeProperty("mergeSide", nullptr);
  out.removeProperty("mergeLevelDb", nullptr);
  out.removeProperty(branchAfter, nullptr);
  return out;
}

}  // namespace chain_snapshot
