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

  // New global stereo-merge snapshots already use the channel-local lane
  // names and the shared Tail. Do not flatten this topology as if it were
  // the obsolete legacy Head/Left/Right/Tail routing.
  if (static_cast<bool>(snapshot.getProperty("mergeGlobal", false)))
    return snapshot;

  const bool leftParallel = snapshot.getChildWithName(parallelLane).isValid();
  const bool rightParallel = snapshot.getChildWithName("ParallelRightChainBlocks").isValid();
  const bool hasLegacyTap = snapshot.hasProperty(branchAfter);
  const bool hasOldBranch = static_cast<bool>(snapshot.getProperty("branched", false));
  const bool hasOldMerge = static_cast<bool>(snapshot.getProperty("merged", false));

  // The first channel-local routing release only had one Parallel lane. A
  // Right-origin graph used the same generic Head/Parallel/Tail children
  // plus branchSide="right". Move those children and metadata into the
  // independent Right graph rather than mistaking it for a new Left graph.
  if (leftParallel && hasOldBranch &&
      snapshot.getProperty(branchSide).toString() == "right" &&
      !rightParallel && !static_cast<bool>(snapshot.getProperty("branchedRight", false))) {
    juce::ValueTree out = snapshot.createCopy();
    const auto moveLane = [&](const juce::Identifier& from, const juce::Identifier& to) {
      const auto child = out.getChildWithName(from);
      if (!child.isValid())
        return;

      // ValueTree types are fixed at construction. Rebuild the node with its
      // new type while preserving all properties and nested block children.
      const int index = out.indexOf(child);
      juce::ValueTree renamed(to);
      renamed.copyPropertiesAndChildrenFrom(child, nullptr);
      out.removeChild(child, nullptr);
      out.addChild(renamed, index, nullptr);
    };
    moveLane(headLane, "HeadRightChainBlocks");
    moveLane(parallelLane, "ParallelRightChainBlocks");
    moveLane(tailLane, "TailRightChainBlocks");

    out.setProperty("branchedRight", true, nullptr);
    out.setProperty("branchRightSplitBalance",
                    out.getProperty("branchSplitBalance", 0.5), nullptr);
    out.setProperty("branchRightMergeBalance",
                    out.getProperty("branchMergeBalance", 0.5), nullptr);
    out.setProperty("branchRightPhaseOffsetMs",
                    out.getProperty("branchPhaseOffsetMs", 0.0), nullptr);
    out.setProperty("branchRightPhaseInverted",
                    out.getProperty("branchPhaseInverted", false), nullptr);
    out.setProperty("branchRightPhaseAligned",
                    out.getProperty("branchPhaseAligned", false), nullptr);
    if (hasOldMerge) {
      out.setProperty("mergedRight", true, nullptr);
      out.setProperty("mergeRightFromParallel",
                      out.getProperty("mergeFromParallel", false), nullptr);
    }
    for (const auto* key : {"branched", "branchSide", "branchSplitBalance",
                            "branchMergeBalance", "branchPhaseOffsetMs",
                            "branchPhaseInverted", "branchPhaseAligned",
                            "merged", "mergeSide", "mergeFromParallel",
                            "mergeLevelDb"})
      out.removeProperty(key, nullptr);
    return out;
  }

  const bool alreadyParallel = leftParallel || rightParallel;
  if (alreadyParallel || (!hasLegacyTap && !hasOldBranch && !hasOldMerge))
    return snapshot;

  juce::ValueTree out = snapshot.createCopy();
  const bool stereo = static_cast<bool>(out.getProperty("stereoEnabled", false));

  // The oldest branch format stored a tap id rather than a Head lane.
  // Recreate that old Head first, then flatten the old topology below.
  if (hasLegacyTap) {
    const juce::String tapId = out.getProperty(branchAfter).toString();
    const bool tapRight = out.getProperty(branchSide).toString() == "right";
    out.removeProperty(branchAfter, nullptr);

    // In mono mode a dormant tap on Right was not audible. Do not move
    // blocks from that inactive lane into the audible chain.
    if (!tapId.isEmpty() && (stereo || !tapRight)) {
      const juce::String sourceName = tapRight ? "RightChainBlocks" : "ChainBlocks";
      juce::ValueTree trunk = out.getChildWithName(sourceName);
      int tapIndex = -1;
      for (int i = 0; i < trunk.getNumChildren(); ++i) {
        const auto block = trunk.getChild(i);
        if (block.getProperty("id").toString() == tapId &&
            block.getProperty("type").toString() != "insert")
          tapIndex = i;
      }
      if (tapIndex >= 0) {
        juce::ValueTree head(headLane);
        for (int i = 0; i <= tapIndex; ++i) {
          juce::ValueTree block = trunk.getChild(0);
          trunk.removeChild(0, nullptr);
          head.appendChild(block, nullptr);
        }
        out.addChild(head, 0, nullptr);
        out.setProperty("branched", true, nullptr);
      }
    }
  }

  const bool oldBranch = static_cast<bool>(out.getProperty("branched", false));
  const bool oldMerge = static_cast<bool>(out.getProperty("merged", false));
  const juce::String oldBranchSide = out.getProperty(branchSide, "left").toString();
  const juce::String oldMergeSide = out.getProperty("mergeSide", oldBranchSide).toString();

  auto chainFor = [&](const juce::String& side) {
    return out.getChildWithName(side == "right" ? "RightChainBlocks" : "ChainBlocks");
  };

  // Earlier Head/Left/Right/Tail routing was a shared stereo branch/merge,
  // not a pair of copies of one selected channel. It cannot be mapped to the
  // new graph without inventing duplicated effects. Preserve every stored
  // block and remove only the obsolete routing boundaries.
  const juce::String restoredSource = stereo && oldBranchSide == "right" ? "right" : "left";
  juce::ValueTree source = chainFor(restoredSource);

  if (oldBranch) {
    juce::ValueTree head = out.getChildWithName(headLane);
    if (source.isValid() && head.isValid()) {
      for (int i = head.getNumChildren() - 1; i >= 0; --i)
        source.addChild(head.getChild(i).createCopy(), 0, nullptr);
    }
    if (head.isValid())
      out.removeChild(head, nullptr);
  }

  if (oldMerge) {
    // The old tail was shared across the stereo bus. In the new model there
    // is no shared stereo tail, so keep its effects on the lane that owned
    // the old merge suffix rather than discarding them.
    const juce::String restoredMerge = !stereo ? restoredSource : oldMergeSide;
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
  return out;
}
}  // namespace chain_snapshot
