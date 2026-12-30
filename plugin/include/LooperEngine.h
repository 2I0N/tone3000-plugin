#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

#include "TransportBeatEvent.h"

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
    Overdubbing,
    Paused
  };

  using BeatEvent = TransportBeatEvent;

  static constexpr double kDefaultMaxLoopSeconds = 32.0;
  static constexpr std::size_t kWaveformBins = 2048;

  // Prefer ending at the previous bar for most of the current bar. Keep the
  // final 20% as a forward window in case the stop request was early.
  static constexpr float kSnapBackPhaseLimit = 0.80f;

  static bool shouldSnapBackToPreviousBar(
      float barPhase, bool previousBarAvailable) noexcept {
    return previousBarAvailable && std::isfinite(barPhase) &&
           barPhase <= kSnapBackPhaseLimit;
  }

  // Allocate a fixed-capacity stereo loop buffer. Re-preparing clears the
  // current loop, which is appropriate when the host changes sample rate.
  void prepare(double sampleRate,
               double maxLoopSeconds = kDefaultMaxLoopSeconds) {
    playbackLevelRampStep_ = static_cast<float>(
        1.0 / std::max(1.0, 0.02 * (std::isfinite(sampleRate) && sampleRate > 0.0
                                      ? sampleRate : 48000.0)));
    if (!std::isfinite(maxLoopSeconds) || maxLoopSeconds <= 0.0 ||
        !std::isfinite(sampleRate) || sampleRate <= 0.0) {
      loopLeft_.clear();
      loopRight_.clear();
      overdubBackupLeft_.clear();
      overdubBackupRight_.clear();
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
      overdubBackupLeft_.clear();
      overdubBackupRight_.clear();
      capacity_ = 0;
      resetAudioState();
      return;
    }

    const auto newCapacity = static_cast<std::size_t>(requestedSamples);
    loopLeft_.assign(newCapacity, 0.0f);
    loopRight_.assign(newCapacity, 0.0f);
    overdubBackupLeft_.assign(newCapacity, 0.0f);
    overdubBackupRight_.assign(newCapacity, 0.0f);
    capacity_ = newCapacity;
    waveformSamplesPerBin_ =
        std::max<std::size_t>(1, (capacity_ + kWaveformBins - 1) / kWaveformBins);
    resetAudioState();
  }

  // Commands are applied at the next non-count-in bar downbeat.
  void requestRecord() noexcept {
    pendingRecordLockTone_.store(
        lockToneEnabled_.load(std::memory_order_acquire),
        std::memory_order_release);
    pendingCommand_.store(kRecordCommand, std::memory_order_release);
  }

  void setLockTone(bool enabled) noexcept {
    lockToneEnabled_.store(enabled, std::memory_order_release);
    // During the one-bar count-in, the take has not reached its audio-thread
    // start boundary yet. Let the user change the print mode until then.
    if (pendingCommand_.load(std::memory_order_acquire) == kRecordCommand)
      pendingRecordLockTone_.store(enabled, std::memory_order_release);
  }

  bool getLockTone() const noexcept {
    return lockToneEnabled_.load(std::memory_order_acquire);
  }

  bool isLoopToneLocked() const noexcept {
    return reportedLoopToneLocked_.load(std::memory_order_acquire);
  }

  // The host calls process() before the guitar chain for ordinary dry loops,
  // and processPostChain() after the chain for printed-tone loops.
  bool shouldProcessAfterChain() const noexcept {
    // A queued take chooses its processing stage independently of the loop
    // currently playing. This prevents a new printed-tone take from being
    // captured pre-chain while an older dry loop is active.
    if (pendingCommand_.load(std::memory_order_acquire) == kRecordCommand)
      return pendingRecordLockTone_.load(std::memory_order_acquire);
    return loopToneLocked_;
  }

  bool needsTransport() const noexcept {
    const auto state = getState();
    return state == State::Recording || state == State::Playing ||
           state == State::Overdubbing || state == State::Paused ||
           pendingCommand_.load(std::memory_order_acquire) != kNoCommand;
  }

  void cancelPendingCommand() noexcept {
    pendingCommand_.store(kNoCommand, std::memory_order_release);
  }

  void requestPlay() noexcept {
    pendingCommand_.store(kPlayCommand, std::memory_order_release);
  }

  // Clear a completed loop on the audio thread at the next callback boundary.
  // The sample buffers remain allocated; a future recording overwrites them.
  void requestClear() noexcept {
    pendingCommand_.store(kClearCommand, std::memory_order_release);
  }

  void requestStop() noexcept {
    pendingCommand_.store(kStopCommand, std::memory_order_release);
  }

  void requestStopImmediately() noexcept {
    pendingCommand_.store(kImmediateStopCommand, std::memory_order_release);
  }

  void requestPause() noexcept {
    pendingCommand_.store(kPauseCommand, std::memory_order_release);
  }

  void requestStopAtPreviousBar() noexcept {
    pendingCommand_.store(kPreviousBarStopCommand, std::memory_order_release);
  }

  // Explicit overdub transitions are idempotent and safe to queue separately.
  void requestBeginOverdub() noexcept {
    pendingCommand_.store(kBeginOverdubCommand, std::memory_order_release);
  }

  void requestEndOverdub() noexcept {
    pendingCommand_.store(kEndOverdubCommand, std::memory_order_release);
  }

  // End overdub at the previous bar boundary and discard edits made in the
  // partial bar since that boundary.
  void requestEndOverdubAtPreviousBar() noexcept {
    pendingCommand_.store(kEndOverdubAtPreviousBarCommand,
                          std::memory_order_release);
  }

  // Retain the original toggle for compatibility with existing callers.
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

  // This gain applies only to the loop contribution at the output. The live
  // input and the samples written into the loop during recording/overdub are
  // left unchanged.
  void setPlaybackLevel(float level) noexcept {
    if (std::isfinite(level))
      playbackLevel_.store(std::clamp(level, 0.0f, 1.0f),
                           std::memory_order_relaxed);
  }

  float getPlaybackLevel() const noexcept {
    return playbackLevel_.load(std::memory_order_relaxed);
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

  // True only after at least one full recorded bar has completed. Before
  // that point, the previous metronome boundary predates this take.
  bool canTrimToPreviousBar() const noexcept {
    return reportedCanTrimToPreviousBar_.load(std::memory_order_acquire);
  }

  // Message-thread-safe waveform snapshot. The audio thread writes only the
  // atomic peak envelope, never the loop sample vectors read by playback.
  // Output is resampled to numPoints so the view can choose its own width.
  void copyWaveform(float* output, int numPoints) const noexcept {
    if (output == nullptr || numPoints <= 0)
      return;
    std::fill(output, output + numPoints, 0.0f);
    if (capacity_ == 0)
      return;

    const std::size_t length = getDisplayLengthSamples();
    if (length == 0)
      return;

    const auto usedBins = std::clamp<std::size_t>(
        (length + waveformSamplesPerBin_ - 1) / waveformSamplesPerBin_,
        1, kWaveformBins);
    for (int point = 0; point < numPoints; ++point) {
      const auto first = static_cast<std::size_t>(point) * usedBins /
                         static_cast<std::size_t>(numPoints);
      const auto after = std::max(first + 1,
          static_cast<std::size_t>(point + 1) * usedBins /
              static_cast<std::size_t>(numPoints));
      float peak = 0.0f;
      for (auto bin = first; bin < std::min(after, usedBins); ++bin)
        peak = std::max(peak, waveformPeaks_[bin].load(std::memory_order_relaxed));
      output[point] = peak;
    }
  }

  float getPlayheadNormalised() const noexcept {
    const auto length = reportedLoopLength_.load(std::memory_order_acquire);
    if (length == 0)
      return 0.0f;
    const auto position = reportedPlayPosition_.load(std::memory_order_acquire);
    return std::clamp(static_cast<float>(position) /
                          static_cast<float>(length),
                      0.0f, 1.0f);
  }

  std::size_t getDisplayLengthSamples() const noexcept {
    const auto loopLength = reportedLoopLength_.load(std::memory_order_acquire);
    return loopLength > 0
        ? loopLength
        : reportedRecordingLength_.load(std::memory_order_acquire);
  }

  // Dry loops are captured before the chain and reprocessed through the
  // currently selected rig. Printed-tone loops are handled by the matching
  // post-chain method below.
  void process(float* left, float* right, int numSamples,
               const BeatEvent* events, int numEvents) noexcept {
    if (shouldProcessAfterChain())
      return;
    processStage(left, right, numSamples, events, numEvents);
  }

  // Printed-tone loops capture and play the already processed signal. The
  // same sample-offset transport events keep their commands sample-accurate.
  void processPostChain(float* left, float* right, int numSamples,
                        const BeatEvent* events, int numEvents) noexcept {
    if (!shouldProcessAfterChain())
      return;
    processStage(left, right, numSamples, events, numEvents);
  }

private:
  static constexpr int kNoCommand = 0;
  static constexpr int kRecordCommand = 1;
  static constexpr int kPlayCommand = 2;
  static constexpr int kStopCommand = 3;
  static constexpr int kToggleOverdubCommand = 4;
  static constexpr int kImmediateStopCommand = 5;
  static constexpr int kPreviousBarStopCommand = 6;
  static constexpr int kBeginOverdubCommand = 7;
  static constexpr int kEndOverdubCommand = 8;
  static constexpr int kEndOverdubAtPreviousBarCommand = 9;
  static constexpr int kClearCommand = 10;
  static constexpr int kPauseCommand = 11;

  void resetAudioState() noexcept {
    audioState_ = State::Empty;
    reportedState_.store(static_cast<int>(State::Empty),
                         std::memory_order_release);
    loopLength_ = 0;
    writePosition_ = 0;
    playPosition_ = 0;
    recordingBarStartPosition_ = 0;
    overdubBarStartPosition_ = 0;
    reportedCanTrimToPreviousBar_.store(false, std::memory_order_release);
    loopToneLocked_ = false;
    reportedLoopToneLocked_.store(false, std::memory_order_release);
    reportedLoopLength_.store(0, std::memory_order_release);
    reportedRecordingLength_.store(0, std::memory_order_release);
    reportedPlayPosition_.store(0, std::memory_order_release);
    for (auto& peak : waveformPeaks_)
      peak.store(0.0f, std::memory_order_relaxed);
    pendingCommand_.store(kNoCommand, std::memory_order_release);
    pendingRecordLockTone_.store(false, std::memory_order_release);
    capacityReached_.store(false, std::memory_order_release);
    playbackLevelCurrent_ = playbackLevel_.load(std::memory_order_relaxed);
  }

  void publishState(State state) noexcept {
    audioState_ = state;
    reportedState_.store(static_cast<int>(state), std::memory_order_release);
  }

  void finishRecording() noexcept {
    loopLength_ = writePosition_;
    reportedLoopLength_.store(loopLength_, std::memory_order_release);
    reportedRecordingLength_.store(0, std::memory_order_release);
    playPosition_ = 0;
    reportedPlayPosition_.store(0, std::memory_order_release);
    publishState(loopLength_ > 0 ? State::Stopped : State::Empty);
  }

  void restoreCurrentOverdubBar() noexcept {
    if (loopLength_ == 0)
      return;

    auto index = overdubBarStartPosition_ % loopLength_;
    const auto end = playPosition_ % loopLength_;
    while (index != end) {
      loopLeft_[index] = overdubBackupLeft_[index];
      loopRight_[index] = overdubBackupRight_[index];
      if (++index >= loopLength_)
        index = 0;
    }

    playPosition_ = overdubBarStartPosition_ % loopLength_;
    reportedPlayPosition_.store(playPosition_, std::memory_order_release);
  }

  void applyPendingCommand() noexcept {
    const int command =
        pendingCommand_.exchange(kNoCommand, std::memory_order_acq_rel);
    applyCommand(command);
  }

  void applyCommand(int command) noexcept {
    switch (command) {
      case kRecordCommand:
        if (capacity_ == 0)
          break;
        loopToneLocked_ = pendingRecordLockTone_.load(std::memory_order_acquire);
        reportedLoopToneLocked_.store(loopToneLocked_, std::memory_order_release);
        recordingBarStartPosition_ = 0;
        reportedCanTrimToPreviousBar_.store(false, std::memory_order_release);
        for (auto& peak : waveformPeaks_)
          peak.store(0.0f, std::memory_order_relaxed);
        reportedRecordingLength_.store(0, std::memory_order_release);
        loopLength_ = 0;
        writePosition_ = 0;
        playPosition_ = 0;
        reportedLoopLength_.store(0, std::memory_order_release);
        reportedRecordingLength_.store(0, std::memory_order_release);
        reportedPlayPosition_.store(0, std::memory_order_release);
        capacityReached_.store(false, std::memory_order_release);
        publishState(State::Recording);
        break;

      case kClearCommand:
        // Clear only an inactive loop; active recording and overdub are protected.
        if (audioState_ == State::Stopped || audioState_ == State::Paused ||
            audioState_ == State::Empty) {
          loopLength_ = 0;
          writePosition_ = 0;
          playPosition_ = 0;
          recordingBarStartPosition_ = 0;
          overdubBarStartPosition_ = 0;
          loopToneLocked_ = false;
          reportedLoopToneLocked_.store(false, std::memory_order_release);
          reportedCanTrimToPreviousBar_.store(false, std::memory_order_release);
          reportedLoopLength_.store(0, std::memory_order_release);
          reportedRecordingLength_.store(0, std::memory_order_release);
          reportedPlayPosition_.store(0, std::memory_order_release);
          capacityReached_.store(false, std::memory_order_release);
          for (auto& peak : waveformPeaks_)
            peak.store(0.0f, std::memory_order_relaxed);
          publishState(State::Empty);
        }
        break;

      case kPlayCommand:
        if (loopLength_ > 0 &&
            (audioState_ == State::Stopped || audioState_ == State::Empty ||
             audioState_ == State::Paused)) {
          // A stopped loop starts at its beginning. A paused loop resumes from
          // the exact sample at which the pause command was applied.
          if (audioState_ != State::Paused)
            playPosition_ = 0;
          reportedPlayPosition_.store(playPosition_, std::memory_order_release);
          publishState(State::Playing);
        }
        break;

      case kPauseCommand:
        if (audioState_ == State::Playing)
          publishState(State::Paused);
        break;

      case kStopCommand:
        if (audioState_ == State::Recording) {
          finishRecording();
        } else if (audioState_ == State::Playing ||
                   audioState_ == State::Overdubbing) {
          playPosition_ = 0;
          reportedPlayPosition_.store(0, std::memory_order_release);
          publishState(State::Stopped);
        }
        break;

      case kImmediateStopCommand:
        if (audioState_ == State::Recording) {
          finishRecording();
        } else if (audioState_ == State::Playing ||
                   audioState_ == State::Overdubbing) {
          playPosition_ = 0;
          reportedPlayPosition_.store(0, std::memory_order_release);
          publishState(State::Stopped);
        }
        break;

      case kPreviousBarStopCommand:
        if (audioState_ == State::Recording) {
          if (recordingBarStartPosition_ > 0) {
            writePosition_ = recordingBarStartPosition_;
            reportedRecordingLength_.store(writePosition_, std::memory_order_release);
            finishRecording();
          } else {
            // Do not turn a stop pressed during the first partial bar into
            // an empty loop. The first complete bar is the earliest valid loop.
            pendingCommand_.store(kStopCommand, std::memory_order_release);
          }
        } else if (audioState_ == State::Playing ||
                   audioState_ == State::Overdubbing) {
          playPosition_ = 0;
          reportedPlayPosition_.store(0, std::memory_order_release);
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

      case kBeginOverdubCommand:
        if (audioState_ == State::Playing) {
          overdubBarStartPosition_ = playPosition_;
          publishState(State::Overdubbing);
        }
        break;

      case kEndOverdubCommand:
        if (audioState_ == State::Overdubbing)
          publishState(State::Playing);
        break;

      case kEndOverdubAtPreviousBarCommand:
        if (audioState_ == State::Overdubbing) {
          restoreCurrentOverdubBar();
          publishState(State::Playing);
        }
        break;

      default:
        break;
    }
  }

  void processStage(float* left, float* right, int numSamples,
                    const BeatEvent* events, int numEvents) noexcept {
    if (left == nullptr || numSamples <= 0 || capacity_ == 0)
      return;

    const int pending = pendingCommand_.load(std::memory_order_acquire);
    if (pending == kImmediateStopCommand || pending == kPreviousBarStopCommand ||
        pending == kEndOverdubAtPreviousBarCommand || pending == kClearCommand ||
        pending == kPauseCommand) {
      const int command =
          pendingCommand_.exchange(kNoCommand, std::memory_order_acq_rel);
      if (command == kImmediateStopCommand || command == kPreviousBarStopCommand ||
          command == kEndOverdubAtPreviousBarCommand || command == kClearCommand ||
          command == kPauseCommand)
        applyCommand(command);
    }

    int cursor = 0;
    const int safeEventCount = events == nullptr ? 0 : std::max(0, numEvents);
    for (int eventIndex = 0; eventIndex < safeEventCount; ++eventIndex) {
      const auto& event = events[eventIndex];
      const int offset = event.sampleOffset;
      if (offset < cursor || offset >= numSamples)
        continue;

      processRange(left, right, cursor, offset - cursor);
      cursor = offset;

      if (event.isDownbeat && !event.isCountIn) {
        if (audioState_ == State::Recording) {
          recordingBarStartPosition_ = writePosition_;
          reportedCanTrimToPreviousBar_.store(
              recordingBarStartPosition_ > 0, std::memory_order_release);
        } else if (audioState_ == State::Overdubbing) {
          overdubBarStartPosition_ = playPosition_;
        }
        applyPendingCommand();
      }
    }

    processRange(left, right, cursor, numSamples - cursor);
  }

  void processRange(float* left, float* right, int start, int count) noexcept {
    if (count <= 0)
      return;

    const float feedback = feedback_.load(std::memory_order_relaxed);
    const float playbackTarget = playbackLevel_.load(std::memory_order_relaxed);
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
          const auto waveformBin = std::min(
              kWaveformBins - 1, writePosition_ / waveformSamplesPerBin_);
          const float inputPeak = std::max(std::abs(inputL), std::abs(inputR));
          const float previousPeak =
              waveformPeaks_[waveformBin].load(std::memory_order_relaxed);
          if (inputPeak > previousPeak)
            waveformPeaks_[waveformBin].store(inputPeak, std::memory_order_relaxed);
          ++writePosition_;
          reportedRecordingLength_.store(writePosition_, std::memory_order_release);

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
        overdubBackupLeft_[index] = loopL;
        overdubBackupRight_[index] = loopR;
        loopLeft_[index] = loopL * feedback + liveL;
        loopRight_[index] = loopR * feedback + liveR;
      }

      // Smooth playback-level changes over 20 ms. Apply the gain only to the
      // loop contribution after the overdub write, so it never changes the
      // recorded material or the live guitar mixed alongside it.
      if (playbackLevelCurrent_ < playbackTarget)
        playbackLevelCurrent_ = std::min(playbackTarget,
                                         playbackLevelCurrent_ + playbackLevelRampStep_);
      else if (playbackLevelCurrent_ > playbackTarget)
        playbackLevelCurrent_ = std::max(playbackTarget,
                                         playbackLevelCurrent_ - playbackLevelRampStep_);

      left[sample] = liveL + loopL * playbackLevelCurrent_;
      if (right != nullptr)
        right[sample] = liveR + loopR * playbackLevelCurrent_;

      ++playPosition_;
      if (playPosition_ >= loopLength_)
        playPosition_ = 0;
    }
    reportedPlayPosition_.store(playPosition_, std::memory_order_release);
  }

  std::vector<float> loopLeft_;
  std::vector<float> loopRight_;
  std::vector<float> overdubBackupLeft_;
  std::vector<float> overdubBackupRight_;
  std::size_t capacity_ = 0;
  std::size_t waveformSamplesPerBin_ = 1;

  // Audio-thread-only state.
  State audioState_ = State::Empty;
  std::size_t loopLength_ = 0;
  std::size_t writePosition_ = 0;
  std::size_t playPosition_ = 0;
  std::size_t recordingBarStartPosition_ = 0;
  std::size_t overdubBarStartPosition_ = 0;
  bool loopToneLocked_ = false;

  // UI/control-thread requests and read-only state snapshots.
  std::atomic<int> pendingCommand_{kNoCommand};
  std::atomic<bool> pendingRecordLockTone_{false};
  std::atomic<bool> lockToneEnabled_{false};
  std::atomic<bool> reportedLoopToneLocked_{false};
  std::atomic<bool> reportedCanTrimToPreviousBar_{false};
  std::atomic<int> reportedState_{static_cast<int>(State::Empty)};
  std::atomic<std::size_t> reportedLoopLength_{0};
  std::atomic<std::size_t> reportedRecordingLength_{0};
  std::atomic<std::size_t> reportedPlayPosition_{0};
  std::array<std::atomic<float>, kWaveformBins> waveformPeaks_{};
  std::atomic<float> feedback_{1.0f};
  std::atomic<float> playbackLevel_{1.0f};
  // Audio-thread-only smoothed copy of playbackLevel_.
  float playbackLevelCurrent_ = 1.0f;
  float playbackLevelRampStep_ = 1.0f;
  std::atomic<bool> capacityReached_{false};
};
