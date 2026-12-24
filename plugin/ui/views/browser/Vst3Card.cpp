#include "Vst3Card.h"

#include <algorithm>

#include "core/Fonts.h"
#include "core/Paint.h"
#include "core/Theme.h"

namespace t3k::ui {

namespace {
const juce::String kDotSeparator = juce::String::fromUTF8(" \xC2\xB7 ");
}

Vst3Card::Vst3Card(ImageLoader& images, const PluginData& plugin)
    : Clickable(plugin.name), plugin_(plugin), image_(images) {
  setMouseCursor(juce::MouseCursor::PointingHandCursor);
  setDescription(plugin_.manufacturer.isNotEmpty()
                     ? "VST3 effect by " + plugin_.manufacturer
                     : "VST3 effect");

  image_.setCornerRadius(kImageCorner);
  image_.setCachedImage(plugin_.thumbnail, "vst3");
  addAndMakeVisible(image_);

  // Use the same format chip as the catalog cards instead of drawing a
  // separate one-off VST3 label.
  badge_.setFormat("VST3", false);
  addAndMakeVisible(badge_);

  onClick = [this] {
    if (!disabled_ && !loading_ && onClickAction) onClickAction();
  };
}

Vst3Card::~Vst3Card() {
  if (menu_ != nullptr) menu_->close();
}

juce::String Vst3Card::categoryLabel() const {
  const auto leaf = plugin_.category.fromLastOccurrenceOf("|", false, false).trim();
  return leaf.isNotEmpty() ? leaf : "Audio Effect";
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
  const float categoryHeight = static_cast<float>(
      std::max(Fonts::normalLineHeight(kBodyPx), badge_.isVisible() ? badge_.getHeight() : 0));
  const float statsHeight = static_cast<float>(
      std::max(Fonts::normalLineHeight(kBodyPx), 14));
  // ToneCard reserves a final stats row; preserve its vertical rhythm
  // without inventing download or model-count values for plug-ins.
  columnHeight_ = categoryHeight + kRowGap + titleHeight + kRowGap + kAvatar +
                  kRowGap + statsHeight;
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

  const int imageY = kPad + juce::roundToInt((rowHeight - kImage) / 2.0f);
  image_.setBounds(kPad, imageY, kImage, kImage);
  starBounds_ = juce::Rectangle<int>(kPad + kImage - 28, imageY + 4, 24, 24);

  float y = static_cast<float>(kPad) + (rowHeight - columnHeight_) / 2.0f;
  const float categoryHeight = static_cast<float>(
      std::max(Fonts::normalLineHeight(kBodyPx), badge_.isVisible() ? badge_.getHeight() : 0));
  const float titleHeight = title_->clampedHeight(kTitleLines);

  categoryRow_ = {x, y, columnWidth, categoryHeight};
  y += categoryHeight + kRowGap;
  titleBox_ = {x, y, columnWidth, titleHeight};
  y += titleHeight + kRowGap;
  manufacturerRow_ = {x, y, columnWidth, static_cast<float>(kAvatar)};

  // Match ToneCard's category/badge packing: the category text yields first;
  // the format badge retains its natural width.
  const auto label = categoryLabel();
  const float labelWidth = label.isEmpty() ? 0.0f : Fonts::width(Fonts::sans(kBodyPx), label);
  const float labelMax = categoryRow_.getWidth() -
                         (badge_.isVisible() ? badge_.getWidth() + kBadgeGap : 0.0f);
  const float badgeX = categoryRow_.getX() +
                       (label.isEmpty() ? 0.0f : std::min(labelWidth, labelMax) + kBadgeGap);
  badge_.setTopLeftPosition(juce::roundToInt(badgeX),
                            juce::roundToInt(categoryRow_.getY() +
                                             (categoryRow_.getHeight() - badge_.getHeight()) / 2.0f));
}

void Vst3Card::paintButton(juce::Graphics& g, bool, bool) {
  // Same surface and corner treatment as ToneCard. Artwork is a ToneImage
  // child, so cached captures and fallback artwork use the same renderer too.
  paint::fill(g, getLocalBounds().toFloat(), kCorner, theme::kSurface);

  const auto bodyFont = Fonts::sans(kBodyPx);
  const float bodyLine = static_cast<float>(Fonts::normalLineHeight(bodyFont));

  paint::cssLine(g, categoryLabel(), categoryRow_.getX(),
                 categoryRow_.getY() + (categoryRow_.getHeight() - bodyLine) / 2.0f,
                 bodyLine, categoryRow_.getWidth() -
                               (badge_.isVisible() ? badge_.getWidth() + kBadgeGap : 0.0f),
                 bodyFont, theme::kMuted);

  if (title_)
    title_->draw(g, titleBox_.getTopLeft(), theme::kWhite, kTitleLines, true);

  // The manufacturer occupies the exact same 22px avatar row as a capture's
  // creator. A monogram is used because plugin vendors do not provide
  // TONE3000 creator-avatar URLs.
  const auto avatar = juce::Rectangle<float>(
      manufacturerRow_.getX(), manufacturerRow_.getY(), kAvatar, kAvatar);
  g.setColour(theme::kSurfaceRaised);
  g.fillEllipse(avatar);
  g.setColour(theme::kMuted);
  g.setFont(Fonts::mono(9.0f, true));
  g.drawText(manufacturerInitials(), avatar.toNearestInt(),
             juce::Justification::centred, true);

  const float lineTop = manufacturerRow_.getY() +
                        (manufacturerRow_.getHeight() - bodyLine) / 2.0f;
  float x = avatar.getRight() + kCreatorGap;
  const auto manufacturer = plugin_.manufacturer.isNotEmpty()
                                ? plugin_.manufacturer
                                : juce::String("Unknown manufacturer");
  const auto version = plugin_.version.isNotEmpty()
                           ? "v" + plugin_.version
                           : juce::String();
  const float versionWidth = version.isNotEmpty() ? Fonts::width(bodyFont, version) : 0.0f;
  const float separatorWidth = version.isNotEmpty() ? Fonts::width(bodyFont, kDotSeparator) : 0.0f;
  const float nameMax = std::max(0.0f, manufacturerRow_.getRight() - x -
                                            versionWidth - separatorWidth -
                                            (version.isNotEmpty() ? kCreatorGap : 0));
  x += paint::cssLine(g, manufacturer, x, lineTop, bodyLine, nameMax,
                      bodyFont, theme::kMuted);
  if (version.isNotEmpty()) {
    x += paint::cssLine(g, kDotSeparator, x, lineTop, bodyLine, separatorWidth + 1,
                        bodyFont, theme::kMuted);
    paint::cssLine(g, version, x, lineTop, bodyLine, versionWidth + 1,
                   bodyFont, theme::kGray);
  }

}

void Vst3Card::paintOverChildren(juce::Graphics& g) {
  // Paint these after ToneImage, so neither the favorite control nor the
  // insertion overlay is hidden underneath the artwork component.
  const auto star = starBounds_.toFloat();
  g.setColour(theme::kBlack.withAlpha(0.42f));
  g.fillEllipse(star);
  Icons::draw(g, Icon::Bookmark, star.reduced(5.0f),
              plugin_.isFavorite ? juce::Colours::gold : theme::kWhite.withAlpha(0.8f));

  if (loading_) {
    g.setColour(theme::kBlack.withAlpha(0.6f));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), kCorner);
    g.setColour(theme::kWhite);
    g.setFont(Fonts::sans(14.0f, true));
    g.drawText("Loading...", getLocalBounds(), juce::Justification::centred, true);
  }
}

void Vst3Card::openMenu(juce::Point<int> point) {
  if (menu_ != nullptr && menu_->isOpen()) return;
  if (auto* old = menu_.release()) {
    old->close();
    juce::MessageManager::callAsync([old] { delete old; });
  }

  const juce::Component::SafePointer<Vst3Card> safeThis(this);
  menu_ = std::make_unique<ContextMenu>(std::vector<ContextMenu::Item>{
      {"Clear Cached Thumbnail", Icon::Trash2, help::Key{}, [safeThis] {
         if (safeThis != nullptr && safeThis->onDeleteThumbnail)
           safeThis->onDeleteThumbnail();
       }, !plugin_.hasThumbnail},
  });
  menu_->setTitle(plugin_.name + " menu");
  menu_->openAtPoint(*this, point);
}

void Vst3Card::keyboardContextMenu() {
  openMenu(getLocalBounds().getCentre());
}

void Vst3Card::mouseDown(const juce::MouseEvent& e) {
  if (e.mods.isPopupMenu() && !e.source.isTouch()) {
    openMenu(e.getPosition());
    return;
  }
  starPressed_ = starBounds_.contains(e.getPosition());
  if (!starPressed_)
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
  if (e.mods.isPopupMenu() && !e.source.isTouch()) return;
  Clickable::mouseUp(e);
}

}  // namespace t3k::ui
