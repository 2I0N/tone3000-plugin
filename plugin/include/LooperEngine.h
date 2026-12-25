#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

// Audio-thread looper core. The host transport supplies beat events with
// sample offsets for each callback; this class deliberately owns no tempo or
// clock. That keeps quantized looper actions phase-locked to the metronome.
//
// Call process() on the pre-chain input buffer. Recorded audio is therefore
// dry with respect to the tone chain, and playback is fed through the current
// guitar rig so the user can change tones while a loop is running.
//
// prepare() allocates storage outside the audio callback. process() performs
// no allocation, locking, I/O, or memory resizing.
class LooperEngine {
public:
  enum class State : int {
    Empty = 0,
    Stopped,
    Recording,
    Playing,
    Overdubbing
  };

  struct BeatEvent {
    int sampleOffset = 0;
    bool isDownbeat = false;
    bool isCountIn = false;
  };

  static constexpr double kDefaultMaxLoopSeconds = 32.0;

  // Allocate a fixed-capacity stereo loop buffer. Re-preparing clears the
  // current loop, which is appropriate when the host changes sample rate.
  void prepare(double sampleRate,
               double maxLoopSeconds = kDefaultMaxLoopSeconds) {
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0 ||
        !std::isfinite(maxLoopSeconds) || maxLoopSeconds <= 0.0) {
      loopLeft_.clear();
      loopRight_.clear();
      capacity_ = 0;
      resetAudioState();
      return;
    }

    const double requestedSamples = sampleRate * maxLoopSeconds;
    const double maxSize =
        static_cast<double>(std::numeric_limits<std::size_t>::max());
    if (!std::isfinite(requestedSamples) || requestedSamples < 1.0 ||
        requestedSamples > maxSize) {
      loopLeft_.clear();
      loopRight_.clear();
      capacity_ = 0;
      resetAudioState();
      return;
    }

    const auto newCapacity = static_cast<std::size_t>(requestedSamples);
    loopLeft_.assign(newCapacity, 0.0f);
    loopRight_.assign(newCapacity, 0.0f);
    capacity_ = newCapacity;
    resetAudioState();
  }

  // Commands are applied at the next non-count-in bar downbeat.
  void requestRecord() noexcept {
    pendingCommand_.store(kRecordCommand, std::memory_order_release);
  }

  void requestPlay() noexcept {
    pendingCommand_.store(kPlayCommand, std::memory_order_release);
  }

  void requestStop() noexcept {
    pendingCommand_.store(kStopCommand, std::memory_order_release);
  }

  // Toggles between Playing and Overdubbing at the next bar downbeat.
  void requestOverdub() noexcept {
    pendingCommand_.store(kToggleOverdubCommand, std::memory_order_release);
  }

  void setFeedback(float feedback) noexcept {
    if (std::isfinite(feedback))
      feedback_.store(std::clamp(feedback, 0.0f, 1.0f),
                      std::memory_order_relaxed);
  }

  float getFeedback() const noexcept {
    return feedback_.load(std::memory_order_relaxed);
  }

  State getState() const noexcept {
    return static_cast<State>(reportedState_.load(std::memory_order_acquire));
  }

  bool hasLoop() const noexcept {
    return reportedLoopLength_.load(std::memory_order_acquire) > 0;
  }

  std::size_t getLoopLengthSamples() const noexcept {
    return reportedLoopLength_.load(std::memory_order_acquire);
  }

  std::size_t getCapacitySamples() const noexcept {
    return capacity_;
  }

  bool wasCapacityReached() const noexcept {
    return capacityReached_.load(std::memory_order_acquire);
  }

  // events must be ordered by sampleOffset and refer to this callback.
  // A command is committed exactly at a non-count-in bar downbeat. Pass
  // nullptr/zero when the transport has no events in this callback.
  //
  // The audio buffer is modified in place only while Playing/Overdubbing:
  // the existing live input is retained and loop playback is added to it.
  // During Recording, live input passes through unchanged while being copied
  // into the loop buffer.
  void process(float* left, float* right, int numSamples,
               const BeatEvent* events, int numEvents) noexcept {
    if (left == nullptr || numSamples <= 0 || capacity_ == 0)
      return;

    int cursor = 0;
    const int safeEventCount = events == nullptr ? 0 : std::max(0, numEvents);
    for (int eventIndex = 0; eventIndex < safeEventCount; ++eventIndex) {
      const auto& event = events[eventIndex];
      const int offset = event.sampleOffset;
      if (offset < cursor || offset >= numSamples)
        continue;

      processRange(left, right, cursor, offset - cursor);
      cursor = offset;

      if (event.isDownbeat && !event.isCountIn)
        applyPendingCommand();
    }

    processRange(left, right, cursor, numSamples - cursor);
  }

private:
  static constexpr int kNoCommand = 0;
  static constexpr int kRecordCommand = 1;
  static constexpr int kPlayCommand = 2;
  static constexpr int kStopCommand = 3;
  static constexpr int kToggleOverdubCommand = 4;

  void resetAudioState() noexcept {
    audioState_ = State::Empty;
    reportedState_.store(static_cast<int>(State::Empty),
                         std::memory_order_release);
    loopLength_ = 0;
    writePosition_ = 0;
    playPosition_ = 0;
    reportedLoopLength_.store(0, std::memory_order_release);
    pendingCommand_.store(kNoCommand, std::memory_order_release);
    capacityReached_.store(false, std::memory_order_release);
  }

  void publishState(State state) noexcept {
    audioState_ = state;
    reportedState_.store(static_cast<int>(state), std::memory_order_release);
  }

  void finishRecording() noexcept {
    loopLength_ = writePosition_;
    reportedLoopLength_.store(loopLength_, std::memory_order_release);
    playPosition_ = 0;
    publishState(loopLength_ > 0 ? State::Playing : State::Empty);
  }

  void applyPendingCommand() noexcept {
    const int command =
        pendingCommand_.exchange(kNoCommand, std::memory_order_acq_rel);

    switch (command) {
      case kRecordCommand:
        if (capacity_ == 0)
          break;
        loopLength_ = 0;
        writePosition_ = 0;
        playPosition_ = 0;
        reportedLoopLength_.store(0, std::memory_order_release);
        capacityReached_.store(false, std::memory_order_release);
        publishState(State::Recording);
        break;

      case kPlayCommand:
        if (loopLength_ > 0 &&
            (audioState_ == State::Stopped || audioState_ == State::Empty)) {
          playPosition_ = 0;
          publishState(State::Playing);
        }
        break;

      case kStopCommand:
        if (audioState_ == State::Recording) {
          finishRecording();
        } else if (audioState_ == State::Playing ||
                   audioState_ == State::Overdubbing) {
          publishState(State::Stopped);
        }
        break;

      case kToggleOverdubCommand:
        if (audioState_ == State::Playing) {
          publishState(State::Overdubbing);
        } else if (audioState_ == State::Overdubbing) {
          publishState(State::Playing);
        }
        break;

      default:
        break;
    }
  }

  void processRange(float* left, float* right, int start, int count) noexcept {
    if (count <= 0)
      return;

    const float feedback = feedback_.load(std::memory_order_relaxed);
    for (int sample = start; sample < start + count; ++sample) {
      if (audioState_ == State::Recording) {
        if (writePosition_ >= capacity_) {
          capacityReached_.store(true, std::memory_order_release);
          finishRecording();
        } else {
          const float inputL = left[sample];
          const float inputR = right != nullptr ? right[sample] : inputL;
          loopLeft_[writePosition_] = inputL;
          loopRight_[writePosition_] = inputR;
          ++writePosition_;

          if (writePosition_ >= capacity_) {
            capacityReached_.store(true, std::memory_order_release);
            finishRecording();
          }
          continue;
        }
      }

      if (audioState_ != State::Playing &&
          audioState_ != State::Overdubbing)
        continue;

      if (loopLength_ == 0) {
        publishState(State::Empty);
        continue;
      }

      const std::size_t index = playPosition_;
      const float liveL = left[sample];
      const float liveR = right != nullptr ? right[sample] : liveL;
      const float loopL = loopLeft_[index];
      const float loopR = loopRight_[index];

      if (audioState_ == State::Overdubbing) {
        loopLeft_[index] = loopL * feedback + liveL;
        loopRight_[index] = loopR * feedback + liveR;
      }

      left[sample] = liveL + loopL;
      if (right != nullptr)
        right[sample] = liveR + loopR;

      ++playPosition_;
      if (playPosition_ >= loopLength_)
        playPosition_ = 0;
    }
  }

  std::vector<float> loopLeft_;
  std::vector<float> loopRight_;
  std::size_t capacity_ = 0;

  // Audio-thread-only state.
  State audioState_ = State::Empty;
  std::size_t loopLength_ = 0;
  std::size_t writePosition_ = 0;
  std::size_t playPosition_ = 0;

  // UI/control-thread requests and read-only state snapshots.
  std::atomic<int> pendingCommand_{kNoCommand};
  std::atomic<int> reportedState_{static_cast<int>(State::Empty)};
  std::atomic<std::size_t> reportedLoopLength_{0};
  std::atomic<float> feedback_{1.0f};
  std::atomic<bool> capacityReached_{false};
};
