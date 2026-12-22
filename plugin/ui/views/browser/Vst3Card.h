#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include "widgets/Clickable.h"
#include "core/Icons.h"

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
  void mouseUp(const juce::MouseEvent& e) override;

private:
  PluginData plugin_;
  bool loading_ = false;
  bool disabled_ = false;
  float contentHeight_ = 0;
  juce::Rectangle<int> starBounds_;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Vst3Card)
};

}  // namespace t3k::ui
