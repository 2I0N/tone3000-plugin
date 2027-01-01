#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "TransportBeatEvent.h"

// Sample-clock metronome renderer. All audio-thread state is private to
// process(); control changes cross threads through atomics. Tap history is
// message-thread-only (the UI is its sole caller).
class MetronomeClock {
public:
  static constexpr double kMinTempoBpm = 30.0;
  static constexpr double kMaxTempoBpm = 300.0;
  static constexpr int kNumSounds = 4;

  void prepare(double sampleRate) noexcept {
    if (std::isfinite(sampleRate) && sampleRate > 0.0)
      sampleRate_.store(sampleRate, std::memory_order_relaxed);
  }

  void startTransport() noexcept {
    const bool wasRunning = running_.exchange(true, std::memory_order_acq_rel);
    if (!wasRunning)
      pendingCommand_.store(kStartCommand, std::memory_order_release);
    else
      transportPaused_.store(false, std::memory_order_release);
  }

  // Suspend the shared clock without resetting its beat phase. Resuming the
  // looper can therefore stay aligned with the metronome.
  void pauseTransport() noexcept {
    if (running_.load(std::memory_order_acquire))
      transportPaused_.store(true, std::memory_order_release);
  }

  void start() noexcept {
    startTransport();
    clickEnabled_.store(true, std::memory_order_release);
  }

  // Start a one-shot count-in. If the transport is already running, the
  // count-in begins at its next bar boundary; it never restarts the phase.
  // If stopped, the first count-in beat starts immediately.
  void startWithCountInBars(int bars) noexcept {
    bars = std::clamp(bars, 0, 4);
    const bool wasRunning = running_.exchange(true, std::memory_order_acq_rel);
    transportPaused_.store(false, std::memory_order_release);
    if (wasRunning) {
      pendingCountInBarsAtNextBar_.store(bars, std::memory_order_release);
    } else {
      clickEnabled_.store(true, std::memory_order_release);
      pendingStartCountInBars_.store(bars, std::memory_order_relaxed);
      pendingCommand_.store(kStartWithCountInCommand, std::memory_order_release);
    }
  }

  // Mute the click while preserving the sample clock for a running looper.
  void muteClicks() noexcept {
    clickEnabled_.store(false, std::memory_order_release);
  }

  void cancelScheduledCountIn() noexcept {
    pendingCountInBarsAtNextBar_.store(-1, std::memory_order_release);
    pendingCancelCountIn_.store(true, std::memory_order_release);
  }

  void stop() noexcept {
    clickEnabled_.store(false, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    transportPaused_.store(false, std::memory_order_release);
    pendingCountInBarsAtNextBar_.store(-1, std::memory_order_release);
    pendingCommand_.store(kStopCommand, std::memory_order_release);
  }

  bool isRunning() const noexcept {
    return clickEnabled_.load(std::memory_order_acquire);
  }

  bool isTransportRunning() const noexcept {
    return running_.load(std::memory_order_acquire) &&
           !transportPaused_.load(std::memory_order_acquire);
  }

  float getBarPhase() const noexcept {
    return barPhase_.load(std::memory_order_acquire);
  }

  // Realign the transport to a fresh bar on the next audio callback. The
  // request is consumed by collectBeatEvents(), so the resulting downbeat is
  // shared with the looper at sample offset zero.
  void resetBarPhase() noexcept {
    pendingResetBarPhase_.store(true, std::memory_order_release);
  }

  // Published count-in position for UI feedback. Beat number is one-based
  // and advances from the exact same sample-clock events as the click.
  int getCountInBeatNumber() const noexcept {
    return countInBeatNumber_.load(std::memory_order_acquire);
  }

  int getCountInBeatsTotal() const noexcept {
    return countInBeatsTotal_.load(std::memory_order_acquire);
  }

  void setTempo(double bpm) noexcept {
    if (std::isfinite(bpm))
      tempoBpm_.store(std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm),
                      std::memory_order_relaxed);
  }

  double getTempo() const noexcept {
    return tempoBpm_.load(std::memory_order_relaxed);
  }

  // The denominator is the note value represented by one metronome beat.
  // BPM therefore remains quarter-note BPM: 6/8 at 120 BPM ticks twice per
  // quarter note, while 4/4 ticks once per quarter note.
  void setTimeSignature(int numerator, int denominator) noexcept {
    numerator = std::clamp(numerator, 1, 16);
    if (denominator != 1 && denominator != 2 && denominator != 4 &&
        denominator != 8 && denominator != 16)
      denominator = 4;

    const auto packed = (static_cast<std::uint32_t>(numerator) << 8) |
                        static_cast<std::uint32_t>(denominator);
    timeSignature_.store(packed, std::memory_order_release);
  }

  int getTimeSignatureNumerator() const noexcept {
    return static_cast<int>((timeSignature_.load(std::memory_order_acquire) >> 8) & 0xffu);
  }

  int getTimeSignatureDenominator() const noexcept {
    return static_cast<int>(timeSignature_.load(std::memory_order_acquire) & 0xffu);
  }

  void setCountInBars(int bars) noexcept {
    countInBars_.store(std::clamp(bars, 0, 4), std::memory_order_relaxed);
  }

  int getCountInBars() const noexcept {
    return countInBars_.load(std::memory_order_relaxed);
  }

  // Linear click gain: 1.0 is the existing level, 10.0 is +20 dB.
  void setLevel(float level) noexcept {
    if (std::isfinite(level))
      level_.store(std::clamp(level, 0.0f, 10.0f), std::memory_order_relaxed);
  }

  float getLevel() const noexcept {
    return level_.load(std::memory_order_relaxed);
  }

  // Sound profiles are synthesized in the click oscillator; changing this
  // setting never allocates, loads samples, or touches the guitar signal path.
  void setSound(int sound) noexcept {
    sound_.store(std::clamp(sound, 0, kNumSounds - 1), std::memory_order_relaxed);
  }

  int getSound() const noexcept {
    return sound_.load(std::memory_order_relaxed);
  }

  // Called on the message thread with a monotonic millisecond timestamp.
  // A five-interval median rejects an occasional early/late tap without
  // allowing one outlier to drag the tempo. Intervals outside 30–300 BPM
  // reset the current tap sequence. True means the tempo was updated.
  bool tapTempo(double timestampMs) noexcept {
    if (!std::isfinite(timestampMs))
      return false;

    if (lastTapMs_ < 0.0) {
      lastTapMs_ = timestampMs;
      tapIntervalCount_ = 0;
      tapIntervalWrite_ = 0;
      return false;
    }

    const double intervalMs = timestampMs - lastTapMs_;
    lastTapMs_ = timestampMs;

    if (intervalMs < 200.0 || intervalMs > 2000.0) {
      tapIntervalCount_ = 0;
      tapIntervalWrite_ = 0;
      return false;
    }

    tapIntervalsMs_[tapIntervalWrite_] = intervalMs;
    tapIntervalWrite_ = (tapIntervalWrite_ + 1) % tapIntervalsMs_.size();
    tapIntervalCount_ = std::min(tapIntervalCount_ + 1, tapIntervalsMs_.size());

    auto sorted = tapIntervalsMs_;
    std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(tapIntervalCount_));

    double medianMs = 0.0;
    if ((tapIntervalCount_ & 1u) != 0u) {
      medianMs = sorted[tapIntervalCount_ / 2];
    } else {
      const auto upper = tapIntervalCount_ / 2;
      medianMs = 0.5 * (sorted[upper - 1] + sorted[upper]);
    }

    setTempo(60000.0 / medianMs);
    return true;
  }

  using BeatEvent = TransportBeatEvent;

  // Advance the sample clock and publish every beat's exact offset in this
  // callback. This is called before the guitar chain so the looper can act at
  // the same sample; click audio is rendered later, after the chain.
  int collectBeatEvents(int numSamples, BeatEvent* events,
                        int eventCapacity) noexcept {
    if (numSamples <= 0)
      return 0;

    const int safeCapacity = events == nullptr ? 0 : std::max(0, eventCapacity);
    int eventCount = 0;

    const int command = pendingCommand_.exchange(kNoCommand, std::memory_order_acq_rel);
    if (pendingCancelCountIn_.exchange(false, std::memory_order_acq_rel)) {
      if (countInBeatsRemaining_ > 0) {
        const auto meter = timeSignature_.load(std::memory_order_acquire);
        const int numerator = static_cast<int>((meter >> 8) & 0xffu);
        beatInBar_ = countInBeatInBar_ % std::max(1, numerator);
      }
      countInBeatsRemaining_ = 0;
      countInBeatInBar_ = 0;
      countInBeatNumber_.store(0, std::memory_order_release);
      countInBeatsTotal_.store(0, std::memory_order_release);
    }

    if (command == kStopCommand) {
      audioRunning_ = false;
      countInBeatNumber_.store(0, std::memory_order_release);
      countInBeatsTotal_.store(0, std::memory_order_release);
      nextBeat_ = false;
      firstBeatAfterStart_ = false;
      clickActive_ = false;
      samplesUntilNextBeat_ = 0.0;
      samplesSinceLastBarDownbeat_ = 0;
      barPhase_.store(0.0f, std::memory_order_release);
      return 0;
    }

    if (command == kStartCommand || command == kStartWithCountInCommand) {
      audioRunning_ = true;
      beatInBar_ = 0;
      countInBeatInBar_ = 0;
      const auto meter = timeSignature_.load(std::memory_order_acquire);
      const int numerator = static_cast<int>((meter >> 8) & 0xffu);
      const int countInBars = command == kStartWithCountInCommand
          ? pendingStartCountInBars_.load(std::memory_order_relaxed)
          : countInBars_.load(std::memory_order_relaxed);
      countInBeatsRemaining_ = countInBars * numerator;
      countInBeatNumber_.store(0, std::memory_order_release);
      countInBeatsTotal_.store(countInBeatsRemaining_, std::memory_order_release);
      samplesSinceLastBarDownbeat_ = 0;
      barPhase_.store(0.0f, std::memory_order_release);
      nextBeat_ = true;
      firstBeatAfterStart_ = true;
      clickActive_ = false;
      samplesUntilNextBeat_ = 0.0;
    }

    if (pendingResetBarPhase_.exchange(false, std::memory_order_acq_rel) &&
        audioRunning_) {
      beatInBar_ = 0;
      countInBeatInBar_ = 0;
      countInBeatsRemaining_ = 0;
      countInBeatNumber_.store(0, std::memory_order_release);
      countInBeatsTotal_.store(0, std::memory_order_release);
      samplesSinceLastBarDownbeat_ = 0;
      barPhase_.store(0.0f, std::memory_order_release);
      samplesUntilNextBeat_ = 0.0;
      nextBeat_ = true;
      firstBeatAfterStart_ = true;
      clickActive_ = false;
    }

    if (!audioRunning_ ||
        transportPaused_.load(std::memory_order_acquire))
      return 0;

    const double sampleRate = sampleRate_.load(std::memory_order_relaxed);
    if (sampleRate <= 0.0)
      return 0;

    const double bpm = tempoBpm_.load(std::memory_order_relaxed);
    const auto meter = timeSignature_.load(std::memory_order_acquire);
    const int numerator = static_cast<int>((meter >> 8) & 0xffu);
    const int denominator = static_cast<int>(meter & 0xffu);
    // BPM is quarter-note BPM. A denominator of 8 therefore produces
    // two metronome beats per quarter note (eighth-note clicks).
    const double beatsPerQuarter = static_cast<double>(denominator) / 4.0;
    const double samplesPerBeat =
        sampleRate * 60.0 / (bpm * beatsPerQuarter);
    if (!std::isfinite(samplesPerBeat) || samplesPerBeat < 1.0)
      return 0;

    for (int i = 0; i < numSamples; ++i) {
      if (nextBeat_) {
        // A looper-requested count-in on an already-running transport starts
        // only at a real main-bar boundary, never on an arbitrary beat.
        if (countInBeatsRemaining_ == 0 && beatInBar_ == 0) {
          const int scheduledBars =
              pendingCountInBarsAtNextBar_.exchange(-1, std::memory_order_acq_rel);
          if (scheduledBars >= 0) {
            countInBeatInBar_ = 0;
            countInBeatsRemaining_ = scheduledBars * numerator;
            countInBeatNumber_.store(0, std::memory_order_release);
            countInBeatsTotal_.store(countInBeatsRemaining_, std::memory_order_release);
          }
        }

        bool isDownbeat = false;
        bool isCountIn = false;
        advanceBeat(numerator, isDownbeat, isCountIn);
        if (isDownbeat)
          samplesSinceLastBarDownbeat_ = 0;
        if (eventCount < safeCapacity)
          events[eventCount++] = BeatEvent{i, isDownbeat, isCountIn};

        nextBeat_ = false;
        if (firstBeatAfterStart_) {
          samplesUntilNextBeat_ = samplesPerBeat;
          firstBeatAfterStart_ = false;
        }
      }

      ++samplesSinceLastBarDownbeat_;
      samplesUntilNextBeat_ -= 1.0;
      if (samplesUntilNextBeat_ <= 0.0) {
        // Preserve fractional overshoot. This alternates adjacent integer
        // sample intervals when the ideal beat period is fractional.
        samplesUntilNextBeat_ += samplesPerBeat;
        nextBeat_ = true;
      }
    }

    const double samplesPerBar = samplesPerBeat * static_cast<double>(numerator);
    if (samplesPerBar > 0.0) {
      const float phase = static_cast<float>(
          std::clamp(static_cast<double>(samplesSinceLastBarDownbeat_) /
                         samplesPerBar,
                     0.0, 0.999999));
      barPhase_.store(phase, std::memory_order_release);
    }
    return eventCount;
  }

  // Render the clicks from a previously collected event list. This stays at
  // the end of processBlock so the click is still independent of the guitar
  // chain and guitar Output Level. The event list must be ordered.
  void renderClicks(float* left, float* right, int numSamples,
                    const BeatEvent* events, int numEvents,
                    bool audible = true) noexcept {
    if (left == nullptr || numSamples <= 0)
      return;

    if (!clickEnabled_.load(std::memory_order_acquire)) {
      clickActive_ = false;
      return;
    }

    const double sampleRate = sampleRate_.load(std::memory_order_relaxed);
    if (sampleRate <= 0.0)
      return;

    const int safeEventCount = events == nullptr ? 0 : std::max(0, numEvents);
    const int sound = sound_.load(std::memory_order_relaxed);
    const float level = level_.load(std::memory_order_relaxed);
    int eventIndex = 0;

    for (int i = 0; i < numSamples; ++i) {
      while (eventIndex < safeEventCount &&
             events[eventIndex].sampleOffset < i)
        ++eventIndex;
      while (eventIndex < safeEventCount &&
             events[eventIndex].sampleOffset == i) {
        beginClick(sampleRate, events[eventIndex].isDownbeat, sound);
        ++eventIndex;
      }

      float click = 0.0f;
      if (clickActive_) {
        float waveform = clickCos_;
        if (clickWaveform_ == 1) {
          // A short, hollow wooden knock: fundamental plus its second harmonic.
          waveform = 0.68f * clickCos_ +
                     0.32f * (2.0f * clickCos_ * clickCos_ - 1.0f);
        } else if (clickWaveform_ == 2) {
          // A bright, clipped digital tick with a softly limited edge.
          waveform = std::tanh(2.2f * clickCos_);
        }
        click = clickAmplitude_ * clickEnvelope_ * waveform;
        const float nextCos = clickCos_ * clickCosDelta_ - clickSin_ * clickSinDelta_;
        clickSin_ = clickSin_ * clickCosDelta_ + clickCos_ * clickSinDelta_;
        clickCos_ = nextCos;
        clickEnvelope_ *= clickDecay_;
        if (clickEnvelope_ < 0.001f)
          clickActive_ = false;
      }

      const float scaledClick = click * level;
      if (audible && scaledClick != 0.0f) {
        addClickWithinHeadroom(left[i], scaledClick);
        if (right != nullptr)
          addClickWithinHeadroom(right[i], scaledClick);
      }
    }
  }

  // Standalone clock API used by the metronome tests and simple callers.
  // Processor uses the split collect/render methods to share beat events with
  // the looper without moving click injection into the guitar signal path.
  void process(float* left, float* right, int numSamples,
               bool audible = true) noexcept {
    if (left == nullptr || numSamples <= 0)
      return;
    std::array<BeatEvent, 512> events{};
    const int eventCount =
        collectBeatEvents(numSamples, events.data(), static_cast<int>(events.size()));
    renderClicks(left, right, numSamples, events.data(), eventCount, audible);
  }

private:
  static constexpr int kNoCommand = 0;
  static constexpr int kStartCommand = 1;
  static constexpr int kStopCommand = 2;
  static constexpr int kStartWithCountInCommand = 3;

  // Keep the guitar sample untouched and fit only the click into the
  // available peak headroom. A soft knee avoids a hard edge when the click
  // gain is pushed high; the final sum cannot exceed +/-1 because of the click.
  static void addClickWithinHeadroom(float& output, float click) noexcept {
    const float direction = click < 0.0f ? -1.0f : 1.0f;
    const float room = 1.0f - output * direction;
    if (room <= 0.0f)
      return;

    const float magnitude = std::abs(click);
    const float knee = 0.7f * room;
    float fitted = magnitude;
    if (magnitude > knee) {
      const float span = room - knee;
      fitted = knee + span * std::tanh((magnitude - knee) / span);
    }
    output += direction * fitted;
  }

  void advanceBeat(int numerator, bool& isDownbeat,
                   bool& isCountIn) noexcept {
    isCountIn = countInBeatsRemaining_ > 0;
    if (isCountIn) {
      isDownbeat = countInBeatInBar_ == 0;
      countInBeatNumber_.store(
          countInBeatsTotal_.load(std::memory_order_relaxed) - countInBeatsRemaining_ + 1,
          std::memory_order_release);
      countInBeatInBar_ = (countInBeatInBar_ + 1) % numerator;
      --countInBeatsRemaining_;
      if (countInBeatsRemaining_ == 0)
        beatInBar_ = 0;
    } else {
      isDownbeat = beatInBar_ == 0;
      beatInBar_ = (beatInBar_ + 1) % numerator;
    }
  }

  void beginClick(double sampleRate, bool accented, int sound) noexcept {
    double frequency = accented ? 1760.0 : 1320.0;
    double decaySeconds = 0.009;
    clickAmplitude_ = accented ? 0.34f : 0.24f;
    clickWaveform_ = sound;

    switch (sound) {
      case 1:  // Woodblock
        frequency = accented ? 1244.5 : 932.3;
        decaySeconds = 0.014;
        clickAmplitude_ = accented ? 0.31f : 0.23f;
        break;
      case 2:  // Digital
        frequency = accented ? 2349.3 : 1760.0;
        decaySeconds = 0.0045;
        clickAmplitude_ = accented ? 0.27f : 0.20f;
        break;
      case 3:  // Soft
        frequency = accented ? 880.0 : 659.3;
        decaySeconds = 0.013;
        clickAmplitude_ = accented ? 0.25f : 0.18f;
        break;
      default:  // Classic: preserve the original metronome sound.
        break;
    }

    const double phaseStep = 6.28318530717958647692 * frequency / sampleRate;
    clickEnvelope_ = 1.0f;
    clickCos_ = 1.0f;
    clickSin_ = 0.0f;
    clickCosDelta_ = static_cast<float>(std::cos(phaseStep));
    clickSinDelta_ = static_cast<float>(std::sin(phaseStep));
    clickDecay_ = static_cast<float>(std::exp(-1.0 / (sampleRate * decaySeconds)));
    clickActive_ = true;
  }

  std::atomic<double> sampleRate_{48000.0};
  std::atomic<double> tempoBpm_{120.0};
  std::atomic<std::uint32_t> timeSignature_{(4u << 8) | 4u};
  std::atomic<int> countInBars_{0};
  std::atomic<int> pendingStartCountInBars_{0};
  std::atomic<int> countInBeatNumber_{0};
  std::atomic<int> countInBeatsTotal_{0};
  std::atomic<int> pendingCountInBarsAtNextBar_{-1};
  std::atomic<bool> pendingCancelCountIn_{false};
  std::atomic<bool> pendingResetBarPhase_{false};
  std::atomic<float> barPhase_{0.0f};
  std::atomic<float> level_{1.0f};
  std::atomic<int> sound_{0};
  std::atomic<int> pendingCommand_{kNoCommand};
  // running_ is the transport; clickEnabled_ controls only its audible output.
  std::atomic<bool> running_{false};
  std::atomic<bool> clickEnabled_{false};
  std::atomic<bool> transportPaused_{false};

  // Audio-thread-only clock and oscillator state.
  bool audioRunning_ = false;
  bool nextBeat_ = false;
  bool firstBeatAfterStart_ = false;
  bool clickActive_ = false;
  int beatInBar_ = 0;
  int countInBeatInBar_ = 0;
  int countInBeatsRemaining_ = 0;
  std::uint64_t samplesSinceLastBarDownbeat_ = 0;
  double samplesUntilNextBeat_ = 0.0;
  float clickAmplitude_ = 0.0f;
  int clickWaveform_ = 0;
  float clickEnvelope_ = 0.0f;
  float clickCos_ = 1.0f;
  float clickSin_ = 0.0f;
  float clickCosDelta_ = 1.0f;
  float clickSinDelta_ = 0.0f;
  float clickDecay_ = 1.0f;

  // Message-thread-only tap-tempo state.
  double lastTapMs_ = -1.0;
  std::array<double, 5> tapIntervalsMs_{};
  std::size_t tapIntervalCount_ = 0;
  std::size_t tapIntervalWrite_ = 0;
};
