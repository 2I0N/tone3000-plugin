#include "Vst3Card.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "core/Fonts.h"

namespace t3k::ui {

Vst3Card::Vst3Card(const PluginData& plugin) : plugin_(plugin) {
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  onClick = [this] {
    if (!disabled_ && !loading_ && onClickAction) onClickAction();
  };
}

Vst3Card::~Vst3Card() = default;

float Vst3Card::contentHeightFor(int) {
  return static_cast<float>(kImage + 2 * kPad);
}

void Vst3Card::setContentHeight(float height) {
  contentHeight_ = height;
  repaint();
}

void Vst3Card::setLoading(bool loading) {
  if (loading_ == loading) return;
  loading_ = loading;
  repaint();
}

void Vst3Card::setDisabled(bool disabled) {
  if (disabled_ == disabled) return;
  disabled_ = disabled;
  repaint();
}

void Vst3Card::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto b = getLocalBounds().toFloat();
  paint::fill(g, b, kCorner, theme::kSurfaceRaised);
  paint::border(g, b, kCorner, highlighted ? theme::kWhite.withAlpha(0.3f) : theme::kBorder, 1.0f);

  const auto imageBox = juce::Rectangle<float>(kPad, kPad, kImage, kImage);
  if (plugin_.hasThumbnail && !plugin_.thumbnail.isNull()) {
    g.drawImage(plugin_.thumbnail, imageBox, juce::RectanglePlacement::stretchToFit);
  } else {
    g.setColour(juce::Colour(0xff232327));
    g.fillRoundedRectangle(imageBox, 8.0f);

    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(18.0f, true));
    juce::String initials = plugin_.manufacturer.isNotEmpty() ? plugin_.manufacturer.substring(0, 2).toUpperCase() : "FX";
    if (initials.length() == 0 && plugin_.name.length() >= 2) initials = plugin_.name.substring(0, 2).toUpperCase();
    g.drawText(initials, imageBox, juce::Justification::centred, true);
  }

  const juce::Rectangle<float> starRect(imageBox.getRight() - 28, imageBox.getY() + 4, 24, 24);
  Icons::draw(g, Icon::Bookmark, starRect, plugin_.isFavorite ? juce::Colours::gold : theme::kGray);

  const float textX = imageBox.getRight() + 16;
  const float textW = b.getWidth() - textX - kPad;
  juce::Rectangle<float> textBox(textX, kPad + 4, textW, kImage - 8);

  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(14.0f, true));
  g.drawText(plugin_.name, textBox.removeFromTop(22), juce::Justification::left, true);

  textBox.removeFromTop(4);
  g.setColour(theme::kGray);
  g.setFont(Fonts::sans(12.0f));
  g.drawText(plugin_.manufacturer, textBox.removeFromTop(18), juce::Justification::left, true);

  if (plugin_.category.isNotEmpty()) {
    g.drawText(plugin_.category, textBox.removeFromTop(18), juce::Justification::left, true);
  }

  if (loading_) {
    g.setColour(theme::kBlack.withAlpha(0.6f));
    g.fillRoundedRectangle(b, kCorner);
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(14.0f, true));
    g.drawText("Loading...", b, juce::Justification::centred, true);
  }
}

void Vst3Card::resized() {
  const auto imageBox = juce::Rectangle<int>(kPad, kPad, kImage, kImage);
  starBounds_ = {imageBox.getRight() - 28, imageBox.getY() + 4, 24, 24};
}

void Vst3Card::mouseUp(const juce::MouseEvent& e) {
  if (starBounds_.contains(e.getPosition())) {
    if (e.mods.isPopupMenu())
      return;
    plugin_.isFavorite = !plugin_.isFavorite;
    if (onFavoriteToggle) onFavoriteToggle(plugin_.isFavorite);
    repaint();
    return;
  }
  if (e.mods.isPopupMenu()) {
    juce::PopupMenu menu;
    menu.addItem(1, "Clear Cached Thumbnail");
    menu.showMenuAsync(juce::PopupMenu::Options(), [safe = juce::Component::SafePointer<Vst3Card>(this)](int result) {
      if (safe != nullptr && result == 1) {
        auto callback = safe->onDeleteThumbnail;
        if (callback)
          callback();
      }
    });
    return;
  }
  Clickable::mouseUp(e);
}

}  // namespace t3k::ui
