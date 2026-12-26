# Independent channel-local parallel routing

TONE3000 supports one independent parallel split per source channel. In stereo
mode, Left and Right may each have a split and merge active at the same time.
The routes never combine Left and Right with each other: each split duplicates
only its own source channel, and each merge sums only that channel's Main and
Parallel paths.

## 1. Signal graph

Each channel owns a separate graph:

```text
Left input  -> Head(L) ->+-> Left Main ---------+
                         |                       +-> Merge(L) -> Tail(L) -> Left output
                         +-> Left Parallel -----+

Right input -> Head(R) ->+-> Right Main --------+
                         |                       +-> Merge(R) -> Tail(R) -> Right output
                         +-> Right Parallel ----+
```

A channel without a split remains an ordinary linear channel chain. In mono
mode there is one active signal graph. A Right-origin graph can remain the
selected mono route after stereo mode is switched off; in that state the
Right route's lanes remain visible and process the mono signal. Clearing that
Right split promotes the route to the ordinary mono Left lane and preserves
the previous Left stereo chain on the dormant Right lane.

The implementation has up to eight lane identifiers:

| Lane | Purpose |
|---|---|
| `Head` | Left prefix before its split |
| `Left` | Left Main path, or ordinary Left chain |
| `Parallel` | Left Parallel path |
| `Tail` | Left post-merge suffix |
| `HeadRight` | Right prefix before its split |
| `Right` | Right Main path, or ordinary Right chain |
| `ParallelRight` | Right Parallel path |
| `TailRight` | Right post-merge suffix |

Each channel has its own branch/merge state, balances, phase-correction values,
scratch buffer, smoothing state, mixer state and latency-delay lines. The two
graphs may have different split points, merge points, path lengths, balances
and phase corrections.

## 2. Split, merge and balance behavior

There may be one Left split and one Right split, concurrently. A split
processes that channel's prefix once, then duplicates that output into Main
and Parallel. The two paths are processed independently. Without an explicit
merge point, their outputs are summed at the end of that channel's chain. An
explicit merge moves the remaining suffix from one path into that channel's
Tail, so the suffix processes the summed signal.

Each route has two independent junction balances:

- **Split balance** trims the signal sent to Main versus Parallel. The centre
  setting feeds both paths at unity; moving the balance attenuates one path
  while compensating the other.
- **Merge balance** is a linear Main/Parallel crossfade. At centre it is
  `0.5 × Main + 0.5 × Parallel`. Identical correlated paths therefore retain
  unity gain rather than gaining 3 dB.

The merge balance is not a stereo pan law. It blends two versions of one
channel. Left and Right merge independently and remain separate stereo
channels.

## 3. Editing rules

- `setChainBranch("left", ...)` creates the Left graph.
- `setChainBranch("right", ...)` creates the Right graph and requires stereo
  mode at creation time.
- `setChainMerge("left", ...)` and `setChainMerge("right", ...)` place
  channel-specific merge points on Main or Parallel.
- The other path must have no tone blocks beyond the selected join column.
- `clearChainMerge(side)` returns that route's Tail to the path from which it
  was taken.
- `clearChainBranch(side)` flattens only that route. The other channel's
  graph is unchanged.
- Split and merge balances accept the channel identity, are undoable, and
  coalesce continuous drags into one history step.

Structural edits use the existing `ChainEditFade` mute-splice. Lane changes
are performed under `chainMutex`; the audio callback uses preallocated buffers
and delay rings. No dynamic allocation or new locking is introduced in the
real-time processing path.

Swapping stereo chains also swaps their route lanes and route-specific state.
If a Right-origin split is switched to mono and then removed, its complete
signal path is promoted into the mono Left chain while the prior Left chain is
retained for a later stereo-mode restore.

## 4. Audio, latency and phase

### Real-time processing order

For each active channel route:

1. Process that channel's Head prefix.
2. Duplicate the result into Main and Parallel.
3. Apply the smoothed split balance.
4. Process Main and Parallel independently.
5. Compensate reported VST3 latency between those two paths.
6. During Auto Align, capture the raw branch pair before merge correction and
   keep the output muted for measurement.
7. Apply that route's fractional timing and polarity correction.
8. Sum Main and Parallel using the route's merge balance.
9. Process that channel's Tail, if an explicit merge exists.

When both stereo routes are active, both graphs run independently. After each
route is internally aligned and summed, the complete Left and Right paths are
matched for their reported VST3 latency so the stereo output remains
time-aligned. If only one side is split, the unsplit channel runs its own
ordinary chain.

Mono-mode stereo-capable blocks can produce two internal channels even when
the host bus is mono. The parallel split preserves those two internal channels
and processes/delays their Main/Parallel pairs independently.

### VST3 latency compensation

The processor sums reported latency for enabled, loaded VST3 blocks on each
route. It delays the faster Main/Parallel path to match the slower path before
summing. Each internal channel has its own preallocated delay-line state.
In stereo mode, the complete Left and Right route latencies are then compared
and the faster channel is delayed to match the slower channel. The host-facing
latency report includes each channel's Head, slower Main/Parallel path and
optional Tail; it reports the larger complete channel latency in stereo mode.

VST3 reports latency in base-rate samples. Before applying it, the processor
converts the offset to chain-domain samples using the active oversampling
factor; the preallocated two-second delay capacity is scaled in the same way.
The host-facing latency report remains in host-rate samples and is not
multiplied by the chain oversampling factor.

This compensation uses VST3-reported latency. It does not infer delays baked
into NAM models, IR captures, or arbitrary third-party effects.

### Residual phase alignment

Auto Align uses GCC-PHAT to estimate relative fractional-sample timing offset
and polarity inversion. With one or both splits active, the measurement targets
one selected route and stores the result with that route; it does not overwrite
the other route's phase state or the global Left/Right stereo alignment values.

A constant delay and polarity correction cannot remove arbitrary
frequency-dependent phase rotation produced by different effects. That is a
property of the effects' frequency responses, not a single timing offset.

## 5. State, migration and quick slots

Native snapshots preserve both channel graphs independently:

- Left route state: `branched`, `merged`, Left split/merge balances,
  phase offset, polarity and alignment flags.
- Right route state: `branchedRight`, `mergedRight`, Right split/merge
  balances, phase offset, polarity and alignment flags.
- Left lanes: `HeadChainBlocks`, `ParallelChainBlocks`,
  `TailChainBlocks`.
- Right lanes: `HeadRightChainBlocks`, `ParallelRightChainBlocks`,
  `TailRightChainBlocks`.

The UI projection exposes `branch`, `merge`, `branchRight`,
`mergeRight`, `chainHead`, `chainParallel`, `chainTail`,
`chainHeadRight`, `chainParallelRight` and `chainTailRight`.

Legacy snapshots from the discarded shared-stereo branch/merge design are
migrated by restoring their Head/Tail blocks to a serial source chain. This
preserves the effects without pretending that the old shared-stereo topology
is a valid channel-local parallel graph.

The parked-engine Quick Tone Switching cache currently supports the original
single-route rig shape. Rigs with an active Right route use the normal staged
snapshot restore path instead of an incompatible cached engine instance.

## 6. Gallery behavior

- In stereo mode, the gallery can show up to four processing rows:
  Left Main, Left Parallel, Right Main and Right Parallel, with each route's
  own Head/Tail lanes and junction locations.
- Each split and merge has its own hover-revealed white balance control.
  Dragging its marker adjusts that junction directly; no gear button or
  settings popover is involved.
- The untouched channel remains independent and does not receive a junction
  belonging to the other channel.
- Right-origin routes remain visible and navigable if stereo mode is switched
  off while that route is still active.
- Pointer dragging selects the nearest visible processing row. Keyboard
  Up/Down moves between visible rows; Left/Right follows that row's signal
  path. Delete/Backspace removes the focused routing junction.

## 7. Tests

- `test/src/branch_tests.cpp`: mono split, Left and Right source selection,
  both channel splits/merges at once, independent balances, Right-origin mono
  transitions, undo/redo and state round-trip.
- `test/src/merge_tests.cpp`: valid/invalid channel-local join points, merge
  removal, suffix restoration and legacy snapshot migration.
- `test/src/merge_mixer_tests.cpp`: the parallel crossfade keeps identical
  correlated signals at unity.
- `plugin/ui/testbed/SelfTests.cpp`: routing menus, independent stereo
  junctions, gallery visibility and accessibility.

The current branch still requires a successful Windows MSVC/Ninja build and
runtime verification before this routing refactor should be treated as ready.
