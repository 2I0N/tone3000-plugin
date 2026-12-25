#include "PluginHeader.h"

#include <algorithm>

#include "core/Brand.h"
#include "core/CustomIcons.h"
#include "core/Design.h"
#include "core/Help.h"
#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Accessible.h"
#include "widgets/Clickable.h"
#include "widgets/ContextMenu.h"

namespace t3k::ui {

namespace {
constexpr int kPadX = 24;
constexpr int kGroupGap = 16;  // compact toolbar spacing leaves room for quick slots
constexpr int kPairGap = 16;   // tight pairs (undo/redo)
constexpr int kLogoWidth = 160;
constexpr int kLogoHeight = 24;  // 160 * 32 / 210, rounded like the browser
}  // namespace

// The wordmark links to tone3000.com.
class PluginHeader::LogoLink : public Clickable {
public:
  LogoLink() : Clickable({}) {
    setTitle("TONE3000");  // tone3000.com, to a screen reader
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    onClick = [] { juce::URL("https://www.tone3000.com").launchInDefaultBrowser(); };
  }
  void paintButton(juce::Graphics& g, bool, bool) override {
    Brand::drawLogo(g, getLocalBounds().toFloat());
  }
};


class PluginHeader::QuickSlotBar : public juce::Component {
public:
  static constexpr int kNumSlots = 4;
  static constexpr int kButtonWidth = 20;
  static constexpr int kButtonHeight = 28;
  static constexpr int kGap = 3;
  static constexpr int kWidth = kButtonWidth * kNumSlots + kGap * (kNumSlots - 1);

  class Button : public Clickable, public a11y::ContextMenuTarget {
  public:
    Button(QuickSlotBar& owner, int slot) : Clickable({}), owner_(owner), slot_(slot) {
      setSize(kButtonWidth, kButtonHeight);
      setMouseCursor(juce::MouseCursor::PointingHandCursor);
      setTitle("Quick slot " + juce::String(slot_));
      setHelpText(help::text(help::Key::quickSlotRecall));
      onClick = [this] {
        if (!stored_) {
          help::announce("Quick slot " + juce::String(slot_) +
                         " is empty. Right-click to store the current rig.");
          return;
        }
        owner_.recall(slot_);
      };
    }

    void setSlotState(bool stored, bool active, juce::String name) {
      stored_ = stored;
      active_ = active;
      name_ = std::move(name);
      setDescription(stored_ ? "Stored tone: " + name_
                             : juce::String("Empty. Right-click to store the current rig."));
      repaint();
    }

    bool isStored() const { return stored_; }
    bool menuOpen() const { return contextMenu_ != nullptr && contextMenu_->isOpen(); }

    void mouseDown(const juce::MouseEvent& event) override {
      if (event.mods.isPopupMenu()) {
        openContextMenu(event.getPosition());
        return;
      }
      Clickable::mouseDown(event);
    }

    void keyboardContextMenu() override {
      openContextMenu(getLocalBounds().getCentre());
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
      const auto bounds = getLocalBounds().toFloat();
      const auto fill = active_ ? theme::kHighlight : theme::kPanelBg;
      paint::fill(g, bounds, 4.0f,
                  (highlighted || down) ? fill.brighter(0.08f) : fill);
      paint::border(g, bounds, 4.0f, active_ ? theme::kHighlight : theme::kBorder);
      paint::text(g, juce::String(slot_), getLocalBounds(), Fonts::sans(12, true),
                  stored_ ? theme::kWhite : theme::kGray, juce::Justification::centred);
    }

  private:
    void openContextMenu(juce::Point<int> point) {
      if (menuOpen()) {
        contextMenu_->close();
        return;
      }

      std::vector<ContextMenu::Item> items;
      items.push_back({
          stored_ ? "Replace with current rig" : "Store current rig",
          std::nullopt,
          help::Key::quickSlotStore,
          [this] { owner_.store(slot_); }
      });
      if (stored_) {
        items.push_back({
            "Clear slot",
            std::nullopt,
            help::Key::quickSlotClear,
            [this] { owner_.clear(slot_); }
        });
      }

      contextMenu_ = std::make_unique<ContextMenu>(std::move(items));
      contextMenu_->openAtPoint(*this, point);
    }

    QuickSlotBar& owner_;
    const int slot_;
    bool stored_ = false;
    bool active_ = false;
    juce::String name_;
    std::unique_ptr<ContextMenu> contextMenu_;
  };

  QuickSlotBar(PluginHeader& header, Services& services)
      : header_(header), services_(services) {
    a11y::makeGroup(*this, "Quick tone slots");
    for (int slot = 1; slot <= kNumSlots; ++slot) {
      auto button = std::make_unique<Button>(*this, slot);
      button->setExplicitFocusOrder(slot);
      addAndMakeVisible(*button);
      buttons_.push_back(std::move(button));
    }
    setSize(kWidth, kButtonHeight);
    refresh();
  }

  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    return a11y::groupHandler(*this);
  }

  void refresh() {
    const auto state = services_.backend.getQuickSlotState();
    const int active = static_cast<int>(state.getProperty("active", 0));
    const juce::var slotsValue = state.getProperty("slots", juce::var());
    const auto* slots = slotsValue.getArray();

    for (int slot = 1; slot <= kNumSlots; ++slot) {
      bool stored = false;
      juce::String name = "Quick Slot " + juce::String(slot);
      if (slots != nullptr) {
        for (const auto& item : *slots) {
          if (static_cast<int>(item.getProperty("slot", 0)) != slot)
            continue;
          stored = static_cast<bool>(item.getProperty("stored", false));
          name = item.getProperty("name", name).toString();
          break;
        }
      }
      buttons_[static_cast<size_t>(slot - 1)]->setSlotState(stored, active == slot, name);
    }
  }

  bool isStored(int slot) const {
    return slot >= 1 && slot <= static_cast<int>(buttons_.size()) &&
           buttons_[static_cast<size_t>(slot - 1)]->isStored();
  }

  bool hasOpenMenu() const {
    for (const auto& button : buttons_)
      if (button->menuOpen()) return true;
    return false;
  }

  void resized() override {
    int x = 0;
    for (auto& button : buttons_) {
      button->setBounds(x, 0, kButtonWidth, kButtonHeight);
      x += kButtonWidth + kGap;
    }
  }

private:
  void recall(int slot) {
    if (header_.onRecallQuickSlot)
      header_.onRecallQuickSlot(slot);
  }

  void store(int slot) {
    if (!services_.backend.storeQuickSlot(slot)) {
      help::announce("Could not store quick slot " + juce::String(slot) + ".");
      return;
    }
    services_.chain.refresh();
    refresh();
    help::announce("Stored the current rig in quick slot " + juce::String(slot) + ".");
  }

  void clear(int slot) {
    if (!services_.backend.clearQuickSlot(slot)) {
      help::announce("Could not clear quick slot " + juce::String(slot) + ".");
      return;
    }
    services_.chain.refresh();
    refresh();
    help::announce("Cleared quick slot " + juce::String(slot) + ".");
  }

  PluginHeader& header_;
  Services& services_;
  std::vector<std::unique_ptr<Button>> buttons_;
};

PluginHeader::PluginHeader(Services& services)
    : services_(services),
      logo_(std::make_unique<LogoLink>()),
      presetBar_(services),
      tuner_(custom_icons::kTuningFork, 28, 18),
      metronomePanel_(services.backend),
      looperPanel_(services.backend) {
  addAndMakeVisible(*logo_);
  quickSlots_ = std::make_unique<QuickSlotBar>(*this, services_);
  addAndMakeVisible(*quickSlots_);
  addAndMakeVisible(presetBar_);

  stereo_.onToggle = [this](bool stereo) {
    if (onStereoToggle) onStereoToggle(stereo);
  };
  tools_.addAndMakeVisible(stereo_);

  tuner_.setHelpText(help::text(help::Key::tuner));
  tuner_.setFillWhenActive(true);
  tuner_.onClick = [this] {
    if (onToggleTuner) onToggleTuner(!tunerShown_);
  };
  tools_.addAndMakeVisible(tuner_);

  metronome_.setTitle("Metronome");
  metronome_.setHelpText("Open tempo, time signature and click controls.");
  metronome_.setFillWhenActive(true);
  metronome_.onClick = [this] {
    if (metronomePanel_.isOpen()) {
      metronomePanel_.close();
  looperPanel_.close();
    } else {
      metronomePanel_.refresh();
      metronomePanel_.open(metronome_, Popover::Align::right, 8);
    }
    updateMetronomeButton();
  };
  metronomePanel_.onDismiss = [this] { updateMetronomeButton(); };
  metronomePanel_.onRunningChanged = [this](bool) { updateMetronomeButton(); };
  tools_.addAndMakeVisible(metronome_);

  looper_.setTitle("Looper");
  looper_.setHelpText("Open loop recording, playback and overdub controls.");
  looper_.setFillWhenActive(true);
  looper_.onClick = [this] {
    if (looperPanel_.isOpen()) {
      looperPanel_.close();
    } else {
      looperPanel_.refresh();
      looperPanel_.open(looper_, Popover::Align::right, 8);
    }
    looper_.setActive(looperPanel_.isOpen());
  };
  looperPanel_.onDismiss = [this] { looper_.setActive(false); };
  looperPanel_.onStateChanged = [this] { looper_.setActive(looperPanel_.isOpen()); };
  tools_.addAndMakeVisible(looper_);

  closePluginWindows_.setName("Close all plug-in windows");
  closePluginWindows_.setHelpText("Close all plug-in windows");
  closePluginWindows_.onClick = [this] {
    if (onCloseAllPluginWindows) onCloseAllPluginWindows();
  };
  tools_.addAndMakeVisible(closePluginWindows_);

  undo_.setHelpText(help::text(help::Key::undo));
  undo_.onClick = [this] {
    if (onUndo) onUndo();
  };
  redo_.setHelpText(help::text(help::Key::redo));
  redo_.onClick = [this] {
    if (onRedo) onRedo();
  };
  tools_.addAndMakeVisible(undo_);
  tools_.addAndMakeVisible(redo_);

  account_.onOpenSettings = [this] {
    if (onOpenSettings) onOpenSettings();
  };
  account_.onLogin = [this] {
    if (onLogin) onLogin();
  };
  account_.onLogout = [this] {
    if (onLogout) onLogout();
  };
  tools_.addAndMakeVisible(account_);
  addAndMakeVisible(tools_);

  // Left to right, as the bar reads (JUCE would sort by top edge first).
  logo_->setExplicitFocusOrder(1);
  quickSlots_->setExplicitFocusOrder(2);
  presetBar_.setExplicitFocusOrder(3);
  tools_.setExplicitFocusOrder(4);
  int order = 1;
  for (juce::Component* c : std::initializer_list<juce::Component*>{&stereo_, &closePluginWindows_, &tuner_, &metronome_, &looper_, &undo_, &redo_, &account_})
    c->setExplicitFocusOrder(order++);

  services_.chain.addListener(this);
  services_.session.addListener(this);
  sessionChanged();
  chainChanged(services_.chain.state());
  setTunerShown(false);
  updateMetronomeButton();
  setSize(design::kWidth, kHeight);
}

PluginHeader::~PluginHeader() {
  metronomePanel_.close();
  looperPanel_.close();
  services_.session.removeListener(this);
  services_.chain.removeListener(this);
}

void PluginHeader::sessionChanged() {
  const auto& session = services_.session;
  account_.setAuthenticated(session.authenticated());
  const auto user = session.user();
  account_.setDisplayName(user ? user->name() : juce::String());
  const auto url = user ? user->avatarUrl : juce::String();
  if (url == avatarUrl_ && (url.isNotEmpty() || !session.authenticated())) return;
  avatarUrl_ = url;
  account_.setAvatar(services_.images, url);
}

void PluginHeader::setTunerShown(bool shown) {
  tunerShown_ = shown;
  tuner_.setActive(true);
  tuner_.setFillWhenActive(shown);
}

void PluginHeader::updateMetronomeButton() {
  const bool active = metronomePanel_.isOpen() || services_.backend.isMetronomeRunning();
  metronome_.setActive(active);
  metronome_.setFillWhenActive(active);
}

void PluginHeader::chainChanged(const ChainState& state) {
  closePluginWindows_.setVisible(state.standalone);
  undo_.setEnabled(state.canUndo);
  redo_.setEnabled(state.canRedo);
  stereo_.setStereoEnabled(state.stereoEnabled);
  refreshQuickSlots();
}

void PluginHeader::refreshQuickSlots() {
  if (quickSlots_ != nullptr) quickSlots_->refresh();
}

bool PluginHeader::quickSlotStored(int oneBasedSlot) const {
  return quickSlots_ != nullptr && quickSlots_->isStored(oneBasedSlot);
}

void PluginHeader::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  paint::hairlineH(g, 0, static_cast<float>(getWidth()), static_cast<float>(getHeight() - 1),
                   theme::kBorder);
}

void PluginHeader::resized() {
  // The 1px bottom border is inside the 64px box; items centre in the 63px
  // content row like the flex container did.
  auto area = getLocalBounds().withTrimmedBottom(1).reduced(kPadX, 0);
  const int cy = (area.getHeight() + 1) / 2;
  auto place = [&](juce::Component& c, int right) {
    c.setBounds(right - c.getWidth(), cy - c.getHeight() / 2, c.getWidth(), c.getHeight());
    return c.getX();
  };

  logo_->setBounds(area.getX(), cy - kLogoHeight / 2, kLogoWidth, kLogoHeight);
  tools_.setBounds(getLocalBounds());

  // Right group, laid out from the right edge, with compact gaps to preserve
  // a clear logo and quick-slot area on the left.
  int x = place(account_, area.getRight()) - kGroupGap;
  x = place(redo_, x) - kPairGap;
  x = place(undo_, x) - kGroupGap;
  x = place(looper_, x) - kGroupGap;
  x = place(metronome_, x) - kGroupGap;
  x = place(tuner_, x) - kGroupGap;
  if (closePluginWindows_.isVisible())
    x = place(closePluginWindows_, x) - kGroupGap;
  x = place(stereo_, x) - kPairGap;
  x -= (kGroupGap - kPairGap);
  tools_.fitToChildren();
  place(presetBar_, x);

  const int minQuickSlotX = logo_->getRight() + 16;
  const int desiredQuickSlotX = presetBar_.getX() - 8 - QuickSlotBar::kWidth;
  quickSlots_->setBounds(std::max(minQuickSlotX, desiredQuickSlotX),
                         cy - QuickSlotBar::kButtonHeight / 2,
                         QuickSlotBar::kWidth, QuickSlotBar::kButtonHeight);
}

}  // namespace t3k::ui
