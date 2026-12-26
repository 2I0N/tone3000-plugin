#include "MetronomeClock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <vector>

namespace {

std::vector<float> render(MetronomeClock& clock, int totalSamples,
                          const std::vector<int>& blockSizes) {
  std::vector<float> left(static_cast<std::size_t>(totalSamples), 0.0f);
  std::vector<float> right(static_cast<std::size_t>(totalSamples), 0.0f);
  int offset = 0;
  std::size_t block = 0;

  while (offset < totalSamples) {
    const int requested = blockSizes[block % blockSizes.size()];
    const int count = std::min(requested, totalSamples - offset);
    clock.process(left.data() + offset, right.data() + offset, count);
    offset += count;
    ++block;
  }

  return left;
}

}  // namespace

TEST(MetronomeClockTest, LevelSupportsBoostAndClampsRange) {
  MetronomeClock clock;
  EXPECT_FLOAT_EQ(clock.getLevel(), 1.0f);

  clock.setLevel(2.5f);
  EXPECT_FLOAT_EQ(clock.getLevel(), 2.5f);

  clock.setLevel(99.0f);
  EXPECT_FLOAT_EQ(clock.getLevel(), 10.0f);

  clock.setLevel(-1.0f);
  EXPECT_FLOAT_EQ(clock.getLevel(), 0.0f);
}

TEST(MetronomeClockTest, BoostedClickUsesAvailableHeadroomWithoutClipping) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setLevel(10.0f);
  clock.start();

  std::vector<float> left(2048, 0.95f);
  std::vector<float> right(2048, 0.95f);
  clock.process(left.data(), right.data(), static_cast<int>(left.size()));

  for (const float sample : left) {
    EXPECT_LE(sample, 1.0f);
    EXPECT_GE(sample, -1.0f);
  }
  for (const float sample : right) {
    EXPECT_LE(sample, 1.0f);
    EXPECT_GE(sample, -1.0f);
  }
}

TEST(MetronomeClockTest, SilentProcessingKeepsTheClockMoving) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.start();

  std::vector<float> silent(24000, 0.0f);
  clock.process(silent.data(), nullptr, static_cast<int>(silent.size()), false);
  EXPECT_TRUE(std::all_of(silent.begin(), silent.end(), [](float x) { return x == 0.0f; }));

  std::vector<float> audible(512, 0.0f);
  clock.process(audible.data(), nullptr, static_cast<int>(audible.size()), true);
  EXPECT_NEAR(audible[0], 0.24f, 1.0e-5f);
}


TEST(MetronomeClockTest, HigherBoostProducesMoreClickEnergy) {
  const auto renderEnergy = [](float level) {
    MetronomeClock clock;
    clock.prepare(48000.0);
    clock.setTempo(120.0);
    clock.setLevel(level);
    clock.start();

    std::vector<float> output(2048, 0.0f);
    clock.process(output.data(), nullptr, static_cast<int>(output.size()));

    double energy = 0.0;
    for (const float sample : output)
      energy += static_cast<double>(sample) * sample;
    return energy;
  };

  EXPECT_GT(renderEnergy(10.0f), renderEnergy(5.0f));
}

TEST(MetronomeClockTest, EmitsQuarterNoteBeatsAtExactSamplePositions) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setLevel(1.0f);
  clock.start();

  const auto output = render(clock, 48000 * 3, {512});

  EXPECT_NEAR(output[0], 0.34f, 1.0e-5f);          // Bar downbeat.
  EXPECT_NEAR(output[24000], 0.24f, 1.0e-5f);      // Beat two.
  EXPECT_NEAR(output[48000], 0.24f, 1.0e-5f);      // Beat three.
  EXPECT_NEAR(output[72000], 0.24f, 1.0e-5f);      // Beat four.
  EXPECT_NEAR(output[96000], 0.34f, 1.0e-5f);      // Next bar.
}

TEST(MetronomeClockTest, UsesNumeratorForBarAccent) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(3, 4);
  clock.setLevel(1.0f);
  clock.start();

  const auto output = render(clock, 48000 * 3, {256});

  EXPECT_NEAR(output[0], 0.34f, 1.0e-5f);
  EXPECT_NEAR(output[24000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[48000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[72000], 0.34f, 1.0e-5f);
  EXPECT_NEAR(output[96000], 0.24f, 1.0e-5f);
}

TEST(MetronomeClockTest, DenominatorChangesBeatSpacing) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(6, 8);
  clock.setLevel(1.0f);
  clock.start();

  const auto output = render(clock, 48000, {512});

  EXPECT_NEAR(output[0], 0.34f, 1.0e-5f);
  EXPECT_NEAR(output[12000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[24000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[36000], 0.24f, 1.0e-5f);
}

TEST(MetronomeClockTest, CountInRunsCompleteBarsBeforeTheFirstMainDownbeat) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.setCountInBars(1);
  clock.setLevel(1.0f);
  clock.start();

  const auto output = render(clock, 48000 * 3, {512});

  EXPECT_NEAR(output[0], 0.34f, 1.0e-5f);
  EXPECT_NEAR(output[24000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[48000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[72000], 0.24f, 1.0e-5f);
  EXPECT_NEAR(output[96000], 0.34f, 1.0e-5f);
  EXPECT_NEAR(output[120000], 0.24f, 1.0e-5f);
}

TEST(MetronomeClockTest, OutputIsIndependentOfHostBlockSize) {
  MetronomeClock regular;
  MetronomeClock irregular;
  regular.prepare(48000.0);
  irregular.prepare(48000.0);
  regular.setTempo(117.0);
  irregular.setTempo(117.0);
  regular.setTimeSignature(7, 8);
  irregular.setTimeSignature(7, 8);
  regular.start();
  irregular.start();

  const auto a = render(regular, 48000 * 5, {512});
  const auto b = render(irregular, 48000 * 5, {127, 511, 1024, 63, 256});

  ASSERT_EQ(a.size(), b.size());
  EXPECT_TRUE(std::equal(a.begin(), a.end(), b.begin()));
}

TEST(MetronomeClockTest, StopImmediatelySilencesTheClock) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.start();

  std::vector<float> before(512, 0.0f);
  clock.process(before.data(), nullptr, static_cast<int>(before.size()));
  ASSERT_GT(*std::max_element(before.begin(), before.end()), 0.0f);

  clock.stop();
  std::vector<float> after(512, 0.0f);
  clock.process(after.data(), nullptr, static_cast<int>(after.size()));
  EXPECT_TRUE(std::all_of(after.begin(), after.end(), [](float sample) {
    return sample == 0.0f;
  }));
  EXPECT_FALSE(clock.isRunning());
}

TEST(MetronomeClockTest, SelectableSoundsProduceDistinctClicks) {
  std::array<std::vector<float>, MetronomeClock::kNumSounds> rendered;
  for (int sound = 0; sound < MetronomeClock::kNumSounds; ++sound) {
    MetronomeClock clock;
    clock.prepare(48000.0);
    clock.setSound(sound);
    clock.start();
    rendered[static_cast<size_t>(sound)] = render(clock, 512, {512});
  }

  for (size_t i = 1; i < rendered.size(); ++i) {
    EXPECT_FALSE(std::equal(rendered[0].begin(), rendered[0].end(),
                            rendered[i].begin()));
  }
}

TEST(MetronomeClockTest, SoundSelectionIsClamped) {
  MetronomeClock clock;
  EXPECT_EQ(clock.getSound(), 0);
  clock.setSound(-10);
  EXPECT_EQ(clock.getSound(), 0);
  clock.setSound(99);
  EXPECT_EQ(clock.getSound(), MetronomeClock::kNumSounds - 1);
}

TEST(MetronomeClockTest, TapTempoUsesMedianOfRecentIntervals) {
  MetronomeClock clock;
  EXPECT_FALSE(clock.tapTempo(0.0));
  EXPECT_TRUE(clock.tapTempo(500.0));
  EXPECT_TRUE(clock.tapTempo(1000.0));
  EXPECT_TRUE(clock.tapTempo(1510.0));
  EXPECT_TRUE(clock.tapTempo(2000.0));
  EXPECT_TRUE(clock.tapTempo(2500.0));
  EXPECT_NEAR(clock.getTempo(), 120.0, 1.0e-9);
}

TEST(MetronomeClockTest, TapTempoRejectsOutlierIntervals) {
  MetronomeClock clock;
  EXPECT_FALSE(clock.tapTempo(0.0));
  EXPECT_TRUE(clock.tapTempo(500.0));
  EXPECT_TRUE(clock.tapTempo(1000.0));
  EXPECT_TRUE(clock.tapTempo(1500.0));
  EXPECT_TRUE(clock.tapTempo(2400.0));  // One late tap: 900 ms.
  EXPECT_TRUE(clock.tapTempo(2900.0));
  EXPECT_NEAR(clock.getTempo(), 120.0, 1.0e-9);
}

TEST(MetronomeClockTest, LongPauseStartsANewTapSequence) {
  MetronomeClock clock;
  clock.setTempo(90.0);
  EXPECT_FALSE(clock.tapTempo(0.0));
  EXPECT_TRUE(clock.tapTempo(600.0));
  EXPECT_NEAR(clock.getTempo(), 100.0, 1.0e-9);

  EXPECT_FALSE(clock.tapTempo(3600.0));  // More than 2.5 s: reset history.
  EXPECT_NEAR(clock.getTempo(), 100.0, 1.0e-9);
  EXPECT_TRUE(clock.tapTempo(4200.0));
  EXPECT_NEAR(clock.getTempo(), 100.0, 1.0e-9);
}

TEST(MetronomeClockTest, TempoAndTimeSignatureInputsAreClamped) {
  MetronomeClock clock;
  clock.setTempo(999.0);
  EXPECT_DOUBLE_EQ(clock.getTempo(), MetronomeClock::kMaxTempoBpm);
  clock.setTempo(1.0);
  EXPECT_DOUBLE_EQ(clock.getTempo(), MetronomeClock::kMinTempoBpm);

  clock.setTimeSignature(99, 3);
  EXPECT_EQ(clock.getTimeSignatureNumerator(), 16);
  EXPECT_EQ(clock.getTimeSignatureDenominator(), 4);
  clock.setTimeSignature(0, 8);
  EXPECT_EQ(clock.getTimeSignatureNumerator(), 1);
  EXPECT_EQ(clock.getTimeSignatureDenominator(), 8);
}

TEST(MetronomeClockTest, ExportsBeatEventsAtExactHostSampleOffsets) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 4> events{};
  const int count = clock.collectBeatEvents(
      24001, events.data(), static_cast<int>(events.size()));

  ASSERT_EQ(count, 2);
  EXPECT_EQ(events[0].sampleOffset, 0);
  EXPECT_TRUE(events[0].isDownbeat);
  EXPECT_FALSE(events[0].isCountIn);
  EXPECT_EQ(events[1].sampleOffset, 24000);
  EXPECT_FALSE(events[1].isDownbeat);
  EXPECT_FALSE(events[1].isCountIn);
}

TEST(MetronomeClockTest, ExportedEventsDistinguishCountInFromMainDownbeat) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(2, 4);
  clock.setCountInBars(1);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 4> events{};
  const int count = clock.collectBeatEvents(
      48001, events.data(), static_cast<int>(events.size()));

  ASSERT_EQ(count, 3);
  EXPECT_TRUE(events[0].isDownbeat);
  EXPECT_TRUE(events[0].isCountIn);
  EXPECT_FALSE(events[1].isDownbeat);
  EXPECT_TRUE(events[1].isCountIn);
  EXPECT_TRUE(events[2].isDownbeat);
  EXPECT_FALSE(events[2].isCountIn);
  EXPECT_EQ(events[2].sampleOffset, 48000);
}

TEST(MetronomeClockTest, LooperRecordStartCanUseOneShotCountInWithoutChangingPreference) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(1, 4);
  clock.startWithCountInBars(1);

  std::array<MetronomeClock::BeatEvent, 2> events{};
  const int count = clock.collectBeatEvents(
      24001, events.data(), static_cast<int>(events.size()));

  ASSERT_EQ(count, 2);
  EXPECT_TRUE(events[0].isDownbeat);
  EXPECT_TRUE(events[0].isCountIn);
  EXPECT_TRUE(events[1].isDownbeat);
  EXPECT_FALSE(events[1].isCountIn);
  EXPECT_EQ(events[0].sampleOffset, 0);
  EXPECT_EQ(events[1].sampleOffset, 24000);
  EXPECT_EQ(clock.getCountInBars(), 0);
}

TEST(MetronomeClockTest, PublishesSampleAccurateCountInBeatProgress) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.startWithCountInBars(1);

  std::array<MetronomeClock::BeatEvent, 4> events{};
  const int count = clock.collectBeatEvents(
      48001, events.data(), static_cast<int>(events.size()));

  ASSERT_EQ(count, 3);
  EXPECT_EQ(clock.getCountInBeatsTotal(), 4);
  EXPECT_EQ(clock.getCountInBeatNumber(), 3);

  clock.stop();
  clock.collectBeatEvents(1, events.data(), static_cast<int>(events.size()));
  EXPECT_EQ(clock.getCountInBeatsTotal(), 0);
  EXPECT_EQ(clock.getCountInBeatNumber(), 0);
}


TEST(MetronomeClockTest, LooperCountInOnRunningTransportWaitsForNextFullBar) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 8> events{};
  const int initialCount = clock.collectBeatEvents(
      48001, events.data(), static_cast<int>(events.size()));
  ASSERT_EQ(initialCount, 3);

  // Requested halfway through the current bar: the next bar starts the
  // count-in, and recording can only start after that complete bar.
  clock.startWithCountInBars(1);
  const int boundaryCount = clock.collectBeatEvents(
      48000, events.data(), static_cast<int>(events.size()));
  ASSERT_EQ(boundaryCount, 2);
  EXPECT_FALSE(events[0].isCountIn);
  EXPECT_TRUE(events[1].isDownbeat);
  EXPECT_TRUE(events[1].isCountIn);
  EXPECT_EQ(events[1].sampleOffset, 47999);
  EXPECT_EQ(clock.getCountInBeatNumber(), 1);
  EXPECT_EQ(clock.getCountInBeatsTotal(), 4);
}

TEST(MetronomeClockTest, MutingClickLeavesTransportAndBeatEventsRunning) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.start();
  clock.muteClicks();

  EXPECT_FALSE(clock.isRunning());
  EXPECT_TRUE(clock.isTransportRunning());

  std::array<MetronomeClock::BeatEvent, 4> events{};
  const int count = clock.collectBeatEvents(
      1, events.data(), static_cast<int>(events.size()));
  ASSERT_EQ(count, 1);
  EXPECT_TRUE(events[0].isDownbeat);

  std::array<float, 1> output{{0.0f}};
  clock.renderClicks(output.data(), nullptr, 1, events.data(), count, true);
  EXPECT_FLOAT_EQ(output[0], 0.0f);
}

TEST(MetronomeClockTest, PublishesNormalisedPositionWithinTheCurrentBar) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 4> events{};
  clock.collectBeatEvents(24000, events.data(), static_cast<int>(events.size()));
  EXPECT_NEAR(clock.getBarPhase(), 0.25f, 0.0001f);
}

TEST(MetronomeClockTest, ResetBarPhaseEmitsADownbeatAtTheNextBlockStart) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 4> events{};
  clock.collectBeatEvents(12000, events.data(), static_cast<int>(events.size()));
  EXPECT_NEAR(clock.getBarPhase(), 0.125f, 0.0001f);

  clock.resetBarPhase();
  const int count = clock.collectBeatEvents(
      64, events.data(), static_cast<int>(events.size()));

  ASSERT_EQ(count, 1);
  EXPECT_EQ(events[0].sampleOffset, 0);
  EXPECT_TRUE(events[0].isDownbeat);
  EXPECT_FALSE(events[0].isCountIn);
  EXPECT_LT(clock.getBarPhase(), 0.001f);
}


TEST(MetronomeClockTest, PausingAndResumingPreservesTheSharedClockPhase) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.setTempo(120.0);
  clock.setTimeSignature(4, 4);
  clock.start();

  std::array<MetronomeClock::BeatEvent, 4> events{};
  clock.collectBeatEvents(12000, events.data(), static_cast<int>(events.size()));
  const float phaseBeforePause = clock.getBarPhase();
  EXPECT_NEAR(phaseBeforePause, 0.125f, 0.0001f);

  clock.pauseTransport();
  EXPECT_FALSE(clock.isTransportRunning());
  EXPECT_TRUE(clock.isRunning());  // The click preference is retained while paused.

  const int pausedEvents = clock.collectBeatEvents(
      12000, events.data(), static_cast<int>(events.size()));
  EXPECT_EQ(pausedEvents, 0);
  EXPECT_FLOAT_EQ(clock.getBarPhase(), phaseBeforePause);

  clock.startTransport();
  EXPECT_TRUE(clock.isTransportRunning());
  clock.collectBeatEvents(12000, events.data(), static_cast<int>(events.size()));
  EXPECT_NEAR(clock.getBarPhase(), 0.25f, 0.0001f);
}

TEST(MetronomeClockTest, SilentTransportStartDoesNotEnableTheClick) {
  MetronomeClock clock;
  clock.prepare(48000.0);
  clock.startTransport();

  EXPECT_TRUE(clock.isTransportRunning());
  EXPECT_FALSE(clock.isRunning());

  std::array<MetronomeClock::BeatEvent, 4> events{};
  const int count = clock.collectBeatEvents(
      1, events.data(), static_cast<int>(events.size()));
  ASSERT_EQ(count, 1);
  EXPECT_TRUE(events[0].isDownbeat);

  std::array<float, 1> output{{0.0f}};
  clock.renderClicks(output.data(), nullptr, 1, events.data(), count, true);
  EXPECT_FLOAT_EQ(output[0], 0.0f);
}
