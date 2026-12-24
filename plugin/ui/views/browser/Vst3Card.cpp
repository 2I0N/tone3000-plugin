#include "Vst3Card.h"

#include <algorithm>

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

Vst3Card::Vst3Card(const PluginData& plugin)
    : Clickable(plugin.name), plugin_(plugin) {
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  setDescription(plugin_.manufacturer.isNotEmpty()
                     ? "VST3 effect by " + plugin_.manufacturer
                     : "VST3 effect");
  onClick = [this] {
    if (!disabled_ && !loading_ && onClickAction) onClickAction();
  };
}

Vst3Card::~Vst3Card() = default;

juce::String Vst3Card::categoryLabel() const {
  const auto leaf = plugin_.category.fromLastOccurrenceOf("|", false, false).trim();
  return leaf.isNotEmpty() ? leaf : "Audio effect";
}

juce::String Vst3Card::manufacturerInitials() const {
  const auto source = plugin_.manufacturer.trim().isNotEmpty()
                          ? plugin_.manufacturer.trim()
                          : plugin_.name.trim();
  return source.isNotEmpty() ? source.substring(0, 2).toUpperCase() : "FX";
}

float Vst3Card::contentHeightFor(int width) {
  measure(width);
  return 2.0f * kPad + std::max(static_cast<float>(kImage), columnHeight_);
}

void Vst3Card::measure(int width) {
  if (width == builtWidth_) return;
  builtWidth_ = width;

  const float columnWidth = columnWidthFor(width);
  title_ = std::make_unique<TextFlow>(Fonts::sans(kTitlePx, true), kTitleLine,
                                      plugin_.name, columnWidth);
  const float titleHeight = title_->clampedHeight(kTitleLines);
  const float categoryHeight = static_cast<float>(Fonts::normalLineHeight(kMetaPx));
  columnHeight_ = categoryHeight + kRowGap + titleHeight + kRowGap + kAvatar;
}

void Vst3Card::setContentHeight(float height) {
  contentHeight_ = height;
  resized();
}

void Vst3Card::setLoading(bool loading) {
  if (loading_ == loading) return;
  loading_ = loading;
  repaint();
}

void Vst3Card::setDisabled(bool disabled) {
  if (disabled_ == disabled) return;
  disabled_ = disabled;
  setEnabled(!disabled_);
  setMouseCursor(disabled_ ? juce::MouseCursor::NormalCursor
                           : juce::MouseCursor::PointingHandCursor);
  setAlpha(disabled_ && !loading_ ? theme::kDisabledOpacity : 1.0f);
  repaint();
}

void Vst3Card::resized() {
  measure(getWidth());

  const float x = static_cast<float>(kPad + kImage + kGapX);
  const float columnWidth = columnWidthFor(getWidth());
  const float rowHeight = (contentHeight_ > 0.0f
                               ? contentHeight_
                               : static_cast<float>(getHeight())) -
                          2.0f * kPad;

  imageBox_ = {static_cast<float>(kPad),
               static_cast<float>(kPad) + juce::roundToInt((rowHeight - kImage) / 2.0f),
               static_cast<float>(kImage), static_cast<float>(kImage)};
  starBounds_ = juce::Rectangle<int>(juce::roundToInt(imageBox_.getRight()) - 28,
                                     juce::roundToInt(imageBox_.getY()) + 4, 24, 24);

  float y = static_cast<float>(kPad) + (rowHeight - columnHeight_) / 2.0f;
  const float categoryHeight = static_cast<float>(Fonts::normalLineHeight(kMetaPx));
  const float titleHeight = title_->clampedHeight(kTitleLines);

  categoryRow_ = {x, y, columnWidth, categoryHeight};
  y += categoryHeight + kRowGap;
  titleBox_ = {x, y, columnWidth, titleHeight};
  y += titleHeight + kRowGap;
  manufacturerRow_ = {x, y, columnWidth, static_cast<float>(kAvatar)};
}

void Vst3Card::paintButton(juce::Graphics& g, bool highlighted, bool down) {
  const auto bounds = getLocalBounds().toFloat();
  paint::fill(g, bounds, kCorner, theme::kSurface);
  paint::border(g, bounds, kCorner,
                highlighted ? theme::kWhite.withAlpha(0.3f) : theme::kBorder,
                1.0f);

  // The artwork area matches the regular tone cards. Cached plugin artwork
  // is preferred; a restrained monogram is the deterministic fallback.
  paint::fill(g, imageBox_, 8.0f, theme::kSurfaceRaised);
  if (plugin_.hasThumbnail && plugin_.thumbnail.isValid()) {
    g.drawImageWithin(plugin_.thumbnail,
                      juce::roundToInt(imageBox_.getX()),
                      juce::roundToInt(imageBox_.getY()),
                      juce::roundToInt(imageBox_.getWidth()),
                      juce::roundToInt(imageBox_.getHeight()),
                      juce::RectanglePlacement::centred);
  } else {
    g.setColour(theme::kWhite);
    g.setFont(Fonts::mono(26.0f, true));
    g.drawText(manufacturerInitials(), imageBox_.toNearestInt(),
               juce::Justification::centred, true);
  }

  // The favorite control stays in the same corner of the artwork as before.
  const auto star = starBounds_.toFloat();
  g.setColour(theme::kBlack.withAlpha(0.58f));
  g.fillEllipse(star);
  Icons::draw(g, Icon::Bookmark, star.reduced(5.0f),
              plugin_.isFavorite ? juce::Colours::gold : theme::kWhite);

  const auto bodyFont = Fonts::sans(kBodyPx);
  const float bodyLine = static_cast<float>(Fonts::normalLineHeight(bodyFont));

  // Category at the top, like the gear label on a regular capture card.
  paint::cssLine(g, categoryLabel(), categoryRow_.getX(), categoryRow_.getY(),
                 categoryRow_.getHeight(), categoryRow_.getWidth(), bodyFont,
                 theme::kMuted);
  const auto format = Fonts::mono(kMetaPx, true);
  const auto formatWidth = Fonts::width(format, "VST3");
  paint::cssLine(g, "VST3", categoryRow_.getRight() - formatWidth,
                 categoryRow_.getY(), categoryRow_.getHeight(), formatWidth + 1,
                 format, theme::kGray);

  if (title_)
    title_->draw(g, titleBox_.getTopLeft(), theme::kWhite, kTitleLines, true);

  // Manufacturer row: a small monogram in place of a creator portrait. The
  // version is metadata, not a fabricated download/time counter.
  const auto avatar = juce::Rectangle<float>(
      manufacturerRow_.getX(), manufacturerRow_.getY(), kAvatar, kAvatar);
  g.setColour(theme::kSurfaceRaised);
  g.fillEllipse(avatar);
  g.setColour(theme::kGray);
  g.setFont(Fonts::mono(9.0f, true));
  g.drawText(manufacturerInitials(), avatar.toNearestInt(),
             juce::Justification::centred, true);

  const float textX = avatar.getRight() + kAvatarGap;
  const auto versionText = plugin_.version.isNotEmpty()
                               ? "v" + plugin_.version
                               : juce::String();
  const float versionWidth = versionText.isNotEmpty()
                                 ? Fonts::width(bodyFont, versionText)
                                 : 0.0f;
  const float versionGap = versionText.isNotEmpty() ? 8.0f : 0.0f;
  const float manufacturerWidth = std::max(
      0.0f, manufacturerRow_.getRight() - textX - versionWidth - versionGap);
  paint::cssLine(g, plugin_.manufacturer.isNotEmpty() ? plugin_.manufacturer : "Unknown manufacturer",
                 textX, manufacturerRow_.getY() + (manufacturerRow_.getHeight() - bodyLine) / 2.0f,
                 bodyLine, manufacturerWidth, bodyFont, theme::kMuted);
  if (versionText.isNotEmpty()) {
    paint::cssLine(g, versionText,
                   manufacturerRow_.getRight() - versionWidth,
                   manufacturerRow_.getY() + (manufacturerRow_.getHeight() - bodyLine) / 2.0f,
                   bodyLine, versionWidth + 1.0f, bodyFont, theme::kGray);
  }

  if (loading_) {
    g.setColour(theme::kBlack.withAlpha(0.6f));
    g.fillRoundedRectangle(bounds, kCorner);
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(14.0f, true));
    g.drawText("Loading...", bounds, juce::Justification::centred, true);
  } else if (down) {
    g.setColour(theme::kBlack.withAlpha(0.08f));
    g.fillRoundedRectangle(bounds, kCorner);
  }
}

void Vst3Card::mouseDown(const juce::MouseEvent& e) {
  starPressed_ = !e.mods.isPopupMenu() && starBounds_.contains(e.getPosition());
  if (!starPressed_ && !e.mods.isPopupMenu())
    Clickable::mouseDown(e);
}

void Vst3Card::mouseUp(const juce::MouseEvent& e) {
  if (starPressed_) {
    starPressed_ = false;
    if (starBounds_.contains(e.getPosition())) {
      plugin_.isFavorite = !plugin_.isFavorite;
      if (onFavoriteToggle) onFavoriteToggle(plugin_.isFavorite);
      repaint();
    }
    return;
  }
  if (e.mods.isPopupMenu()) {
    juce::PopupMenu menu;
    menu.addItem(1, "Clear Cached Thumbnail");
    menu.showMenuAsync(juce::PopupMenu::Options(),
                       [safe = juce::Component::SafePointer<Vst3Card>(this)](int result) {
      if (safe != nullptr && result == 1) {
        auto callback = safe->onDeleteThumbnail;
        if (callback) callback();
      }
    });
    return;
  }
  Clickable::mouseUp(e);
}

}  // namespace t3k::ui
