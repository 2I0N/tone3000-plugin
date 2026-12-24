#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

#include "core/Icons.h"
#include "core/TextFlow.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

class Vst3Card : public Clickable {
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

  explicit Vst3Card(const PluginData& plugin);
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
  void resized() override;
  void mouseDown(const juce::MouseEvent& e) override;
  void mouseUp(const juce::MouseEvent& e) override;

private:
  static constexpr int kGapX = 16;
  static constexpr int kAvatar = 22;
  static constexpr int kAvatarGap = 8;
  static constexpr int kRowGap = 8;
  static constexpr int kTitleLines = 2;
  static constexpr float kMetaPx = 12;
  static constexpr float kTitlePx = 14;
  static constexpr float kTitleLine = kTitlePx * 1.3f;
  static constexpr float kBodyPx = 13;

  static float columnWidthFor(int width) {
    return static_cast<float>(width - 2 * kPad - kImage - kGapX);
  }

  void measure(int width);
  juce::String categoryLabel() const;
  juce::String manufacturerInitials() const;

  PluginData plugin_;
  bool loading_ = false;
  bool disabled_ = false;
  bool starPressed_ = false;
  int builtWidth_ = -1;
  float columnHeight_ = 0;
  float contentHeight_ = 0;
  std::unique_ptr<TextFlow> title_;
  juce::Rectangle<float> imageBox_;
  juce::Rectangle<float> categoryRow_;
  juce::Rectangle<float> titleBox_;
  juce::Rectangle<float> manufacturerRow_;
  juce::Rectangle<int> starBounds_;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Vst3Card)
};

}  // namespace t3k::ui
