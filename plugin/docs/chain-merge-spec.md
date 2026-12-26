# Channel-local parallel routing

This document describes the current chain graph. The old shared-stereo branch
and merge model has been removed. The current model splits one selected source
channel into two parallel processing paths and sums those paths back into that
same channel.

Implementation:
- `ChainBlock.h`: five lane identifiers and lane tree names.
- `Processor.h`: routing state, audio buffers and latency lines.
- `ProcessorChain.cpp`: routing edits, state projection and VST3 latency.
- `Processor.cpp`: real-time split, processing and merge.
- `MergeMixer.h`: parallel-path balance, fractional delay and polarity.
- `ChainSnapshotMigration.h`: old snapshot migration.
- `ui/model/ChainState.*` and `ui/views/gallery/ChainView.*`: gallery model
  and routing UI.

## 1. Signal graph

There is one active parallel split at a time. It belongs to one source
channel: Left or Right in stereo mode, or the mono chain in mono mode.

```text
                      ┌── Main (Left or Right) ──┐
Head ── selected input┤                           ├── Merge ── Tail (optional)
                      └── Parallel ──────────────┘

Unselected stereo channel:  independent Left / Right chain ────────────────┘
```

The unselected stereo channel does not feed either parallel path and is not
summed into the merge. It remains an ordinary independent output channel.

| Lane | Holds | Active when |
|---|---|---|
| `Head` | Prefix before the selected channel's split | A split exists |
| `Left` | Left source chain, or the main path when Left is selected | Always, except while a mono Right-origin split is active |
| `Right` | Right source chain, or the main path when Right is selected | Stereo mode, or a Right-origin split |
| `Parallel` | The second processing path for the selected channel | A split exists |
| `Tail` | Effects after the two paths have been summed | An explicit merge point exists |

`Head` runs once on the selected signal. Its output is copied to Main and
Parallel. Those paths are processed independently, then summed. Without an
explicit merge point, that sum occurs at the chain output. An explicit merge
moves the remaining suffix from one path into `Tail`, which processes the
summed signal.

In mono mode the host chain normally runs the whole buffer, not necessarily a
single physical sample channel: stereo-capable blocks such as a stereo IR can
create two internal channels. The split preserves both internal channels and
mixes their Main/Parallel pairs independently. In stereo mode only the
selected Left or Right channel is split; the other channel remains its own
one-channel path.

### Junction balances

There are two independent controls:

- **Split balance** changes the input level feeding Main versus Parallel.
  Centre leaves both paths at unity. Moving the control attenuates one path
  and compensates the other.
- **Merge balance** is a linear Main/Parallel crossfade. Centre is
  `0.5 × Main + 0.5 × Parallel`. Identical correlated paths therefore remain
  at unity instead of gaining 3 dB.

The merge balance is deliberately not a constant-power pan law. It is a
crossfade between two versions of the same selected channel, not a stereo
placement control.

## 2. Editing rules

There is at most one split and one explicit merge.

- `setChainBranch(side, afterBlockId)` moves the selected source's prefix,
  through the chosen slot, into `Head`. The remaining source lane is Main
  and a new `Parallel` lane is created.
- `setChainMerge(side, afterBlockId)` places an explicit join on either the
  Main or Parallel path. The other path must have no tone blocks beyond the
  corresponding column. The suffix after the join moves into `Tail`.
- `clearChainMerge()` returns `Tail` to the path from which it was taken.
- `clearChainBranch()` flattens the graph into one serial chain. It retains
  all effects by placing Head first, followed by Main and then Parallel.
  An explicit merge must be removed first.
- `setChainBranchBalance()` and `setChainMergeBalance()` update their
  respective junctions and are undoable/coalesced during a drag.
- `setChainBranchStereoSplit()` and `setChainMergeLevelDb()` remain only as
  legacy API shims; they do not enable the rejected routing modes or output
  level control.

Structural edits use the existing `ChainEditFade` mute-splice. All lane
changes are performed under `chainMutex`; the audio thread uses preallocated
buffers and delay rings.

### Lane shaping

`alignLaneLengths()` maintains the five-slot minimum used by the gallery.
The selected Main and Parallel lanes are aligned relative to the number of
columns in Head; the unselected stereo lane keeps its independent baseline.
An empty parallel lane is a dry path. Empty slots are never treated as tone
blocks when validating an explicit merge.

Swapping stereo chains also swaps the selected source channel in the routing.
If a Right-origin split is switched to mono and then removed, the selected
route is promoted to the mono Left chain and the old Left chain is retained
on the dormant Right lane.

## 3. Audio, latency and phase

### Real-time processing order

1. Copy the input into the output buffers.
2. Process Head on the selected channel.
3. Duplicate the Head output into Main and Parallel.
4. Apply the smoothed split balance.
5. Process Main and Parallel independently.
6. In stereo mode, process the unselected channel through its own chain.
7. Compensate VST3-reported latency between Main and Parallel.
8. During Auto Align, capture the raw branch pair before phase correction and
   the merge, and keep the output muted for the measurement.
9. Apply fractional timing/polarity correction and merge balance.
10. Process Tail, if an explicit merge point exists.
11. In stereo mode, compensate the complete selected path against the
    untouched channel.

The parallel scratch buffers, Main/Parallel delay rings, mono internal
channel delay rings, and final stereo-channel delay rings are prepared outside
the audio callback. Processing does not allocate or acquire a new lock.

### VST3 latency compensation

The processor sums reported latency for enabled, loaded VST3 blocks on each
route. It delays the faster Main/Parallel route to match the slower one before
the two signals are summed. In mono mode, each internal channel pair has its
own delay state.

In stereo mode, the complete selected-channel route is compared with the
unselected channel. The faster complete output path is delayed so that the
stereo output remains time-aligned. The host-facing latency report includes
Head + the slower parallel route + Tail, compared with the unselected channel.

This compensation uses VST3-reported latency. It does not infer delays baked
into NAM models, IR captures, or arbitrary third-party effects.

### Residual phase alignment

The existing Auto Align measurement uses GCC-PHAT to estimate relative
fractional-sample offset and polarity inversion. When a parallel split is
active, the result is stored with that route and applied at its merge. It does
not overwrite the global Left/Right stereo alignment parameters.

This corrects a constant residual time offset and polarity difference. It
cannot remove arbitrary frequency-dependent phase rotations created by
different effects in the two paths. Those are properties of the effects, not
a single timing error.

## 4. State and migration

The current snapshot writes:
- `branched`, `branchSide`, split/merge balances and phase-correction state
  when a split exists.
- `merged`, `mergeSide`, and `mergeFromParallel` when an explicit merge
  exists.
- `HeadChainBlocks` and `ParallelChainBlocks` while a split exists.
- `TailChainBlocks` while an explicit merge exists.
- `ChainBlocks` and `RightChainBlocks` for their source channels.

`getChainState()` exposes `chainHead`, `chainParallel`, optional
`chainTail`, `branch.home`, `branch.splitBalance`,
`branch.mergeBalance`, and phase-correction fields. The UI model uses the
same five lane names.

### Legacy migration

Snapshots from the discarded shared-stereo design use Head/Left/Right/Tail
without a `ParallelChainBlocks` lane. They are not valid current parallel
graphs. Migration preserves every stored effect by returning Head to the old
source chain and appending Tail to the chain that owned the old merge suffix,
then removes the obsolete routing boundaries. This changes that legacy
routing's topology, but does not silently discard blocks.

The oldest tap-based branch format is also recognized. Its prefix through the
tapped block is reconstructed and then flattened back into its source chain.
New snapshots containing `ParallelChainBlocks` pass through unchanged.

## 5. Gallery UI

- The gallery shows a shared Head row, the selected Main row and Parallel
  row, and (in stereo mode) the untouched channel on its own row.
- The selected channel is Left or Right according to `branch.home`.
- The split and merge points are rendered at the rail junctions.
- Each junction rests as a small white circle. Hovering reveals a compact
  horizontal control; dragging its white marker changes the corresponding
  balance directly. There are no gear buttons or settings popovers.
- The merge control remains visible at the implicit end-of-chain sum even
  before an explicit Tail is created. Gap controls on Main and Parallel allow
  adding an explicit merge earlier in the path.
- Right-click or double-click removes the corresponding route when one is
  explicitly removable. Delete/Backspace works when the junction has
  keyboard focus.
- Pointer dragging chooses the nearest visible processing row. Keyboard
  Up/Down moves between the visible rows; Left/Right moves through the
  signal path. The unchanged stereo channel stays a separate row.

## 6. Tests

- `test/src/branch_tests.cpp`: mono split, either stereo source, block moves
  into Parallel, Right-origin mono transition, balances, undo/redo and state
  round-trip.
- `test/src/merge_tests.cpp`: valid/invalid join points, merge removal,
  suffix restoration, and old snapshot migration.
- `test/src/merge_mixer_tests.cpp`: the parallel crossfade keeps identical
  signals at unity at all balance positions.

The changes have not yet been compiled or run in the Windows build. Run the
existing Ninja build and CTest suite before treating the refactor as ready.
