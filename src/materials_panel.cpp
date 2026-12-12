#include <cstring>
#include "materials_panel.hpp"

#include "blockmap.hpp"
#include "hologram.hpp"
#include "icons.hpp"
#include "itemmap.hpp"
#include "skin.hpp"

#include <pl/ModMenu.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>
#include <cmath>

namespace bestructural {

namespace mm = pl::modmenu;

namespace {

// Android MotionEvent actions.
constexpr int kDown = 0, kUp = 1, kMove = 2, kCancel = 3, kPointerDown = 5, kPointerUp = 6;

// "stripped_spruce_wood" -> "Stripped Spruce Wood", close to the game's own item names.
std::string displayName(std::string_view id) {
  std::string s(id.substr(id.rfind(':') + 1));
  bool start = true;
  for (char &c : s) {
    if (c == '_') c = ' ';
    else if (start) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    start = c == ' ';
  }
  return s;
}

}  // namespace

void MaterialsPanel::init(std::string moduleId, std::string modId,
                          std::function<void(std::string_view, std::string_view)> control) {
  moduleId_ = std::move(moduleId);
  modId_ = std::move(modId);
  control_ = std::move(control);
  pl::input::registerTouchCallback([this](const pl::input::TouchEvent &e) { return onTouch(e); });
  pl::input::registerTextInputCallback([this](const pl::input::TextInputEvent &e) { return onText(e); });
  pl::input::registerKeyCallback([this](const pl::input::KeyEvent &e) { return onKey(e); });
  std::thread([this] {  // reads the game's font and textures; the panel keeps its flat look until they are in
    // The mod starts before the game's apk is mapped into the process, so keep looking for a minute.
    for (int tries = 0; tries < 30 && !skin::available(); ++tries) {
      if (tries) std::this_thread::sleep_for(std::chrono::seconds(2));
      skin::load();
    }
    std::lock_guard lock(mu_);
    redrawLocked();
  }).detach();
}

void MaterialsPanel::searchLocked() {
  results_.clear();
  std::string needle;
  for (unsigned char c : search_) needle += c == ' ' ? '_' : static_cast<char>(std::tolower(c));
  if (needle.empty()) return;
  for (const auto &b : BlockMap::bedrockBlocks()) {
    std::string name = b.name.substr(b.name.rfind(':') + 1);
    if (name.find(needle) == std::string::npos || name == "air" || name == "structure_void" || name == subFor_) continue;
    results_.push_back(std::move(name));
  }
  // Names starting with the search come first: "stone" before "cobblestone".
  std::stable_partition(results_.begin(), results_.end(), [&](const std::string &n) { return n.rfind(needle, 0) == 0; });
}

void MaterialsPanel::closeSubLocked() {
  if (typing_) pl::input::hideKeyboard();
  typing_ = false;
  subFor_.clear();
  search_.clear();
  results_.clear();
  scroll_ = 0;
}

bool MaterialsPanel::onText(const pl::input::TextInputEvent &e) {
  std::lock_guard lock(mu_);
  if (!typing_) return false;
  search_ += e.text;
  searchLocked();
  scroll_ = 0;
  redrawLocked();
  return true;
}

// Android key codes: DEL (backspace) 67, ENTER 66, BACK 4. A hardware keyboard (scrcpy) types through here too.
bool MaterialsPanel::onKey(const pl::input::KeyEvent &e) {
  std::lock_guard lock(mu_);
  if (!typing_) return false;
  if (!e.isKeyDown) return true;
  if (e.keyCode == 67) {
    while (!search_.empty() && (static_cast<unsigned char>(search_.back()) & 0xC0) == 0x80) search_.pop_back();
    if (!search_.empty()) search_.pop_back();
  } else if (e.keyCode == 66 || e.keyCode == 4) {
    typing_ = false;
    pl::input::hideKeyboard();
  } else if (e.unicodeChar >= 32 && e.unicodeChar < 127) {
    search_ += static_cast<char>(e.unicodeChar);
  } else {
    return true;
  }
  searchLocked();
  scroll_ = 0;
  redrawLocked();
  return true;
}

void MaterialsPanel::shutdown() {
  std::lock_guard lock(mu_);
  visible_ = false;
  redrawLocked();
}

void MaterialsPanel::setContent(std::string title, std::vector<Material> materials) {
  std::lock_guard lock(mu_);
  title_ = std::move(title);
  materials_ = std::move(materials);
  done_.clear();
  closeSubLocked();
  redrawLocked();
}

void MaterialsPanel::setVisible(bool visible) {
  std::lock_guard lock(mu_);
  visible_ = visible;
  redrawLocked();
}

void MaterialsPanel::toast(std::string text) {
  uint64_t id;
  {
    std::lock_guard lock(mu_);
    if (text == toast_) return;  // repeated taps keep the current message
    toast_ = std::move(text);
    id = ++toastId_;
    redrawLocked();
  }
  std::thread([this, id] {
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    std::lock_guard lock(mu_);
    if (toastId_ != id) return;
    toast_.clear();
    redrawLocked();
  }).detach();
}

void MaterialsPanel::setLayer(int layer, int layerCount, bool single) {
  std::lock_guard lock(mu_);
  if (layer == layer_ && layerCount == layerCount_ && single == single_) return;
  layer_ = layer, layerCount_ = layerCount, single_ = single;
  redrawLocked();
}

void MaterialsPanel::setState(bool hologram, bool easyPlace, bool mirror, bool locked) {
  std::lock_guard lock(mu_);
  if (hologram == hologram_ && easyPlace == easyPlace_ && mirror == mirror_ && locked == locked_) return;
  hologram_ = hologram, easyPlace_ = easyPlace, mirror_ = mirror, locked_ = locked;
  redrawLocked();
}

void MaterialsPanel::restyle() {
  std::lock_guard lock(mu_);
  redrawLocked();
}

void MaterialsPanel::setProgress(size_t built, size_t total) {
  std::lock_guard lock(mu_);
  if (built == built_ && total == total_) return;
  built_ = built, total_ = total;
  redrawLocked();
}

bool MaterialsPanel::insideLocked(float x, float y) const {
  return visible_ && open_ && x >= x_ && x <= x_ + w_ && y >= y_ && y <= y_ + h_;
}

bool MaterialsPanel::onButtonLocked(float x, float y) const {
  return visible_ && x >= bx_ && x <= bx_ + bs_ && y >= by_ && y <= by_ + bs_;
}

bool MaterialsPanel::onTouch(const pl::input::TouchEvent &e) {
  std::string key, value;  // a tapped control, run once the lock is released
  {
    std::lock_guard lock(mu_);
    const int action = e.action & 0xff;
    if (activePointer_ < 0) {
      // On menus the panel is not drawn, so it must not take taps (it swallowed the worlds list's "build test" row).
      if (!hologram::inWorld()) return false;
      const bool onButton = onButtonLocked(e.x, e.y);
      if ((action == kDown || action == kPointerDown) && (onButton || insideLocked(e.x, e.y))) {
        activePointer_ = e.pointerId;
        downX_ = lastX_ = e.x;
        downY_ = lastY_ = e.y;
        dragged_ = false;
        movingButton_ = onButton;
        movingPanel_ = !onButton && e.y < y_ + headerH_;  // the header drags the panel; its buttons still work as taps
        return true;
      }
      return false;
    }
    if (e.pointerId != activePointer_) return onButtonLocked(e.x, e.y) || insideLocked(e.x, e.y);

    if (action == kMove) {
      if (std::hypot(e.x - downX_, e.y - downY_) > row_ * 0.3f) dragged_ = true;
      if (dragged_ && movingButton_) {
        bx_ += e.x - lastX_, by_ += e.y - lastY_;
        redrawLocked();
      } else if (dragged_ && movingPanel_) {
        px_ += e.x - lastX_, py_ += e.y - lastY_;
        redrawLocked();
      } else if (dragged_ && tab_ == Tab::Blocks && downY_ > listTop_) {
        scroll_ -= e.y - lastY_;
        redrawLocked();
      }
      lastX_ = e.x, lastY_ = e.y;
      return true;
    }
    if (action != kUp && action != kPointerUp && action != kCancel) return true;
    activePointer_ = -1;
    if (dragged_ || action == kCancel) return true;
    if (movingButton_) {
      open_ = !open_;
      if (!open_ && typing_) {
        typing_ = false;
        pl::input::hideKeyboard();
      }
      redrawLocked();
      return true;
    }
    for (const auto &c : controls_)
      if (e.x >= c.x && e.x <= c.x + c.w && e.y >= c.y && e.y <= c.y + c.h) key = c.key, value = c.value;
    // Panel-only buttons start with '_' and never reach the mod.
    if (key == "_tab") {
      tab_ = value == "blocks" ? Tab::Blocks : Tab::Move;
      collapsed_ = false;
      redrawLocked();
      return true;
    }
    if (key == "_sub") {  // a row's ⋯
      subFor_ = value;
      search_.clear();
      results_.clear();
      scroll_ = 0;
      typing_ = true;
      pl::input::showKeyboard();
      redrawLocked();
      return true;
    }
    if (key == "_search") {
      typing_ = true;
      pl::input::showKeyboard();
      redrawLocked();
      return true;
    }
    if (key == "_pick" || key == "_held" || key == "_undo" || key == "_back") {
      const std::string from = subFor_;
      closeSubLocked();
      redrawLocked();
      if (key == "_back") return true;
      value = key == "_pick" ? from + ">" + value : from;
      key = key == "_pick" ? "substitute" : key == "_held" ? "sub_held" : "sub_undo";
    }
    if (key == "_menu") {  // the gear: LeviLauncher's mod menu, where the rest of BE-Structural's settings are
      mm::requestOpenMenu();
      return true;
    }
    if (key == "_collapse") {
      collapsed_ = !collapsed_;
      redrawLocked();
      return true;
    }
    if (key.empty() && tab_ == Tab::Blocks && subFor_.empty() && e.y > listTop_ && e.y < listBottom_) {
      const auto idx = static_cast<size_t>((e.y - listTop_ + scroll_) / itemH_);
      if (idx < materials_.size()) {
        const auto &name = materials_[idx].name;
        if (!done_.erase(name)) done_.insert(name);
        redrawLocked();
      }
    }
  }
  // The callback locks the mod, which calls back into this panel.
  if (!key.empty() && control_) control_(key, value);
  return true;
}

namespace {

// LeviLauncher's mod menu look: charcoal surfaces, rounded cards with a thin grey border, and mint green for
// whatever is on or selected (green text on a dark green fill).
constexpr uint32_t kPanel = 0xFF18191C, kBorder = 0xFF343A40, kButton = 0xFF24282C, kActiveFill = 0xFF25463B;
constexpr uint32_t kAccent = 0xFF4AE0A0, kWell = 0xFF151719, kStripe = 0x0AFFFFFF, kText = 0xFFE9ECEF, kDim = 0xFF8D949B;
constexpr uint32_t kShulker = 0xFFB18BC8;  // shulker-box purple
// With the game's skin the panel is its light grey, so text that sits straight on it is dark and unshadowed like the
// game's own; text on buttons and in wells is white with the game's grey and green.
constexpr uint32_t kInk = 0xFF404040, kInkGreen = 0xFF1C6B1C, kSkinDim = 0xFFAAAAAA, kSkinAccent = 0xFF55FF55;
constexpr uint32_t kSkinCount = 0xFFD0D0D0;  // counts under the names: brighter than kSkinDim to read on the stripes

void rect(std::vector<mm::DrawCommand> &cmds, float x, float y, float w, float h, uint32_t color) {
  cmds.push_back({.type = mm::DrawCommandType::RectFilled, .x = x, .y = y, .w = w, .h = h, .color = color});
}

// The overlay has no rounded rectangle, so each corner is built from four slices of a quarter circle.
void roundRect(std::vector<mm::DrawCommand> &cmds, float x, float y, float w, float h, float r, uint32_t color) {
  if (skin::available()) return rect(cmds, x, y, w, h, color);  // square corners, like the game's
  r = std::min({r, w / 2, h / 2});
  constexpr int kSlices = 4;
  const float step = r / kSlices;
  for (int i = 0; i < kSlices; ++i) {
    const float dy = r - (i + 0.5f) * step, d = r - std::sqrt(std::max(0.0f, r * r - dy * dy));
    rect(cmds, x + d, y + i * step, w - 2 * d, step, color);
    rect(cmds, x + d, y + h - (i + 1) * step, w - 2 * d, step, color);
  }
  rect(cmds, x, y + r, w, h - 2 * r, color);
}

// A rounded card: a border-coloured shape with the fill inset by `e`.
void card(std::vector<mm::DrawCommand> &cmds, float x, float y, float w, float h, float r, float e, uint32_t fill,
          uint32_t border) {
  roundRect(cmds, x, y, w, h, r, border);
  roundRect(cmds, x + e, y + e, w - 2 * e, h - 2 * e, r - e, fill);
}

// `y` is the top of a line `size` tall; the launcher places text by its baseline, so it is moved down to it.
void text(std::vector<mm::DrawCommand> &cmds, float x, float y, float size, uint32_t color, std::string s) {
  if (skin::available()) {
    const int scale = skin::textScale(size);
    return skin::drawText(cmds, x, y + (size - skin::lineHeight(scale)) / 2, scale, color, s, color != kInk && color != kInkGreen);
  }
  cmds.push_back({.type = mm::DrawCommandType::Text, .x = x, .y = y + size * 0.85f, .color = color, .size = size,
                  .text = std::move(s)});
}

// Rough width of a label; multi-byte UTF-8 characters count once.
// The launcher's font is proportional, so labels are centred with rough per-character advances (in ems,
// measured from on-screen labels).
float textWidth(const std::string &s, float font) {
  if (skin::available()) return skin::textWidth(s, skin::textScale(font));
  float em = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) == 0x80) continue;  // UTF-8 continuation byte
    if (std::strchr("ijl|.,:;!'", c)) em += 0.25f;
    else if (c == ' ') em += 0.25f;
    else if (std::strchr("ftrI", c)) em += 0.34f;
    else if (std::strchr("mwMW", c)) em += 0.85f;
    else if (c >= 'A' && c <= 'Z') em += 0.65f;
    else if (c >= 0x80) em += 0.4f;  // the symbols used here (degree sign, arrows) are narrow
    else em += 0.53f;
  }
  return font * em;
}

// `s` cut to fit `maxW`, ending in an ellipsis when cut.
std::string fitText(std::string s, float font, float maxW) {
  if (textWidth(s, font) <= maxW) return s;
  while (!s.empty() && textWidth(s + "\xE2\x80\xA6", font) > maxW) {
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
  }
  return s + "\xE2\x80\xA6";
}

using icons::Icon;

// The game's panel, button or well in place of a flat card, when its skin is loaded.
bool skinBox(std::vector<mm::DrawCommand> &cmds, skin::Box kind, float x, float y, float w, float h, float font) {
  return skin::available() && skin::drawBox(cmds, kind, x, y, w, h, skin::boxScale(skin::textScale(font)));
}

// A Lucide icon centred in an s x s square at (x, y), drawn at 60% of the square.
void icon(std::vector<mm::DrawCommand> &cmds, Icon which, float x, float y, float s, uint32_t color = kText) {
  const float px = std::round(s * 0.6f);
  const std::string id = icons::image(which, static_cast<int>(px), color);
  if (id.empty()) return;
  cmds.push_back({.type = mm::DrawCommandType::Image, .x = std::round(x + (s - px) / 2), .y = std::round(y + (s - px) / 2),
                  .w = px, .h = px, .color = 0xFFFFFFFF, .imageId = id});
}

}  // namespace

void MaterialsPanel::redrawLocked() {
  std::vector<mm::DrawCommand> cmds;
  controls_.clear();
  const auto surface = mm::getHudSurfaceSize();
  const float sh = surface.height > 0 ? surface.height : 1080, sw = surface.width > 0 ? surface.width : 2400;
  if (visible_) {
    const bool sk = skin::available();
    const uint32_t accent = sk ? kSkinAccent : kAccent, dim = sk ? kSkinDim : kDim;  // on buttons and in wells
    const uint32_t ink = sk ? kInk : kDim, inkText = sk ? kInk : kText, inkOn = sk ? kInkGreen : kAccent;  // on the panel
    const float font = sh * 0.032f, pad = font * 0.5f, ctrlH = font * 2.3f;
    row_ = font * 1.55f;
    headerH_ = font * 2.4f;
    w_ = font * (sk ? 22 : 17);  // the pixel font is wider
    if (px_ < 0) px_ = sw * 0.21f, py_ = sh * 0.12f;  // right of the launcher's own buttons at the top left
    px_ = std::clamp(px_, 0.0f, sw - w_);
    py_ = std::clamp(py_, 0.0f, sh - headerH_);
    x_ = px_, y_ = py_;
    const float radius = font * 0.45f, edge = std::max(1.0f, std::round(font * 0.06f));

    auto button = [&](float bx, float by, float bw, float bh, const std::string &label, const char *key,
                      const char *value, bool active) {
      if (!skinBox(cmds, active ? skin::Box::ButtonOn : skin::Box::Button, bx, by, bw, bh, font))
        card(cmds, bx, by, bw, bh, radius, edge, active ? kActiveFill : kButton, active ? kActiveFill : kBorder);
      if (!label.empty())
        text(cmds, bx + (bw - textWidth(label, font)) / 2, by + (bh - font) / 2, font, active && !sk ? kAccent : kText, label);
      controls_.push_back({bx, by, bw, bh, key, value});
    };

    // Body first, so the header is drawn over it.
    float bodyH = 0;
    if (!collapsed_) {
      const float top = y_ + headerH_ + pad, half = (w_ - pad * 3) / 2;
      float yy = top;
      if (tab_ == Tab::Move) {
        // D-pad moves along the player's view (up = forward, left = their left); the column on the right moves along Y.
        const float c = ctrlH * 1.15f, gap = pad * 0.5f, split = pad * 4;
        const float dx = x_ + (w_ - (c * 4 + gap * 2 + split)) / 2;
        auto arrow = [&](float bx, float by, Icon which, const char *key) {
          button(bx, by, c, c, "", key, "", false);
          icon(cmds, which, bx, by, c);
        };
        arrow(dx + c + gap, yy, Icon::ArrowUp, "forward");
        arrow(dx, yy + c + gap, Icon::ArrowLeft, "left");
        arrow(dx + (c + gap) * 2, yy + c + gap, Icon::ArrowRight, "right");
        arrow(dx + c + gap, yy + (c + gap) * 2, Icon::ArrowDown, "back");
        const float yx = dx + (c + gap) * 2 + c + split;
        arrow(yx, yy, Icon::ArrowUp, "up");
        // The Y column's label sits in a well between its arrows, so it reads as part of the column.
        const float ly = yy + c + gap;
        if (!skinBox(cmds, skin::Box::Well, yx, ly, c, c, font)) roundRect(cmds, yx, ly, c, c, radius, kWell);
        text(cmds, yx + (c - textWidth("Y", font)) / 2, ly + (c - font) / 2, font, kText, "Y");
        arrow(yx, yy + (c + gap) * 2, Icon::ArrowDown, "down");
        yy += (c + gap) * 3 + pad;
        button(x_ + pad, yy, half, ctrlH, "Rotate +90°", "rotate", "", false);
        button(x_ + pad * 2 + half, yy, half, ctrlH, "Mirror", "mirror", "", mirror_);
        yy += ctrlH + pad * 2;

        const float unit = (w_ - pad * 5) / 6;  // arrow, label (3 units), arrow, All
        const std::string layerText = layerCount_ == 0 ? "No layers"
                                      : single_ ? "Layer " + std::to_string(layer_ + 1) + "/" + std::to_string(layerCount_)
                                                : "All " + std::to_string(layerCount_) + " layers";
        button(x_ + pad, yy, unit, ctrlH, "<", "layer_down", "", false);
        text(cmds, x_ + pad * 2 + unit + (unit * 3 - textWidth(layerText, font)) / 2, yy + (ctrlH - font) / 2, font,
             inkText, layerText);
        button(x_ + pad * 3 + unit * 4, yy, unit, ctrlH, ">", "layer_up", "", false);
        button(x_ + pad * 4 + unit * 5, yy, unit, ctrlH, "All", "layers", "all", !single_);
        yy += ctrlH + pad * 2;

        button(x_ + pad, yy, half, ctrlH, "Hologram", "hologram", hologram_ ? "0" : "1", hologram_);
        button(x_ + pad * 2 + half, yy, half, ctrlH, "Easy Place", "easyplace", easyPlace_ ? "0" : "1", easyPlace_);
        yy += ctrlH + pad * 2;
      } else if (!subFor_.empty()) {
        // Substitute view: what is replaced, the search box, matching blocks, then Held block / Undo / Back.
        size_t count = 0;
        bool substituted = false;
        for (const auto &m : materials_)
          if (m.name == subFor_) count = m.count, substituted = !m.was.empty();
        text(cmds, x_ + pad * 2, yy + (row_ - font) / 2, font, ink,
             fitText("Replace " + displayName(subFor_) + " (" + std::to_string(count) + ")", font, w_ - pad * 4));
        yy += row_ + pad;
        const float boxX = x_ + pad, boxW = w_ - pad * 2;
        if (!skinBox(cmds, skin::Box::Well, boxX, yy, boxW, ctrlH, font))
          card(cmds, boxX, yy, boxW, ctrlH, radius, edge, kWell, typing_ ? kAccent : kBorder);
        controls_.push_back({boxX, yy, boxW, ctrlH, "_search", ""});
        const std::string shown = search_.empty() && !typing_ ? "Search blocks..." : search_ + (typing_ ? "_" : "");
        text(cmds, boxX + font * 0.6f, yy + (ctrlH - font) / 2, font, search_.empty() && !typing_ ? dim : kText, shown);
        yy += ctrlH + pad;
        listTop_ = yy;
        listBottom_ = listTop_ + row_ * 5;
        const float wellX = x_ + pad, wellW = w_ - pad * 2;
        if (!skinBox(cmds, skin::Box::Well, wellX, listTop_, wellW, listBottom_ - listTop_, font))
          roundRect(cmds, wellX, listTop_, wellW, listBottom_ - listTop_, radius, kWell);
        if (results_.empty()) {
          text(cmds, wellX + font * 0.5f, listTop_ + (row_ - font) / 2, font, dim,
               search_.empty() ? "Type a block name" : "No block matches");
        }
        const float contentH = row_ * results_.size();
        const float maxScroll = std::max(0.0f, contentH - (listBottom_ - listTop_));
        scroll_ = std::clamp(scroll_, 0.0f, maxScroll);
        for (size_t k = static_cast<size_t>(scroll_ / row_); k < results_.size(); ++k) {
          const float ry = listTop_ + k * row_ - scroll_;
          if (ry + row_ > listBottom_) break;
          if (k % 2) rect(cmds, wellX, ry, wellW, row_, kStripe);
          text(cmds, wellX + font * 0.5f, ry + (row_ - font) / 2, font, kText, fitText(displayName(results_[k]), font, wellW - font * 1.5f));
          controls_.push_back({wellX, ry, wellW, row_, "_pick", results_[k].c_str()});
        }
        yy = listBottom_ + pad;
        const int n = substituted ? 3 : 2;
        const float bw = (w_ - pad * (n + 1)) / n;
        float bx = x_ + pad;
        button(bx, yy, bw, ctrlH, "Held block", "_held", "", false);
        bx += bw + pad;
        if (substituted) {
          button(bx, yy, bw, ctrlH, "Undo", "_undo", "", false);
          bx += bw + pad;
        }
        button(bx, yy, bw, ctrlH, "Back", "_back", "", false);
        yy += ctrlH + pad;
      } else {
        const std::string title = title_.empty() ? "No structure loaded"
                                                 : title_ + "   " + std::to_string(done_.size()) + "/" +
                                                       std::to_string(materials_.size());
        text(cmds, x_ + pad * 2, yy + (row_ - font) / 2, font, ink, title);
        yy += row_ + pad;
        listTop_ = yy;
        itemH_ = font * 2.7f;
        listBottom_ = listTop_ + itemH_ * 4;
        const float wellX = x_ + pad, wellW = w_ - pad * 2;
        if (!skinBox(cmds, skin::Box::Well, wellX, listTop_, wellW, listBottom_ - listTop_, font))
          roundRect(cmds, wellX, listTop_, wellW, listBottom_ - listTop_, radius, kWell);

        const float contentH = itemH_ * materials_.size();
        const float maxScroll = std::max(0.0f, contentH - (listBottom_ - listTop_));
        scroll_ = std::clamp(scroll_, 0.0f, maxScroll);
        // Each row: the name on top (full width), the count under it, the ⋯ button at the right, then the scrollbar.
        const float dotsW = row_ * 1.1f, dotsX = wellX + wellW - font * 0.7f - dotsW;
        const float nameX = wellX + font * 0.5f, line = font * 1.2f, lineTop = (itemH_ - line - font) / 2;
        for (size_t k = static_cast<size_t>(scroll_ / itemH_); k < materials_.size(); ++k) {
          const float ry = listTop_ + k * itemH_ - scroll_;
          if (ry + itemH_ > listBottom_ + 0.5f) break;
          const bool done = done_.count(materials_[k].name) > 0;
          if (k % 2) rect(cmds, wellX, ry, wellW, itemH_, kStripe);
          // A ticked row is green; a substituted block is marked with *, and its ⋯ view offers Undo.
          text(cmds, nameX, ry + lineTop, font, done ? accent : kText,
               fitText((done ? "\xE2\x9C\x93 " : "") + displayName(materials_[k].name) + (materials_[k].was.empty() ? "" : " *"),
                       font, dotsX - nameX - font * 0.3f));
          // "5134 = 2 [shulker] + 26s + 14": full shulker boxes, full stacks, then loose blocks.
          const size_t n = materials_[k].count;
          const int stack = itemmap::stackSize(materials_[k].name);
          const itemmap::Breakdown b = itemmap::breakdown(n, stack);
          std::string head = std::to_string(n), tail;
          if ((stack > 1 && n >= static_cast<size_t>(stack)) || b.shulkers) {
            head += " = ";
            if (b.shulkers) head += std::to_string(b.shulkers);
            if (b.stacks) tail += (b.shulkers ? " + " : "") + std::to_string(b.stacks) + "s";
            if (b.rest) tail += (b.shulkers || b.stacks ? " + " : "") + std::to_string(b.rest);
          }
          const float boxW = b.shulkers ? font * 1.2f : 0, cy = ry + lineTop + line;
          const uint32_t countColor = done ? accent : sk ? kSkinCount : kDim;
          text(cmds, nameX, cy, font, countColor, head);
          if (b.shulkers) icon(cmds, Icon::Box, nameX + textWidth(head, font), cy + (font - boxW) / 2, boxW, kShulker);
          text(cmds, nameX + textWidth(head, font) + boxW, cy, font, countColor, tail);
          icon(cmds, Icon::Ellipsis, dotsX + (dotsW - row_) / 2, ry + (itemH_ - row_) / 2, row_, dim);
          controls_.push_back({dotsX, ry, dotsW, itemH_, "_sub", materials_[k].name.c_str()});
        }
        if (maxScroll > 0) {
          const float trackH = listBottom_ - listTop_, barH = std::max(row_, trackH * trackH / contentH);
          roundRect(cmds, wellX + wellW - font * 0.45f, listTop_ + (trackH - barH) * (scroll_ / maxScroll), font * 0.3f,
                    barH, font * 0.15f, sk ? 0xFF8B8B8B : kBorder);
        }
        yy = listBottom_ + pad;
      }
      bodyH = yy - (y_ + headerH_);
    }
    h_ = headerH_ + bodyH;
    // The background's height is only known now, so it goes in under the body.
    std::vector<mm::DrawCommand> bg;
    if (!skinBox(bg, skin::Box::Panel, x_, y_, w_, h_, font)) card(bg, x_, y_, w_, h_, font * 0.8f, edge, kPanel, kBorder);
    cmds.insert(cmds.begin(), bg.begin(), bg.end());

    // Header: progress, then lock, Blocks / Move tabs and collapse at the right, over a divider.
    if (!collapsed_) rect(cmds, x_ + edge, y_ + headerH_, w_ - 2 * edge, edge, sk ? 0xFF8B8B8B : kBorder);
    const std::string progress =
        total_ == 0 ? "--" : std::to_string(static_cast<int>(built_ * 100 / total_)) + "% built";
    const float dot = std::max(2.0f, std::round(font * 0.14f));  // 2x3 grip dots: the header drags the panel
    for (int c = 0; c < 2; ++c)
      for (int r = -1; r <= 1; ++r)
        rect(cmds, x_ + pad * 1.5f + c * dot * 2.5f, y_ + headerH_ / 2 + r * dot * 2.5f - dot / 2, dot, dot, ink);
    text(cmds, x_ + pad * 2.5f + dot * 4, y_ + (headerH_ - font) / 2, font, total_ ? inkOn : ink, progress);
    const float s = headerH_ - pad * 2;
    float bx = x_ + w_ - pad - s;
    button(bx, y_ + pad, s, s, "", "_collapse", "", false);
    icon(cmds, collapsed_ ? Icon::ChevronDown : Icon::ChevronUp, bx, y_ + pad, s, dim);
    bx -= s + pad;
    button(bx, y_ + pad, s, s, "", "_tab", "move", !collapsed_ && tab_ == Tab::Move);
    icon(cmds, Icon::Move, bx, y_ + pad, s, !collapsed_ && tab_ == Tab::Move ? accent : dim);
    bx -= s + pad;
    button(bx, y_ + pad, s, s, "", "_tab", "blocks", !collapsed_ && tab_ == Tab::Blocks);
    icon(cmds, Icon::List, bx, y_ + pad, s, !collapsed_ && tab_ == Tab::Blocks ? accent : dim);
    bx -= s + pad;
    button(bx, y_ + pad, s, s, "", "lock", locked_ ? "0" : "1", locked_);
    icon(cmds, locked_ ? Icon::Lock : Icon::LockOpen, bx, y_ + pad, s, locked_ ? accent : dim);
    bx -= s + pad;
    button(bx, y_ + pad, s, s, "", "_menu", "", false);
    icon(cmds, Icon::Settings, bx, y_ + pad, s, dim);
    // Closed: the panel is laid out (so it reopens where it was) but nothing of it is drawn or tappable.
    if (!open_) {
      cmds.clear();
      controls_.clear();
    }

    // The cube button, drawn last so it stays on top.
    bs_ = std::round(headerH_ * 1.05f);
    if (bx_ < 0) bx_ = px_ - bs_ - pad * 2, by_ = py_;
    bx_ = std::clamp(bx_, 0.0f, sw - bs_);
    by_ = std::clamp(by_, 0.0f, sh - bs_);
    // A smooth circle: slightly see-through charcoal, mint ring and a drag-arrows icon while the panel is open.
    const std::string badge = icons::badge(Icon::Move, static_cast<int>(bs_), 0xE618191C, open_ ? kAccent : kBorder,
                                           open_ ? kAccent : kText);
    if (!badge.empty())
      cmds.push_back({.type = mm::DrawCommandType::Image, .x = std::round(bx_), .y = std::round(by_), .w = bs_, .h = bs_,
                      .color = 0xFFFFFFFF, .imageId = badge});
  }
  // The toast goes last so it is never hidden under the panel.
  if (!toast_.empty()) {
    const float font = sh * 0.04f, w = textWidth(toast_, font) + font * 1.6f, h = font * 1.9f;
    const float x = (sw - w) / 2, y = sh * 0.18f;
    if (!skinBox(cmds, skin::Box::Button, x, y, w, h, font))
      card(cmds, x, y, w, h, font * 0.6f, std::max(1.0f, std::round(font * 0.06f)), kPanel, kBorder);
    text(cmds, x + font * 0.8f, y + (h - font) / 2, font, kText, toast_);
  }
  mm::submitDrawCommands(moduleId_, cmds);
}

}  // namespace bestructural
