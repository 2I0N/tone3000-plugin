// Full-width top bar (port of PluginHeader.tsx): logo, preset controls,
// stereo toggle, tuner, metronome, undo/redo and the account menu.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "AccountMenu.h"
#include "MetronomePopover.h"
#include "PresetBar.h"
#include "StereoModeToggle.h"
#include "core/CustomIcons.h"
#include "core/Design.h"
#include "services/Services.h"
#include "core/CustomIcons.h"
#include "widgets/IconButton.h"
#include "widgets/AccessibleGroup.h"

namespace t3k::ui {

class PluginHeader : public juce::Component, private ChainStore::Listener, private ToneSession::Listener {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::ignoredHandler(*this); }
  static constexpr int kHeight = design::kHeaderHeight;

  explicit PluginHeader(Services& services);
  ~PluginHeader() override;

  PresetBar& presetBar() { return presetBar_; }

  void setTunerShown(bool shown);
  void focusTunerButton() { if (tuner_.isShowing()) tuner_.grabKeyboardFocus(); }
  void focusLooperButton() { if (looper_.isShowing()) looper_.grabKeyboardFocus(); }
  void focusAccount() { if (account_.isShowing()) account_.grabKeyboardFocus(); }
  void setLooperShown(bool shown);
  void refreshMetronomeButton() { updateMetronomeButton(); }
  void refreshQuickSlots();
  bool quickSlotStored(int oneBasedSlot) const;

  std::function<void(bool show)> onToggleTuner;
  std::function<void(bool stereo)> onStereoToggle;
  std::function<void()> onUndo, onRedo, onCloseAllPluginWindows, onOpenSettings, onLogin, onLogout;
  std::function<void(int oneBasedSlot)> onRecallQuickSlot;
  std::function<void()> onOpenLooper;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class LogoLink;
  class QuickSlotBar;

  void chainChanged(const ChainState& state) override;
  void sessionChanged() override;
  void updateMetronomeButton();

  Services& services_;
  juce::String avatarUrl_;
  std::unique_ptr<LogoLink> logo_;
  std::unique_ptr<QuickSlotBar> quickSlots_;
  PresetBar presetBar_;
  StereoModeToggle stereo_;
  IconButton tuner_;
  IconButton metronome_{custom_icons::kMetronome, 32, 20};
  MetronomePopover metronomePanel_;
  IconButton looper_{custom_icons::kLooper, 32, 20};
  bool looperShown_ = false;
  IconButton closePluginWindows_{Icon::X, 32};
  IconButton undo_{Icon::Undo2, 32};
  IconButton redo_{Icon::Redo2, 32};
  AccountMenu account_;
  a11y::AccessibleGroup tools_{"Toolbar", true};
  bool tunerShown_ = false;
};

}  // namespace t3k::ui
