#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

#include "core/Icons.h"
#include "core/TextFlow.h"
#include "widgets/Accessible.h"
#include "widgets/Clickable.h"
#include "widgets/ContextMenu.h"
#include "widgets/FormatBadge.h"
#include "widgets/ToneImage.h"

namespace t3k::ui {

class Vst3Card : public Clickable, public a11y::ContextMenuTarget {
public:
  struct PluginData {
    juce::String identifier;
    juce::String name;
    juce::String manufacturer;
    juce::String category;
    juce::String version;
    juce::String filePath;
    bool isFavorite{false};
    bool hasThumbnail{false};
    juce::Image thumbnail;
  };

  static constexpr int kPad = 12;
  static constexpr int kImage = 112;
  static constexpr float kCorner = 12;

  Vst3Card(ImageLoader& images, const PluginData& plugin);
  ~Vst3Card() override;

  const PluginData& plugin() const { return plugin_; }

  std::function<void()> onClickAction;
  std::function<void(bool favorite)> onFavoriteToggle;
  std::function<void()> onDeleteThumbnail;

  float contentHeightFor(int width);
  void setContentHeight(float height);
  void setLoading(bool loading);
  void setDisabled(bool disabled);

  void paintButton(juce::Graphics& g, bool highlighted, bool down) override;
  void paintOverChildren(juce::Graphics& g) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent& e) override;
  void mouseUp(const juce::MouseEvent& e) override;
  void keyboardContextMenu() override;

private:
  // Keep these in lockstep with ToneCard: VST3 cards use the same two-column
  // grid, artwork size, category row, title flow and creator/vendor row.
  static constexpr int kGapX = 16;
  static constexpr float kImageCorner = 8.0f;
  static constexpr int kRowGap = 8;
  static constexpr float kTitlePx = 14.0f;
  static constexpr float kTitleLine = kTitlePx * 1.3f;
  static constexpr int kTitleLines = 2;
  static constexpr float kBodyPx = 13.0f;
  static constexpr int kBadgeGap = 10;
  static constexpr int kAvatar = 22;
  static constexpr int kCreatorGap = 8;

  static float columnWidthFor(int width) {
    return static_cast<float>(width - 2 * kPad - kImage - kGapX);
  }

  void measure(int width);
  juce::String categoryLabel() const;
  juce::String manufacturerInitials() const;

  PluginData plugin_;
  ToneImage image_;
  FormatBadge badge_;
  bool loading_ = false;
  bool disabled_ = false;
  bool starPressed_ = false;
  int builtWidth_ = -1;
  float columnHeight_ = 0;
  float contentHeight_ = 0;
  std::unique_ptr<TextFlow> title_;
  juce::Rectangle<float> categoryRow_, titleBox_, manufacturerRow_;
  juce::Rectangle<int> starBounds_;
  std::unique_ptr<ContextMenu> menu_;

  void openMenu(juce::Point<int> point);

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Vst3Card)
};

}  // namespace t3k::ui
