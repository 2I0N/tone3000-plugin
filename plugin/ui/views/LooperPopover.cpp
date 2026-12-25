#include "LooperPopover.h"

#include <cmath>

#include "core/Fonts.h"
#include "core/KnobScale.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {
namespace {

const KnobScale& feedbackScale() {
  static const auto scale = scales::linear(0.0, 100.0, "%", 0);
  return scale;
}

Knob::Options feedbackOptions() {
  Knob::Options options;
  options.label = "FEEDBACK";
  options.size = 48;
  options.min = 0.0f;
  options.max = 1.0f;
  options.scale = &feedbackScale();
  options.defaultValue = 1.0f;
  options.steps = 101;
  return options;
}

constexpr int kEmpty = 0;
constexpr int kStopped = 1;
constexpr int kRecording = 2;
constexpr int kPlaying = 3;
constexpr int kOverdubbing = 4;

}  // namespace

LooperPopover::LooperPopover(Backend& backend)
    : backend_(backend), feedback_(feedbackOptions()) {
  setTitle("Looper controls");

  record_.setTitle("Record a new loop");
  record_.setHelpText("Start recording at the next bar. Recording replaces the existing loop.");
  playStop_.setTitle("Play or stop the loop");
  playStop_.setHelpText("Start or stop playback at the next bar.");
  overdub_.setTitle("Toggle overdubbing");
  overdub_.setHelpText("Toggle overdubbing at the next bar. Live input is layered into the loop.");

  feedback_.onChange = [this](float value) {
    backend_.setLooperFeedback(value);
  };

  record_.onClick = [this] {
    if (backend_.getLooperState() == kRecording) {
      pendingExpectedState_ = kPlaying;
      pendingStatus_ = "Finishing recording on the next bar";
      backend_.requestLooperStop();
    } else {
      pendingExpectedState_ = kRecording;
      pendingStatus_ = "Recording starts on the next bar";
      // The looper follows the metronome transport. Start that clock on
      // demand so a Record press cannot remain queued against a stopped clock.
      if (!backend_.isMetronomeRunning())
        backend_.startMetronome();
      backend_.requestLooperRecord();
    }
    sync();
  };

  playStop_.onClick = [this] {
    if (!backend_.hasLooperLoop())
      return;
    if (!backend_.isMetronomeRunning())
      backend_.startMetronome();
    const int state = backend_.getLooperState();
    if (state == kPlaying || state == kOverdubbing) {
      pendingExpectedState_ = kStopped;
      pendingStatus_ = "Stopping on the next bar";
      backend_.requestLooperStop();
    } else {
      pendingExpectedState_ = kPlaying;
      pendingStatus_ = "Playback starts on the next bar";
      backend_.requestLooperPlay();
    }
    sync();
  };

  overdub_.onClick = [this] {
    if (backend_.getLooperState() != kPlaying &&
        backend_.getLooperState() != kOverdubbing)
      return;
    if (!backend_.isMetronomeRunning())
      backend_.startMetronome();
    pendingExpectedState_ = backend_.getLooperState() == kOverdubbing ? kPlaying : kOverdubbing;
    pendingStatus_ = pendingExpectedState_ == kOverdubbing
        ? "Overdub starts on the next bar"
        : "Overdub stops on the next bar";
    backend_.requestLooperOverdub();
    sync();
  };

  addAndMakeVisible(feedback_);
  addAndMakeVisible(record_);
  addAndMakeVisible(playStop_);
  addAndMakeVisible(overdub_);
  setSize(kWidth, kHeight);
  sync();
}

LooperPopover::~LooperPopover() {
  stopTimer();
  close();
}

void LooperPopover::refresh() {
  sync();
  if (isOpen() && !isTimerRunning())
    startTimerHz(10);
}

void LooperPopover::parentHierarchyChanged() {
  if (isOpen()) {
    sync();
    startTimerHz(10);
  } else {
    stopTimer();
  }
}

juce::String LooperPopover::stateName(int state) const {
  switch (state) {
    case kStopped: return "STOPPED";
    case kRecording: return "RECORDING";
    case kPlaying: return "PLAYING";
    case kOverdubbing: return "OVERDUBBING";
    default: return "EMPTY";
  }
}

void LooperPopover::sync() {
  const int state = backend_.getLooperState();
  const bool hasLoop = backend_.hasLooperLoop();
  const bool capacityReached = backend_.isLooperCapacityReached();
  if (state == pendingExpectedState_) {
    pendingExpectedState_ = -1;
    pendingStatus_.clear();
  }

  record_.setLabel(state == kRecording ? "STOP" : "RECORD");
  record_.setEnabled(true);

  const bool playing = state == kPlaying || state == kOverdubbing;
  playStop_.setLabel(playing ? "STOP" : "PLAY");
  playStop_.setEnabled(hasLoop && state != kRecording);

  overdub_.setEnabled(playing);
  overdub_.setLabel(state == kOverdubbing ? "OVERDUB ON" : "OVERDUB");

  feedback_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getLooperFeedback()));

  if (state != lastState_ || hasLoop != lastHasLoop_ ||
      capacityReached != lastCapacityReached_) {
    lastState_ = state;
    lastHasLoop_ = hasLoop;
    lastCapacityReached_ = capacityReached;
    repaint();
    if (onStateChanged)
      onStateChanged();
  }
}

void LooperPopover::timerCallback() {
  if (!isOpen()) {
    stopTimer();
    return;
  }
  sync();
}

void LooperPopover::paint(juce::Graphics& g) {
  const auto bounds = getLocalBounds().toFloat();
  paint::fill(g, bounds, theme::kPanelCorner, theme::kBlack);
  paint::border(g, bounds, theme::kPanelCorner, theme::kBorder);

  paint::text(g, "LOOPER", juce::Rectangle<int>(16, 10, 160, 18),
              Fonts::sans(10, true), theme::kGray);
  paint::text(g, stateName(backend_.getLooperState()),
              juce::Rectangle<int>(16, 31, 180, 24),
              Fonts::sans(17, true), theme::kWhite);

  const double sampleRate = backend_.getLooperSampleRate();
  const double seconds = sampleRate > 0.0
      ? static_cast<double>(backend_.getLooperLoopLengthSamples()) / sampleRate
      : 0.0;
  juce::String detail;
  if (pendingStatus_.isNotEmpty()) {
    detail = pendingStatus_;
  } else {
    detail = backend_.hasLooperLoop()
        ? juce::String(seconds, 2) + " s loop"
        : "No loop recorded";
    if (backend_.isLooperCapacityReached())
      detail += "  ·  Capacity reached";
  }
  paint::text(g, detail, juce::Rectangle<int>(16, 57, 294, 18),
              Fonts::sans(11), theme::kMuted);
}

void LooperPopover::resized() {
  feedback_.setBounds(16, 88, 82, Knob::heightFor(48));
  record_.setBounds(112, 94, 82, 30);
  playStop_.setBounds(202, 94, 82, 30);
  overdub_.setBounds(112, 136, 172, 30);
}

}  // namespace t3k::ui
