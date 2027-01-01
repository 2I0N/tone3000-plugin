// Full-screen loop recorder, inspired by a voice-memo timeline: a live
// waveform, transport playhead and one large record/stop target.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>

#include "backend/Backend.h"
#include "widgets/IconButton.h"
#include "widgets/Knob.h"
#include "widgets/PillButton.h"

namespace t3k::ui {

class LooperView : public juce::Component, private juce::Timer {
public:
  explicit LooperView(Backend& backend);
  ~LooperView() override;

  std::function<void()> onClose;
  std::function<void()> onMetronomeStateChanged;

  void paint(juce::Graphics& g) override;
  void resized() override;
  void parentHierarchyChanged() override;
  bool keyPressed(const juce::KeyPress& key) override;
  bool keyStateChanged(bool isKeyDown) override;

private:
  static constexpr int kEmpty = 0;
  static constexpr int kStopped = 1;
  static constexpr int kRecording = 2;
  static constexpr int kPlaying = 3;
  static constexpr int kOverdubbing = 4;
  static constexpr int kPaused = 5;
  static constexpr int kWaveformPoints = 256;

  void timerCallback() override;
  void refresh();
  void handleRecordAction();
  void handleClearAction();
  void beginRecording();
  void stopRecording();
  void cancelQueuedRecording();
  void startOverdub();
  void stopOverdub();
  void togglePlayback();
  void toggleOverdub();
  void updateTransportControls();
  juce::String stateName(int state) const;
  juce::String formatTime(double seconds) const;
  juce::Rectangle<int> waveformBounds() const;

  Backend& backend_;
  IconButton close_{Icon::X, 28};
  PillButton record_{"RECORD", PillButton::Style::filled};
  PillButton playStop_{"PLAY", PillButton::Style::outline};
  PillButton clear_{"CLEAR", PillButton::Style::outline};
  PillButton overdub_{"OVERDUB", PillButton::Style::outline};
  PillButton click_{"CLICK OFF", PillButton::Style::outline};
  PillButton lockToneOff_{"LOCK TONE", PillButton::Style::outline};
  PillButton lockToneOn_{"LOCK TONE", PillButton::Style::filled};
  Knob feedback_;
  Knob volume_;

  std::array<float, kWaveformPoints> waveform_{};
  int expectedStateAfterCommand_ = -1;
  int lastState_ = -1;
  int lastCountInBeat_ = -1;
  int lastCountInTotal_ = -1;
  std::size_t lastDisplayLength_ = 0;
  float lastPlayhead_ = -1.0f;
  bool recordQueued_ = false;
  bool recordStopQueued_ = false;
  bool overdubArmed_ = false;
  bool overdubCommandQueued_ = false;
  bool startedTransportForRecord_ = false;
  bool clearConfirmPending_ = false;
  bool clearCommandQueued_ = false;
  bool playQueued_ = false;
  bool spaceKeyDown_ = false;
  double clearConfirmDeadlineMs_ = 0.0;
  float displayPlayhead_ = 0.0f;
};

}  // namespace t3k::ui
