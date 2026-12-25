#include "LooperView.h"

#include <algorithm>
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

}  // namespace

LooperView::LooperView(Backend& backend)
    : backend_(backend), feedback_(feedbackOptions()) {
  setOpaque(true);
  setWantsKeyboardFocus(true);
  setMouseClickGrabsKeyboardFocus(false);
  setTitle("Looper");

  close_.setName("Close looper");
  close_.onClick = [this] {
    if (onClose)
      onClose();
  };

  record_.setMetrics({24, 12, 15.0f, 8});
  record_.setTitle("Record or stop recording");
  record_.setHelpText("Starts with a one-bar count-in when the metronome is stopped. Press again to finish at the next bar. Keyboard: R.");
  record_.onClick = [this] {
    if (backend_.getLooperState() == kRecording) {
      stopRecording();
    } else if (recordQueued_) {
      cancelQueuedRecording();
    } else {
      beginRecording();
    }
  };

  playStop_.setTitle("Play or stop the loop");
  playStop_.setHelpText("Start or stop playback at the next bar.");
  playStop_.onClick = [this] { togglePlayback(); };

  overdub_.setTitle("Toggle overdubbing");
  overdub_.setHelpText("Layer live input into the loop at the next bar.");
  overdub_.onClick = [this] { toggleOverdub(); };

  feedback_.onChange = [this](float value) {
    backend_.setLooperFeedback(value);
  };

  addAndMakeVisible(close_);
  addAndMakeVisible(record_);
  addAndMakeVisible(playStop_);
  addAndMakeVisible(overdub_);
  addAndMakeVisible(feedback_);

  refresh();
}

LooperView::~LooperView() {
  stopTimer();
}

void LooperView::parentHierarchyChanged() {
  if (getParentComponent() != nullptr) {
    refresh();
    startTimerHz(30);
  } else {
    stopTimer();
  }
}

void LooperView::beginRecording() {
  recordStopQueued_ = false;
  statusOverride_.clear();
  recordQueued_ = true;
  expectedStateAfterCommand_ = kRecording;

  // If the transport is stopped, start it with a one-shot count-in. This
  // gives the player a full bar to prepare; the count-in does not enter the
  // recorded audio. If it is already running, the engine waits for its next
  // non-count-in bar downbeat.
  if (!backend_.isMetronomeRunning()) {
    startedTransportForRecord_ = true;
    backend_.startMetronomeForLooperRecord();
    if (onMetronomeStateChanged)
      onMetronomeStateChanged();
    statusOverride_ = "ONE BAR COUNT-IN";
  } else {
    startedTransportForRecord_ = false;
    statusOverride_ = "RECORDING STARTS ON NEXT BAR";
  }

  backend_.requestLooperRecord();
  updateTransportControls();
  repaint();
}

void LooperView::stopRecording() {
  if (recordStopQueued_)
    return;
  recordQueued_ = false;
  recordStopQueued_ = true;
  expectedStateAfterCommand_ = kPlaying;
  statusOverride_ = "FINISHING ON NEXT BAR";
  backend_.requestLooperStop();
  updateTransportControls();
  repaint();
}

void LooperView::cancelQueuedRecording() {
  // The downbeat may have committed between the button press and the UI's
  // next timer tick. In that case this is now a real recording to stop.
  if (backend_.getLooperState() == kRecording) {
    stopRecording();
    return;
  }
  backend_.cancelLooperPendingCommand();
  recordQueued_ = false;
  recordStopQueued_ = false;
  expectedStateAfterCommand_ = -1;
  if (startedTransportForRecord_) {
    backend_.stopMetronome();
    if (onMetronomeStateChanged)
      onMetronomeStateChanged();
  }
  startedTransportForRecord_ = false;
  statusOverride_ = "COUNT-IN CANCELLED";
  updateTransportControls();
  repaint();
}

void LooperView::togglePlayback() {
  if (!backend_.hasLooperLoop())
    return;

  if (!backend_.isMetronomeRunning()) {
    backend_.startMetronome();
    if (onMetronomeStateChanged)
      onMetronomeStateChanged();
  }

  const int state = backend_.getLooperState();
  if (state == kPlaying || state == kOverdubbing) {
    statusOverride_ = "STOPPING ON NEXT BAR";
    expectedStateAfterCommand_ = kStopped;
    backend_.requestLooperStop();
  } else {
    statusOverride_ = "PLAYBACK STARTS ON NEXT BAR";
    expectedStateAfterCommand_ = kPlaying;
    backend_.requestLooperPlay();
  }
  updateTransportControls();
  repaint();
}

void LooperView::toggleOverdub() {
  const int state = backend_.getLooperState();
  if (state != kPlaying && state != kOverdubbing)
    return;

  if (!backend_.isMetronomeRunning()) {
    backend_.startMetronome();
    if (onMetronomeStateChanged)
      onMetronomeStateChanged();
  }

  expectedStateAfterCommand_ = state == kOverdubbing ? kPlaying : kOverdubbing;
  statusOverride_ = state == kOverdubbing
      ? "OVERDUB STOPS ON NEXT BAR"
      : "OVERDUB STARTS ON NEXT BAR";
  backend_.requestLooperOverdub();
  updateTransportControls();
  repaint();
}

juce::String LooperView::stateName(int state) const {
  switch (state) {
    case kStopped: return "STOPPED";
    case kRecording: return "RECORDING";
    case kPlaying: return "PLAYING";
    case kOverdubbing: return "OVERDUBBING";
    default: return "READY";
  }
}

juce::String LooperView::formatTime(double seconds) const {
  seconds = std::max(0.0, seconds);
  const int wholeSeconds = static_cast<int>(seconds);
  const int minutes = wholeSeconds / 60;
  const int remainder = wholeSeconds % 60;
  const int tenths = static_cast<int>((seconds - wholeSeconds) * 10.0);
  return juce::String::formatted("%02d:%02d.%d", minutes, remainder, tenths);
}

juce::Rectangle<int> LooperView::waveformBounds() const {
  const auto area = getLocalBounds().reduced(64, 0);
  const int top = juce::jmax(120, area.getHeight() * 3 / 10);
  const int height = juce::jmin(170, juce::jmax(140, area.getHeight() * 38 / 100));
  return {area.getX(), top, area.getWidth(), height};
}

void LooperView::refresh() {
  const int state = backend_.getLooperState();
  const auto length = backend_.getLooperDisplayLengthSamples();

  if (state == kRecording) {
    recordQueued_ = false;
    startedTransportForRecord_ = false;
  }
  if (expectedStateAfterCommand_ >= 0 &&
      state == expectedStateAfterCommand_) {
    expectedStateAfterCommand_ = -1;
    recordStopQueued_ = false;
    statusOverride_.clear();
  }
  backend_.copyLooperWaveform(waveform_.data(), kWaveformPoints);
  const float playhead = backend_.getLooperPlayheadNormalised();
  const int countInBeat = backend_.getMetronomeCountInBeatNumber();
  const int countInTotal = backend_.getMetronomeCountInBeatsTotal();

  if (state != lastState_ || length != lastDisplayLength_ ||
      std::abs(playhead - lastPlayhead_) > 0.002f ||
      countInBeat != lastCountInBeat_ || countInTotal != lastCountInTotal_) {
    lastState_ = state;
    lastDisplayLength_ = length;
    lastPlayhead_ = playhead;
    lastCountInBeat_ = countInBeat;
    lastCountInTotal_ = countInTotal;
    repaint(waveformBounds().expanded(3, 10));
    repaint({16, 18, getWidth() - 32, 112});
  }

  updateTransportControls();
}

void LooperView::updateTransportControls() {
  const int state = backend_.getLooperState();
  const bool playing = state == kPlaying || state == kOverdubbing;

  if (state == kRecording || recordStopQueued_)
    record_.setLabel("STOP RECORDING");
  else if (recordQueued_)
    record_.setLabel(startedTransportForRecord_ ? "CANCEL COUNT-IN" : "CANCEL START");
  else
    record_.setLabel("RECORD");

  playStop_.setLabel(playing ? "STOP" : "PLAY");
  playStop_.setEnabled(backend_.hasLooperLoop() && state != kRecording &&
                       !recordQueued_ && !recordStopQueued_);
  overdub_.setEnabled(playing && !recordStopQueued_);
  overdub_.setLabel(state == kOverdubbing ? "OVERDUB ON" : "OVERDUB");
  feedback_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getLooperFeedback()));
}

void LooperView::timerCallback() {
  refresh();
}

void LooperView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);

  const auto area = getLocalBounds();
  const auto state = backend_.getLooperState();
  const double sampleRate = backend_.getLooperSampleRate();
  const double seconds = sampleRate > 0.0
      ? static_cast<double>(backend_.getLooperDisplayLengthSamples()) / sampleRate
      : 0.0;
  const double finalSeconds = sampleRate > 0.0
      ? static_cast<double>(backend_.getLooperLoopLengthSamples()) / sampleRate
      : 0.0;

  paint::text(g, "LOOPER", {32, 24, 220, 18}, Fonts::sans(11, true),
              theme::kGray);
  const int countInTotalFromClock = backend_.getMetronomeCountInBeatsTotal();
  const int countInBeatFromClock = backend_.getMetronomeCountInBeatNumber();
  const bool showCountIn =
      recordQueued_ && startedTransportForRecord_;
  const int countInTotal = countInTotalFromClock > 0
      ? countInTotalFromClock
      : backend_.getMetronomeTimeSignatureNumerator();
  const int shownCountInBeat = juce::jlimit(
      1, juce::jmax(1, countInTotal),
      countInBeatFromClock > 0 ? countInBeatFromClock : 1);

  paint::text(g, showCountIn ? "GET READY" : stateName(state),
              {32, 49, 420, 38},
              Fonts::sans(25, true), theme::kWhite);

  if (showCountIn) {
    // A dedicated high-contrast card makes the count-in unmistakable. The
    // beat number and progress bars come from the metronome's sample clock,
    // not from a UI timer, so they cannot drift from the click.
    const auto card = juce::Rectangle<float>(
        static_cast<float>(juce::jmax(300, area.getWidth() - 420)),
        22.0f, 340.0f, 92.0f);
    paint::fill(g, card, 12.0f, theme::kSurfaceRaised);
    paint::border(g, card, 12.0f, theme::kBrandBlue, 2.0f);
    paint::text(g, "COUNT-IN  ·  RECORDING STARTS AFTER THIS BAR",
                {juce::roundToInt(card.getX()) + 14, 30, 310, 16},
                Fonts::sans(10, true), theme::kBrandBlue);
    paint::text(g, juce::String(shownCountInBeat),
                {juce::roundToInt(card.getX()) + 14, 47, 48, 48},
                Fonts::sans(36, true), theme::kWhite);
    paint::text(g, "OF " + juce::String(countInTotal),
                {juce::roundToInt(card.getX()) + 62, 64, 56, 20},
                Fonts::sans(12, true), theme::kMuted);

    const int segmentCount = juce::jlimit(1, 16, countInTotal);
    const float segmentGap = 4.0f;
    const float segmentX = card.getX() + 132.0f;
    const float segmentWidth = (card.getWidth() - 148.0f -
        segmentGap * static_cast<float>(segmentCount - 1)) /
        static_cast<float>(segmentCount);
    for (int beat = 0; beat < segmentCount; ++beat) {
      const auto segment = juce::Rectangle<float>(
          segmentX + static_cast<float>(beat) * (segmentWidth + segmentGap),
          card.getCentreY() - 4.0f, segmentWidth, 8.0f);
      const auto colour = beat < shownCountInBeat
          ? theme::kBrandBlue : theme::kGray.withAlpha(0.35f);
      paint::fill(g, segment, 4.0f, colour);
    }
    paint::text(g, "Wait for the count-in to finish.",
                {juce::roundToInt(card.getX()) + 132, 82, 190, 14},
                Fonts::sans(10), theme::kMuted);
  }

  juce::String timeText;
  if (backend_.hasLooperLoop() && state != kRecording) {
    const double playheadSeconds =
        backend_.getLooperPlayheadNormalised() * finalSeconds;
    timeText = formatTime(playheadSeconds) + "  /  " + formatTime(finalSeconds);
  } else {
    timeText = formatTime(seconds);
  }
  paint::text(g, timeText, {32, 91, 220, 22},
              Fonts::mono(15, true), theme::kMuted);

  const auto wave = waveformBounds().toFloat();
  paint::fill(g, wave, 12.0f, theme::kSurface);
  paint::border(g, wave, 12.0f, theme::kBorder);

  const float centreY = wave.getCentreY();
  const float barArea = wave.getHeight() * 0.40f;
  g.setColour(theme::kBorder);
  g.drawHorizontalLine(juce::roundToInt(centreY), wave.getX() + 16.0f,
                       wave.getRight() - 16.0f);

  const float innerWidth = wave.getWidth() - 40.0f;
  const float step = innerWidth / static_cast<float>(kWaveformPoints);
  const float barWidth = juce::jmax(1.0f, juce::jmin(3.0f, step * 0.55f));
  const bool hasSignal = std::any_of(waveform_.begin(), waveform_.end(),
                                    [](float peak) { return peak > 0.0005f; });
  g.setColour(hasSignal ? theme::kWhite : theme::kGray.withAlpha(0.55f));
  for (int i = 0; i < kWaveformPoints; ++i) {
    const float peak = waveform_[static_cast<std::size_t>(i)];
    const float height = hasSignal
        ? juce::jlimit(2.0f, barArea, std::sqrt(juce::jmax(0.0f, peak)) * barArea)
        : 2.0f;
    const float x = wave.getX() + 20.0f + (static_cast<float>(i) + 0.5f) * step;
    g.drawLine(x, centreY - height, x, centreY + height, barWidth);
  }

  if (backend_.hasLooperLoop() && state != kRecording) {
    const float playheadX = wave.getX() + 20.0f +
        backend_.getLooperPlayheadNormalised() * innerWidth;
    g.setColour(theme::kBrandBlue);
    g.drawLine(playheadX, wave.getY() + 10.0f, playheadX,
               wave.getBottom() - 10.0f, 2.0f);
    g.fillEllipse(playheadX - 4.0f, wave.getY() + 5.0f, 8.0f, 8.0f);
  } else if (state == kRecording) {
    const float progressX = wave.getX() + wave.getWidth() - 20.0f;
    g.setColour(theme::kBrandRed);
    g.drawLine(progressX, wave.getY() + 10.0f, progressX,
               wave.getBottom() - 10.0f, 2.0f);
  }

  juce::String status = showCountIn
      ? "Recording begins automatically after the final count-in beat. Press CANCEL COUNT-IN to abort."
      : statusOverride_;
  if (status.isEmpty()) {
    if (state == kRecording)
      status = "Press STOP RECORDING to finish at the next bar";
    else if (recordQueued_)
      status = "A one-bar count-in keeps silence out of the loop";
    else if (backend_.isLooperCapacityReached())
      status = "Maximum loop length reached";
    else if (!backend_.hasLooperLoop())
      status = "Record a loop; recording starts on a bar boundary";
    else
      status = "The loop stays editable in whole-bar steps";
  }
  paint::text(g, status,
              {32, juce::roundToInt(wave.getBottom() + 4.0f),
               area.getWidth() - 280, 20},
              Fonts::sans(12), theme::kMuted);

  if (state == kRecording || state == kOverdubbing) {
    paint::fill(g, {32.0f, wave.getBottom() + 34.0f, 5.0f, 5.0f},
                2.5f, theme::kBrandRed);
  }
}

void LooperView::resized() {
  const auto area = getLocalBounds();
  close_.setBounds(area.getRight() - 28 - 24, 20, 28, 28);

  const int bottom = area.getBottom() - 24;
  record_.setBounds((area.getWidth() - 280) / 2, bottom - 52, 280, 48);
  playStop_.setBounds(area.getCentreX() - 156, bottom - 96, 132, 34);
  overdub_.setBounds(area.getCentreX() + 24, bottom - 96, 132, 34);
  feedback_.setBounds(area.getRight() - 154, bottom - 108, 92,
                      Knob::heightFor(48));
  close_.toFront(false);
}

bool LooperView::keyPressed(const juce::KeyPress& key) {
  if (key.getModifiers().isAnyModifierKeyDown())
    return false;
  const int code = key.getKeyCode();
  if (code == 'r' || code == 'R') {
    if (backend_.getLooperState() == kRecording)
      stopRecording();
    else if (recordQueued_)
      cancelQueuedRecording();
    else
      beginRecording();
    return true;
  }
  if (code == 'p' || code == 'P') {
    togglePlayback();
    return true;
  }
  if (code == 'o' || code == 'O') {
    toggleOverdub();
    return true;
  }
  return false;
}

}  // namespace t3k::ui
