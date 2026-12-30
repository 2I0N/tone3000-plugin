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
  options.label = "RETAIN";
  options.size = 48;
  options.min = 0.0f;
  options.max = 1.0f;
  options.scale = &feedbackScale();
  options.defaultValue = 1.0f;
  options.steps = 101;
  return options;
}

Knob::Options volumeOptions() {
  Knob::Options options;
  options.label = "VOLUME";
  options.size = 48;
  options.min = 0.0f;
  options.max = 1.0f;
  options.scale = &feedbackScale();
  options.defaultValue = 1.0f;
  options.steps = 101;
  return options;
}

constexpr PillButton::Metrics kCompactPill{12, 7, 12.0f, 6};

}  // namespace

LooperView::LooperView(Backend& backend)
    : backend_(backend), feedback_(feedbackOptions()), volume_(volumeOptions()) {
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
  record_.setHelpText("Record or finish a take. Press R to record.");
  record_.onClick = [this] { handleRecordAction(); };

  playStop_.setMetrics(kCompactPill);
  playStop_.setTitle("Play or stop the loop");
  playStop_.setHelpText(
      "Start or stop playback. If the metronome is already running, playback starts at the next bar. Press Space.");
  playStop_.onClick = [this] { togglePlayback(); };

  clear_.setMetrics(kCompactPill);
  clear_.setTitle("Clear the recorded loop");
  clear_.setHelpText("Click once to arm, then click again within 3 seconds to clear the stopped loop.");
  clear_.onClick = [this] { handleClearAction(); };

  overdub_.setMetrics(kCompactPill);
  overdub_.setTitle("Toggle overdubbing");
  overdub_.setHelpText("Layer the live signal into the existing loop.");
  overdub_.onClick = [this] { toggleOverdub(); };

  click_.setMetrics(kCompactPill);
  click_.setTitle("Metronome click");
  click_.setHelpText("Turn the metronome click on or off.");
  click_.onClick = [this] {
    if (backend_.isMetronomeRunning())
      backend_.stopMetronome();
    else
      backend_.startMetronome();
    if (onMetronomeStateChanged)
      onMetronomeStateChanged();
    updateTransportControls();
  };

  lockToneOff_.setMetrics(kCompactPill);
  lockToneOn_.setMetrics(kCompactPill);
  lockToneOff_.setTitle("Use the live rig on the next recording");
  lockToneOn_.setTitle("Print the rig into the next recording");
  lockToneOff_.setHelpText("The next take stays dry and follows the live rig.");
  lockToneOn_.setHelpText("The next take stores the processed rig sound.");
  lockToneOff_.onClick = [this] {
    backend_.setLooperLockTone(true);
    updateTransportControls();
    repaint();
  };
  lockToneOn_.onClick = [this] {
    backend_.setLooperLockTone(false);
    updateTransportControls();
    repaint();
  };
  lockToneOn_.setVisible(false);

  feedback_.setTitle("Overdub loop retention");
  feedback_.setHelpText(
      "Amount of the previous loop kept during overdubbing. 100% keeps it; 0% replaces it.");
  feedback_.onChange = [this](float value) {
    backend_.setLooperFeedback(value);
  };
  volume_.setTitle("Looper playback volume");
  volume_.setHelpText(
      "Level of the recorded loop during playback. Does not change the live input or recorded material.");
  volume_.onChange = [this](float value) {
    backend_.setLooperPlaybackLevel(value);
  };

  // Keyboard shortcuts are handled by this view; child controls are mouse-only
  // so clicking them cannot move keyboard focus away from the shortcut target.
  const auto makeMouseOnly = [](juce::Component& component) {
    component.setWantsKeyboardFocus(false);
    component.setMouseClickGrabsKeyboardFocus(false);
  };
  makeMouseOnly(close_);
  makeMouseOnly(record_);
  makeMouseOnly(playStop_);
  makeMouseOnly(clear_);
  makeMouseOnly(overdub_);
  makeMouseOnly(click_);
  makeMouseOnly(lockToneOff_);
  makeMouseOnly(lockToneOn_);
  makeMouseOnly(feedback_);
  makeMouseOnly(volume_);

  addAndMakeVisible(close_);
  addAndMakeVisible(record_);
  addAndMakeVisible(playStop_);
  addAndMakeVisible(clear_);
  addAndMakeVisible(overdub_);
  addAndMakeVisible(click_);
  addAndMakeVisible(lockToneOff_);
  addAndMakeVisible(lockToneOn_);
  addAndMakeVisible(feedback_);
  addAndMakeVisible(volume_);

  refresh();
}

LooperView::~LooperView() {
  stopTimer();
}

void LooperView::parentHierarchyChanged() {
  if (getParentComponent() != nullptr) {
    grabKeyboardFocus();
    refresh();
    startTimerHz(30);
  } else {
    stopTimer();
  }
}

void LooperView::beginRecording() {
  recordStopQueued_ = false;
  recordQueued_ = true;
  expectedStateAfterCommand_ = kRecording;

  // A running transport gets a one-bar count-in at its next bar boundary.
  // A stopped transport starts with that count-in immediately.
  startedTransportForRecord_ = !backend_.isMetronomeTransportRunning();
  backend_.requestLooperRecordWithCountIn();

  updateTransportControls();
  repaint();
}

void LooperView::stopRecording() {
  if (recordStopQueued_)
    return;

  recordQueued_ = false;
  recordStopQueued_ = true;
  expectedStateAfterCommand_ = kStopped;

  // The audio thread chooses the nearest boundary using the current
  // transport phase at its next callback, avoiding a stale UI phase read.
  backend_.requestLooperStopAtNearestBar();

  updateTransportControls();
  repaint();
}

void LooperView::cancelQueuedRecording() {
  if (backend_.getLooperState() == kRecording) {
    stopRecording();
    return;
  }

  backend_.cancelLooperPendingCommand();
  backend_.cancelMetronomeCountIn();
  recordQueued_ = false;
  recordStopQueued_ = false;
  expectedStateAfterCommand_ = -1;

  if (startedTransportForRecord_)
    backend_.stopMetronome();

  startedTransportForRecord_ = false;
  if (onMetronomeStateChanged)
    onMetronomeStateChanged();
  updateTransportControls();
  repaint();
}

void LooperView::handleClearAction() {
  const int state = backend_.getLooperState();
  if ((state != kStopped && state != kPaused) || !backend_.hasLooperLoop() ||
      clearCommandQueued_)
    return;

  const double now = juce::Time::getMillisecondCounterHiRes();
  if (!clearConfirmPending_ || now > clearConfirmDeadlineMs_) {
    clearConfirmPending_ = true;
    clearConfirmDeadlineMs_ = now + 3000.0;
  } else {
    backend_.requestLooperClear();
    clearConfirmPending_ = false;
    clearCommandQueued_ = true;
  }

  updateTransportControls();
  repaint();
}

void LooperView::togglePlayback() {
  if (!backend_.hasLooperLoop())
    return;

  const int state = backend_.getLooperState();
  if (state == kPlaying) {
    playQueued_ = false;
    backend_.requestLooperPause();
  } else if (state == kPaused || state == kStopped) {
    // The processor resumes a paused clock at its saved phase; a stopped
    // clock starts fresh. Playback itself begins at the next shared downbeat.
    playQueued_ = state == kPaused || backend_.isMetronomeTransportRunning();
    backend_.requestLooperPlay();
  } else {
    return;  // Space never interrupts an active recording or overdub.
  }

  updateTransportControls();
  repaint();
}

void LooperView::handleRecordAction() {
  const int state = backend_.getLooperState();

  if (state == kRecording) {
    stopRecording();
    return;
  }
  if (state == kOverdubbing) {
    stopOverdub();
    return;
  }
  if (recordQueued_) {
    cancelQueuedRecording();
    return;
  }
  if (recordStopQueued_ || overdubCommandQueued_)
    return;

  if (state == kPlaying && overdubArmed_) {
    startOverdub();
    return;
  }

  beginRecording();
}

void LooperView::startOverdub() {
  if (backend_.getLooperState() != kPlaying || !overdubArmed_ ||
      overdubCommandQueued_)
    return;

  if (!backend_.isMetronomeTransportRunning())
    backend_.startLooperTransport();

  backend_.requestLooperBeginOverdub();
  expectedStateAfterCommand_ = kOverdubbing;
  overdubCommandQueued_ = true;
  updateTransportControls();
  repaint();
}

void LooperView::stopOverdub() {
  if (backend_.getLooperState() != kOverdubbing || overdubCommandQueued_)
    return;

  backend_.requestLooperEndOverdubAtNearestBar();
  expectedStateAfterCommand_ = kPlaying;
  overdubCommandQueued_ = true;
  updateTransportControls();
  repaint();
}

void LooperView::toggleOverdub() {
  const int state = backend_.getLooperState();
  if (state != kPlaying || recordQueued_ || recordStopQueued_ ||
      overdubCommandQueued_)
    return;

  // Arming overdub is only a mode selection. The RECORD control starts and
  // stops the actual overdub at the next bar boundary.
  overdubArmed_ = !overdubArmed_;
  updateTransportControls();
  repaint();
}

juce::String LooperView::stateName(int state) const {
  switch (state) {
    case kStopped: return "STOPPED";
    case kPaused: return "PAUSED";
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
  const auto area = getLocalBounds();
  const int height = juce::jlimit(170, 300, area.getHeight() * 48 / 100);
  const int top = area.getHeight() * 28 / 100;
  return {area.getX() + 32, top, juce::jmax(1, area.getWidth() - 64), height};
}

void LooperView::refresh() {
  const int state = backend_.getLooperState();
  const auto length = backend_.getLooperDisplayLengthSamples();
  const double now = juce::Time::getMillisecondCounterHiRes();

  // Key-up can be missed if focus changes while Space is held. Polling from
  // the existing UI timer guarantees the shortcut rearms after physical release.
  if (!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))
    spaceKeyDown_ = false;

  if (clearConfirmPending_ &&
      (state != kStopped || now > clearConfirmDeadlineMs_))
    clearConfirmPending_ = false;
  if (clearCommandQueued_ && !backend_.hasLooperLoop())
    clearCommandQueued_ = false;
  if (playQueued_ && (state == kPlaying || state == kEmpty))
    playQueued_ = false;

  if (state == kRecording) {
    recordQueued_ = false;
    startedTransportForRecord_ = false;
  }
  if (expectedStateAfterCommand_ >= 0 &&
      state == expectedStateAfterCommand_) {
    expectedStateAfterCommand_ = -1;
    recordStopQueued_ = false;
    overdubCommandQueued_ = false;
  }

  backend_.copyLooperWaveform(waveform_.data(), kWaveformPoints);
  displayPlayhead_ = backend_.getLooperPlayheadNormalised();
  const int countInBeat = backend_.getMetronomeCountInBeatNumber();
  const int countInTotal = backend_.getMetronomeCountInBeatsTotal();

  if (state != lastState_ || length != lastDisplayLength_ ||
      std::abs(displayPlayhead_ - lastPlayhead_) > 0.002f ||
      countInBeat != lastCountInBeat_ || countInTotal != lastCountInTotal_) {
    lastState_ = state;
    lastDisplayLength_ = length;
    lastPlayhead_ = displayPlayhead_;
    lastCountInBeat_ = countInBeat;
    lastCountInTotal_ = countInTotal;
    repaint();
  }

  updateTransportControls();
}

void LooperView::updateTransportControls() {
  const int state = backend_.getLooperState();
  const bool playing = state == kPlaying;
  const bool recordModeMatchesLoop =
      backend_.getLooperLockTone() == backend_.isLooperLoopToneLocked();
  const bool canStartOverdub = state == kPlaying && overdubArmed_;
  const bool canPressRecord =
      state == kRecording || state == kOverdubbing || recordQueued_ ||
      recordStopQueued_ || canStartOverdub || !playing || recordModeMatchesLoop;
  record_.setEnabled(canPressRecord && !recordStopQueued_ &&
                     !overdubCommandQueued_);

  if (state == kRecording || recordStopQueued_)
    record_.setLabel("STOP");
  else if (recordQueued_)
    record_.setLabel("CANCEL");
  else if (overdubCommandQueued_)
    record_.setLabel(expectedStateAfterCommand_ == kOverdubbing
                         ? "OVERDUB..."
                         : "STOPPING...");
  else if (state == kOverdubbing)
    record_.setLabel("STOP OVERDUB");
  else if (state == kPlaying && overdubArmed_)
    record_.setLabel("OVERDUB");
  else
    record_.setLabel("RECORD");

  playStop_.setLabel(playQueued_ ? "WAIT..."
                       : playing ? "PAUSE"
                       : state == kPaused ? "RESUME" : "PLAY");
  playStop_.setEnabled(backend_.hasLooperLoop() && state != kRecording &&
                       state != kOverdubbing &&
                       !recordQueued_ && !recordStopQueued_ &&
                       !overdubCommandQueued_ && !playQueued_);

  clear_.setLabel(clearCommandQueued_ ? "CLEARING"
                   : clearConfirmPending_ ? "CONFIRM" : "CLEAR");
  clear_.setEnabled(backend_.hasLooperLoop() &&
                    (state == kStopped || state == kPaused) &&
                    !recordQueued_ && !recordStopQueued_ &&
                    !overdubCommandQueued_ && !playQueued_ &&
                    !clearCommandQueued_);

  overdub_.setEnabled(state == kPlaying && !recordQueued_ &&
                      !recordStopQueued_ && !overdubCommandQueued_);
  overdub_.setLabel(overdubArmed_ ? "ARMED" : "OVERDUB");

  click_.setLabel(backend_.isMetronomeRunning() ? "CLICK ON" : "CLICK OFF");
  const bool lockPreference = backend_.getLooperLockTone();
  const bool currentLoopLocked = backend_.isLooperLoopToneLocked();
  const juce::String currentLoopStatus = !backend_.hasLooperLoop()
      ? "No loop is currently recorded."
      : currentLoopLocked
          ? "The current loop already has its tone printed."
          : "The current loop is dry and follows the live rig.";
  lockToneOff_.setVisible(!lockPreference);
  lockToneOn_.setVisible(lockPreference);
  // These labels describe only the next recording. The current loop's state
  // is reported in the help text, never used as the toggle's label.
  lockToneOff_.setLabel("NEXT DRY");
  lockToneOn_.setLabel("NEXT PRINT");
  lockToneOff_.setHelpText(
      "The next recording will be dry and use the live rig. " + currentLoopStatus);
  lockToneOn_.setHelpText(
      "The next recording will print the current rig into its audio. " + currentLoopStatus);
  const bool canChangeLock = state != kRecording && state != kOverdubbing &&
                             !recordStopQueued_ && !overdubCommandQueued_;
  lockToneOff_.setEnabled(canChangeLock);
  lockToneOn_.setEnabled(canChangeLock);
  feedback_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getLooperFeedback()));
  volume_.setValue(juce::jlimit(0.0f, 1.0f, backend_.getLooperPlaybackLevel()));

  // PillButton::setLabel() refits to its text; restore the shared row
  // geometry after state labels change so controls never drift.
  resized();
}

void LooperView::timerCallback() {
  refresh();
}

void LooperView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);

  const auto area = getLocalBounds();
  const int state = backend_.getLooperState();
  const double sampleRate = backend_.getLooperSampleRate();
  const double seconds = sampleRate > 0.0
      ? static_cast<double>(backend_.getLooperDisplayLengthSamples()) / sampleRate
      : 0.0;
  const double finalSeconds = sampleRate > 0.0
      ? static_cast<double>(backend_.getLooperLoopLengthSamples()) / sampleRate
      : 0.0;

  paint::text(g, "LOOPER", {32, 24, 180, 18}, Fonts::sans(11, true),
              theme::kGray);
  paint::text(g, recordQueued_ ? "COUNT-IN"
                    : playQueued_ ? "WAITING FOR BAR"
                                  : stateName(state),
              {32, 48, 300, 34}, Fonts::sans(22, true), theme::kWhite);

  const auto wave = waveformBounds().toFloat();
  if (recordQueued_) {
    const int countInTotal = juce::jmax(
        1, backend_.getMetronomeCountInBeatsTotal() > 0
               ? backend_.getMetronomeCountInBeatsTotal()
               : backend_.getMetronomeTimeSignatureNumerator());
    const int beat = backend_.getMetronomeCountInBeatNumber();
    const auto counter = backend_.getMetronomeCountInBeatsTotal() > 0
        ? juce::String(juce::jlimit(1, countInTotal, beat)) + " / " +
              juce::String(countInTotal)
        : juce::String("WAITING");
    paint::text(g, counter,
                {area.getCentreX() - 100, 48, 200, 34},
                Fonts::mono(24, true), theme::kWhite,
                juce::Justification::centred);
  } else {
    juce::String timeText;
    if (backend_.hasLooperLoop() && state != kRecording) {
      const double playheadSeconds = displayPlayhead_ * finalSeconds;
      timeText = formatTime(playheadSeconds) + "  /  " + formatTime(finalSeconds);
    } else {
      timeText = formatTime(seconds);
    }
    paint::text(g, timeText,
                {area.getCentreX() - 130, juce::roundToInt(wave.getY()) - 25,
                 260, 20},
                Fonts::mono(14, true), theme::kMuted,
                juce::Justification::centred);
  }

  const float centreY = wave.getCentreY();
  const float barArea = wave.getHeight() * 0.46f;
  g.setColour(theme::kBorder.withAlpha(0.5f));
  g.drawHorizontalLine(juce::roundToInt(centreY), wave.getX(), wave.getRight());

  const float step = wave.getWidth() / static_cast<float>(kWaveformPoints);
  const float barWidth = juce::jmax(1.0f, juce::jmin(3.0f, step * 0.58f));
  const bool hasSignal = std::any_of(
      waveform_.begin(), waveform_.end(),
      [](float peak) { return peak > 0.0005f; });

  g.setColour(hasSignal ? theme::kWhite : theme::kGray.withAlpha(0.45f));
  for (int i = 0; i < kWaveformPoints; ++i) {
    const float peak = waveform_[static_cast<std::size_t>(i)];
    const float height = hasSignal
        ? juce::jlimit(2.0f, barArea,
                       std::sqrt(juce::jmax(0.0f, peak)) * barArea)
        : 2.0f;
    const float x = wave.getX() + (static_cast<float>(i) + 0.5f) * step;
    g.drawLine(x, centreY - height, x, centreY + height, barWidth);
  }

  if (recordStopQueued_ ||
      (backend_.hasLooperLoop() && state != kRecording)) {
    const float normalised = recordStopQueued_ ? 0.0f : displayPlayhead_;
    const float playheadX = wave.getX() + normalised * wave.getWidth();
    g.setColour(theme::kWhite);
    g.drawLine(playheadX, wave.getY() + 4.0f, playheadX,
               wave.getBottom() - 4.0f, 2.0f);
    g.fillEllipse(playheadX - 4.0f, wave.getY(), 8.0f, 8.0f);
  } else if (state == kRecording) {
    g.setColour(theme::kBrandRed);
    g.fillEllipse(wave.getRight() - 5.0f, centreY - 5.0f, 10.0f, 10.0f);
  }

}

void LooperView::resized() {
  const auto area = getLocalBounds();
  close_.setBounds(area.getRight() - 28 - 24, 20, 28, 28);

  constexpr int playWidth = 108;
  constexpr int recordWidth = 196;
  constexpr int clearWidth = 84;
  constexpr int overdubWidth = 108;
  constexpr int clickWidth = 100;
  constexpr int lockWidth = 112;
  constexpr int feedbackWidth = 88;
  constexpr int volumeWidth = 88;
  constexpr int gap = 14;
  constexpr int groupGap = 22;
  const int controlsWidth = playWidth + recordWidth + clearWidth + overdubWidth +
      clickWidth + lockWidth + feedbackWidth + volumeWidth + 6 * gap + groupGap;
  int x = (area.getWidth() - controlsWidth) / 2;
  const int controlCentreY = area.getBottom() - 48;
  const int buttonY = controlCentreY - 22;

  playStop_.setBounds(x, buttonY, playWidth, 44);
  x += playWidth + gap;
  record_.setBounds(x, buttonY - 2, recordWidth, 48);
  x += recordWidth + gap;
  clear_.setBounds(x, buttonY, clearWidth, 44);
  x += clearWidth + gap;
  overdub_.setBounds(x, buttonY, overdubWidth, 44);
  x += overdubWidth + groupGap;
  click_.setBounds(x, buttonY, clickWidth, 44);
  x += clickWidth + gap;
  lockToneOff_.setBounds(x, buttonY, lockWidth, 44);
  lockToneOn_.setBounds(x, buttonY, lockWidth, 44);
  x += lockWidth + gap;
  feedback_.setBounds(x, controlCentreY - Knob::heightFor(48) / 2,
                      feedbackWidth, Knob::heightFor(48));
  x += feedbackWidth + gap;
  volume_.setBounds(x, controlCentreY - Knob::heightFor(48) / 2,
                    volumeWidth, Knob::heightFor(48));

  close_.toFront(false);
}

bool LooperView::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::escapeKey) {
    if (onClose)
      onClose();
    return true;
  }

  if (key.getModifiers().isAnyModifierKeyDown())
    return false;

  const int code = key.getKeyCode();
  if (code == juce::KeyPress::spaceKey) {
    if (!backend_.hasLooperLoop())
      return false;
    if (!spaceKeyDown_) {
      spaceKeyDown_ = true;
      togglePlayback();
    }
    return true;
  }
  if (code == 'r' || code == 'R') {
    handleRecordAction();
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

bool LooperView::keyStateChanged(bool) {
  // The root key listener forwards the physical Space release too, even
  // after focus has moved away from this takeover.
  if (!juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::spaceKey))
    spaceKeyDown_ = false;
  return false;
}

}  // namespace t3k::ui
