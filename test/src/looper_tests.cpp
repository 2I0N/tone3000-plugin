#include "LooperEngine.h"

#include <gtest/gtest.h>

#include <array>

namespace {

using State = LooperEngine::State;
using Beat = LooperEngine::BeatEvent;

}  // namespace

TEST(LooperEngineTest, CommandsWaitForANonCountInBarDownbeat) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);
  looper.requestRecord();

  std::array<float, 4> audio{{0.1f, 0.2f, 0.3f, 0.4f}};
  looper.process(audio.data(), nullptr, static_cast<int>(audio.size()), nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Empty);

  const std::array<Beat, 1> ordinaryBeat{{Beat{0, false, false}}};
  looper.process(audio.data(), nullptr, static_cast<int>(audio.size()),
                 ordinaryBeat.data(), static_cast<int>(ordinaryBeat.size()));
  EXPECT_EQ(looper.getState(), State::Empty);

  const std::array<Beat, 1> countInDownbeat{{Beat{0, true, true}}};
  looper.process(audio.data(), nullptr, static_cast<int>(audio.size()),
                 countInDownbeat.data(), static_cast<int>(countInDownbeat.size()));
  EXPECT_EQ(looper.getState(), State::Empty);

  const std::array<Beat, 1> mainDownbeat{{Beat{0, true, false}}};
  looper.process(audio.data(), nullptr, static_cast<int>(audio.size()),
                 mainDownbeat.data(), static_cast<int>(mainDownbeat.size()));
  EXPECT_EQ(looper.getState(), State::Recording);
}

TEST(LooperEngineTest, RecordingStopsAtDownbeatAndLeavesPlayheadAtStart) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> start{{Beat{0, true, false}}};
  std::array<float, 2> firstBlock{{0.1f, 0.2f}};
  looper.process(firstBlock.data(), nullptr, 2, start.data(), 1);
  EXPECT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  const std::array<Beat, 1> nextBar{{Beat{1, true, false}}};
  std::array<float, 3> secondBlock{{0.3f, 0.4f, 0.5f}};
  looper.process(secondBlock.data(), nullptr, 3, nextBar.data(), 1);

  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_EQ(looper.getLoopLengthSamples(), 3u);
  EXPECT_FLOAT_EQ(secondBlock[0], 0.3f);
  EXPECT_FLOAT_EQ(secondBlock[1], 0.4f);
  EXPECT_FLOAT_EQ(secondBlock[2], 0.5f);
}

TEST(LooperEngineTest, PlaybackWrapsAndPreservesLiveInput) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> start{{Beat{0, true, false}}};
  std::array<float, 2> recorded{{0.1f, 0.2f}};
  looper.process(recorded.data(), nullptr, 2, start.data(), 1);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, start.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);

  looper.requestPlay();
  const std::array<Beat, 1> nextBar{{Beat{0, true, false}}};
  std::array<float, 3> playback{{0.0f, 0.0f, 0.0f}};
  looper.process(playback.data(), nullptr, 3, nextBar.data(), 1);

  EXPECT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(playback[0], 0.1f);
  EXPECT_FLOAT_EQ(playback[1], 0.2f);
  EXPECT_FLOAT_EQ(playback[2], 0.1f);
}

TEST(LooperEngineTest, PlaybackLevelScalesOnlyTheLoopContribution) {
  LooperEngine looper;
  looper.setPlaybackLevel(0.25f);
  // Prepare seeds the audio-thread smoother from the control value. This
  // makes the test deterministic without shortening the production ramp.
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> recorded{{0.1f, 0.2f}};
  looper.requestRecord();
  looper.process(recorded.data(), nullptr, 2, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);

  looper.requestPlay();
  std::array<float, 2> liveInput{{0.2f, 0.4f}};
  looper.process(liveInput.data(), nullptr, 2, downbeat.data(), 1);

  EXPECT_FLOAT_EQ(liveInput[0], 0.2f + 0.1f * 0.25f);
  EXPECT_FLOAT_EQ(liveInput[1], 0.4f + 0.2f * 0.25f);
  EXPECT_FLOAT_EQ(looper.getPlaybackLevel(), 0.25f);
}

TEST(LooperEngineTest, OverdubIsToggledAtTheBarAndAddsToTheExistingLoop) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> recorded{{0.1f, 0.2f}};
  looper.process(recorded.data(), nullptr, 2, downbeat.data(), 1);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);

  looper.requestPlay();
  std::array<float, 1> startPlayback{{0.0f}};
  looper.process(startPlayback.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Playing);

  // The one-sample call consumed loop sample zero; the read head is at sample 1.
  looper.requestOverdub();
  std::array<float, 1> overdubInput{{0.05f}};
  looper.process(overdubInput.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Overdubbing);
  EXPECT_FLOAT_EQ(overdubInput[0], 0.25f);

  // Toggle overdub off at the next bar. Playback exposes the overdub.
  looper.requestOverdub();
  std::array<float, 2> verify{{0.0f, 0.0f}};
  looper.process(verify.data(), nullptr, 2, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(verify[0], 0.1f);
  EXPECT_FLOAT_EQ(verify[1], 0.25f);
}

TEST(LooperEngineTest, ExplicitOverdubCommandsStartAndStopAtBarBoundaries) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> take{{0.1f, 0.2f}};
  looper.requestRecord();
  looper.process(take.data(), nullptr, 2, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);

  looper.requestPlay();
  std::array<float, 1> startPlayback{{0.0f}};
  looper.process(startPlayback.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Playing);

  looper.requestBeginOverdub();
  std::array<float, 1> beforeStart{{0.05f}};
  looper.process(beforeStart.data(), nullptr, 1, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Playing);

  std::array<float, 1> startAtBoundary{{0.05f}};
  looper.process(startAtBoundary.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Overdubbing);

  looper.requestEndOverdub();
  std::array<float, 1> beforeStop{{0.05f}};
  looper.process(beforeStop.data(), nullptr, 1, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Overdubbing);

  std::array<float, 1> stopAtBoundary{{0.05f}};
  looper.process(stopAtBoundary.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Playing);
}

TEST(LooperEngineTest, NewLockedRecordingUsesTheSelectedPostChainPath) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> firstTake{{0.1f, 0.2f}};
  looper.requestRecord();
  looper.process(firstTake.data(), nullptr, 2, downbeat.data(), 1);
  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);
  ASSERT_FALSE(looper.isLoopToneLocked());

  // The lock toggle can be changed during the count-in and determines which
  // side of the guitar chain receives the new take.
  looper.setLockTone(false);
  looper.requestRecord();
  EXPECT_FALSE(looper.shouldProcessAfterChain());
  looper.setLockTone(true);
  EXPECT_TRUE(looper.shouldProcessAfterChain());

  std::array<float, 1> preChain{{0.25f}};
  looper.process(preChain.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);

  std::array<float, 1> postChain{{0.75f}};
  looper.processPostChain(postChain.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Recording);
  EXPECT_TRUE(looper.isLoopToneLocked());
  EXPECT_FALSE(looper.canTrimToPreviousBar());
}

TEST(LooperEngineTest, StopLeavesTheLoopAvailableForRestart) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> recorded{{0.25f, -0.25f}};
  looper.process(recorded.data(), nullptr, 2, downbeat.data(), 1);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_TRUE(looper.hasLoop());

  looper.requestStop();
  std::array<float, 1> stopped{{0.0f}};
  looper.process(stopped.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_TRUE(looper.hasLoop());

  looper.requestPlay();
  std::array<float, 2> restarted{{0.0f, 0.0f}};
  looper.process(restarted.data(), nullptr, 2, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(restarted[0], 0.25f);
  EXPECT_FLOAT_EQ(restarted[1], -0.25f);
}

TEST(LooperEngineTest, LoopStorageIsBoundedAndRecordingStopsAtCapacity) {
  LooperEngine looper;
  looper.prepare(4.0, 1.0);
  EXPECT_EQ(looper.getCapacitySamples(), 4u);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 6> input{{0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f}};
  looper.process(input.data(), nullptr, 6, downbeat.data(), 1);

  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_EQ(looper.getLoopLengthSamples(), 4u);
  EXPECT_TRUE(looper.wasCapacityReached());
}

TEST(LooperEngineTest, PublishesWaveformAndRecordingProgressForTheUi) {
  LooperEngine looper;
  // Leave headroom so the four-sample probe doesn't hit the recording limit.
  looper.prepare(8.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 4> input{{0.25f, -0.5f, 0.75f, -1.0f}};
  looper.process(input.data(), nullptr, static_cast<int>(input.size()),
                 downbeat.data(), 1);

  EXPECT_EQ(looper.getState(), State::Recording);
  EXPECT_EQ(looper.getDisplayLengthSamples(), 4u);

  std::array<float, 4> waveform{};
  looper.copyWaveform(waveform.data(), static_cast<int>(waveform.size()));
  EXPECT_NEAR(waveform[0], 0.25f, 1e-6f);
  EXPECT_NEAR(waveform[1], 0.5f, 1e-6f);
  EXPECT_NEAR(waveform[2], 0.75f, 1e-6f);
  EXPECT_NEAR(waveform[3], 1.0f, 1e-6f);

  looper.requestStop();
  std::array<float, 1> tail{{0.0f}};
  looper.process(tail.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_FLOAT_EQ(looper.getPlayheadNormalised(), 0.0f);
}


TEST(LooperEngineTest, PlaybackCanPauseAndResumeAtTheSameSample) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 4> take{{0.1f, 0.2f, 0.3f, 0.4f}};
  looper.requestRecord();
  looper.process(take.data(), nullptr, static_cast<int>(take.size()),
                 downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);

  looper.requestPlay();
  std::array<float, 2> firstHalf{{0.0f, 0.0f}};
  looper.process(firstHalf.data(), nullptr, 2, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(firstHalf[0], 0.1f);
  EXPECT_FLOAT_EQ(firstHalf[1], 0.2f);

  looper.requestPause();
  std::array<float, 1> pausedPassThrough{{0.75f}};
  looper.process(pausedPassThrough.data(), nullptr, 1, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Paused);
  EXPECT_FLOAT_EQ(pausedPassThrough[0], 0.75f);
  EXPECT_FLOAT_EQ(looper.getPlayheadNormalised(), 0.5f);
  EXPECT_TRUE(looper.needsTransport());

  looper.requestPlay();
  std::array<float, 2> resumed{{0.0f, 0.0f}};
  looper.process(resumed.data(), nullptr, 2, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(resumed[0], 0.3f);
  EXPECT_FLOAT_EQ(resumed[1], 0.4f);
}

TEST(LooperEngineTest, PlaybackCanStopImmediatelyWithoutAnotherBeat) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 4> take{{0.1f, 0.2f, 0.3f, 0.4f}};
  looper.process(take.data(), nullptr, static_cast<int>(take.size()),
                 downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);

  looper.requestStopImmediately();
  std::array<float, 1> stopped{{0.37f}};
  looper.process(stopped.data(), nullptr, 1, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_FLOAT_EQ(stopped[0], 0.37f);
}

TEST(LooperEngineTest, PreviousBarTrimIsUnavailableUntilOneFullBarIsRecorded) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  EXPECT_FALSE(looper.canTrimToPreviousBar());

  looper.requestRecord();
  std::array<float, 4> firstBar{{0.1f, 0.2f, 0.3f, 0.4f}};
  looper.process(firstBar.data(), nullptr, static_cast<int>(firstBar.size()),
                 downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);
  EXPECT_FALSE(looper.canTrimToPreviousBar());

  // The next non-count-in downbeat confirms the first full bar is complete.
  std::array<float, 1> nextBar{{0.5f}};
  looper.process(nextBar.data(), nullptr, static_cast<int>(nextBar.size()),
                 downbeat.data(), 1);
  EXPECT_TRUE(looper.canTrimToPreviousBar());

  looper.requestStopAtPreviousBar();
  std::array<float, 1> tail{{0.6f}};
  looper.process(tail.data(), nullptr, static_cast<int>(tail.size()), nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_EQ(looper.getLoopLengthSamples(), 4u);
}

TEST(LooperEngineTest, PreviousBarOverdubStopRestoresThePartialBar) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 2> twoBarDownbeats{{
      Beat{0, true, false}, Beat{4, true, false}}};
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};

  // Create a two-bar reference loop.
  looper.requestRecord();
  std::array<float, 8> original{{
      0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f}};
  looper.process(original.data(), nullptr, 8,
                 twoBarDownbeats.data(), 2);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);
  ASSERT_EQ(looper.getLoopLengthSamples(), 8u);

  // Play the first bar so the playhead reaches the second-bar boundary.
  looper.requestPlay();
  std::array<float, 4> firstBarPlayback{};
  looper.process(firstBarPlayback.data(), nullptr, 4, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Playing);

  // Start overdubbing at the start of bar two, then modify only part of it.
  looper.requestBeginOverdub();
  std::array<float, 1> firstOverdubSample{{0.1f}};
  looper.process(firstOverdubSample.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Overdubbing);

  std::array<float, 2> partialBar{{0.2f, 0.3f}};
  looper.process(partialBar.data(), nullptr, 2, nullptr, 0);

  // The previous boundary is nearer: undo this partial bar and resume from
  // its start instead of waiting for the following bar.
  looper.requestEndOverdubAtPreviousBar();
  std::array<float, 1> snapBack{{0.0f}};
  looper.process(snapBack.data(), nullptr, 1, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Playing);
  EXPECT_FLOAT_EQ(snapBack[0], 0.5f);

  std::array<float, 3> remainingBar{{0.0f, 0.0f, 0.0f}};
  looper.process(remainingBar.data(), nullptr, 3, nullptr, 0);
  EXPECT_FLOAT_EQ(remainingBar[0], 0.6f);
  EXPECT_FLOAT_EQ(remainingBar[1], 0.7f);
  EXPECT_FLOAT_EQ(remainingBar[2], 0.8f);
}

TEST(LooperEngineTest, PreviousBarStopTrimsTheCurrentPartialBar) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> firstBar{{0.1f, 0.2f}};
  looper.process(firstBar.data(), nullptr, 2, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  // The next downbeat marks the beginning of bar two.
  std::array<float, 3> secondBar{{0.3f, 0.4f, 0.5f}};
  looper.process(secondBar.data(), nullptr, 3, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  // Pressing just after the boundary chooses that previous boundary,
  // discarding the partial bar rather than recording one more.
  looper.requestStopAtPreviousBar();
  std::array<float, 2> tail{{0.6f, 0.7f}};
  looper.process(tail.data(), nullptr, 2, nullptr, 0);

  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_EQ(looper.getLoopLengthSamples(), 2u);
}

TEST(LooperEngineTest, PreviousBarStopKeepsAtLeastOneCompleteFirstBar) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  looper.requestRecord();
  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> firstBar{{0.1f, 0.2f}};
  looper.process(firstBar.data(), nullptr, 2, downbeat.data(), 1);

  looper.requestStopAtPreviousBar();
  std::array<float, 2> restOfFirstBar{{0.3f, 0.4f}};
  looper.process(restOfFirstBar.data(), nullptr, 2, nullptr, 0);
  EXPECT_EQ(looper.getState(), State::Recording);

  std::array<float, 1> nextBar{{0.5f}};
  looper.process(nextBar.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Stopped);
  EXPECT_EQ(looper.getLoopLengthSamples(), 4u);
}

TEST(LooperEngineTest, PrintedToneModeCapturesAndPlaysAfterTheChain) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);
  looper.setLockTone(true);
  looper.requestRecord();

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> dryInput{{0.1f, 0.2f}};
  looper.process(dryInput.data(), nullptr, 2, downbeat.data(), 1);
  EXPECT_EQ(looper.getState(), State::Empty);
  EXPECT_FLOAT_EQ(dryInput[0], 0.1f);

  std::array<float, 2> processedInput{{0.6f, 0.4f}};
  looper.processPostChain(processedInput.data(), nullptr, 2,
                          downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);
  EXPECT_TRUE(looper.isLoopToneLocked());

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.processPostChain(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);
  ASSERT_EQ(looper.getLoopLengthSamples(), 2u);

  std::array<float, 1> liveBeforeChain{{0.25f}};
  looper.process(liveBeforeChain.data(), nullptr, 1, nullptr, 0);
  EXPECT_FLOAT_EQ(liveBeforeChain[0], 0.25f);

  looper.requestPlay();
  std::array<float, 1> liveAfterChain{{0.1f}};
  looper.processPostChain(liveAfterChain.data(), nullptr, 1, downbeat.data(), 1);
  EXPECT_FLOAT_EQ(liveAfterChain[0], 0.7f);
}


TEST(LooperEngineTest, ExistingLoopKeepsItsTonePathUntilStopped) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> take{{0.2f, 0.3f}};

  // First create an ordinary dry loop.
  looper.setLockTone(false);
  looper.requestRecord();
  EXPECT_FALSE(looper.shouldProcessAfterChain());
  looper.process(take.data(), nullptr, 2, downbeat.data(), 1);
  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);
  EXPECT_FALSE(looper.shouldProcessAfterChain());

  // A new tone-lock preference must not move this currently playing loop
  // to the post-chain stage before the loop has been stopped.
  looper.setLockTone(true);
  EXPECT_FALSE(looper.shouldProcessAfterChain());

  looper.requestStopImmediately();
  std::array<float, 1> stopNow{{0.0f}};
  looper.process(stopNow.data(), nullptr, 1, nullptr, 0);
  ASSERT_EQ(looper.getState(), State::Stopped);
  EXPECT_FALSE(looper.shouldProcessAfterChain());

  // The pending next take can now choose its own stage.
  looper.requestRecord();
  EXPECT_TRUE(looper.shouldProcessAfterChain());
}


TEST(LooperEngineTest, ClearResetsACompletedLoopOnTheAudioThread) {
  LooperEngine looper;
  looper.prepare(48000.0, 1.0);

  const std::array<Beat, 1> downbeat{{Beat{0, true, false}}};
  std::array<float, 2> recorded{{0.25f, -0.25f}};
  looper.requestRecord();
  looper.process(recorded.data(), nullptr, 2, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Recording);

  looper.requestStop();
  std::array<float, 1> finish{{0.0f}};
  looper.process(finish.data(), nullptr, 1, downbeat.data(), 1);
  ASSERT_EQ(looper.getState(), State::Stopped);
  ASSERT_TRUE(looper.hasLoop());

  looper.requestClear();
  std::array<float, 1> passThrough{{0.125f}};
  looper.process(passThrough.data(), nullptr, 1, nullptr, 0);

  EXPECT_EQ(looper.getState(), State::Empty);
  EXPECT_FALSE(looper.hasLoop());
  EXPECT_EQ(looper.getLoopLengthSamples(), 0u);
  EXPECT_EQ(looper.getDisplayLengthSamples(), 0u);
  EXPECT_FLOAT_EQ(looper.getPlayheadNormalised(), 0.0f);
  EXPECT_FLOAT_EQ(passThrough[0], 0.125f);

  std::array<float, 4> waveform{{1.0f, 1.0f, 1.0f, 1.0f}};
  looper.copyWaveform(waveform.data(), static_cast<int>(waveform.size()));
  for (const float peak : waveform)
    EXPECT_FLOAT_EQ(peak, 0.0f);
}

 
TEST(LooperEngineTest, StopPolicyPrefersPreviousBarWithFinalForwardWindow) {
  EXPECT_TRUE(LooperEngine::shouldSnapBackToPreviousBar(0.0f, true));
  EXPECT_TRUE(LooperEngine::shouldSnapBackToPreviousBar(0.50f, true));
  EXPECT_TRUE(LooperEngine::shouldSnapBackToPreviousBar(0.79f, true));
  EXPECT_TRUE(LooperEngine::shouldSnapBackToPreviousBar(0.80f, true));
  EXPECT_FALSE(LooperEngine::shouldSnapBackToPreviousBar(0.81f, true));
  EXPECT_FALSE(LooperEngine::shouldSnapBackToPreviousBar(0.99f, true));

  // Recording cannot trim before its first full bar has been completed.
  EXPECT_FALSE(LooperEngine::shouldSnapBackToPreviousBar(0.50f, false));
  EXPECT_FALSE(LooperEngine::shouldSnapBackToPreviousBar(
      std::numeric_limits<float>::quiet_NaN(), true));
}
