#include "menu.hpp"

#include "hologram.hpp"
#include "preview.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace bematica {

namespace mm = pl::modmenu;

namespace {

// Android MotionEvent actions.
constexpr int kDown = 0, kUp = 1, kMove = 2, kCancel = 3, kPointerDown = 5, kPointerUp = 6;

// A dark glass look: translucent charcoal with white veils, and BE-Matica's mint green for what is on.
constexpr uint32_t kBackdrop = 0xB0000000, kGlass = 0xE8161A20, kSide = 0x40000000, kCard = 0x18FFFFFF, kCardOn = 0x3A4AE0A0;
constexpr uint32_t kAccent = 0xFF4AE0A0, kText = 0xFFF1F3F5, kDim = 0xFF98A2AB, kOff = 0xFF4A525A, kKnob = 0xFFFFFFFF;
constexpr uint32_t kButton = 0x26FFFFFF, kLine = 0x30FFFFFF, kShadow = 0x55000000;

// Width of one character in ems: kana and kanji fill the em, Latin letters are narrower.
float emOf(uint32_t cp) {
  if (cp >= 0x3000) return 1.0f;
  if (cp >= 0x80) return 0.6f;
  if (std::strchr("ijl|.,:;!'", static_cast<int>(cp))) return 0.28f;
  if (cp == ' ') return 0.3f;
  if (std::strchr("ftrI", static_cast<int>(cp))) return 0.36f;
  if (std::strchr("mwMW", static_cast<int>(cp))) return 0.86f;
  if (cp >= 'A' && cp <= 'Z') return 0.66f;
  return 0.54f;
}

// Decodes the UTF-8 character at s[i] and moves i past it.
uint32_t nextCp(const std::string &s, size_t &i) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
  n = std::min(n, s.size() - i);
  uint32_t cp = n == 1 ? c : c & (0xFF >> (n + 1));
  for (size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
  i += n;
  return cp;
}

bool inside(const float x, const float y, float rx, float ry, float rw, float rh) {
  return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}

}  // namespace

// ---- drawing helpers ------------------------------------------------------------------------------------------

void Menu::rect(float x, float y, float w, float h, uint32_t color) {
  cmds_->push_back({.type = mm::DrawCommandType::RectFilled, .x = x, .y = y, .w = w, .h = h, .color = color});
}

// The overlay has no rounded rectangle: each corner is a few slices of a quarter circle (slices do not overlap, so a
// translucent colour stays even).
void Menu::roundRect(float x, float y, float w, float h, float r, uint32_t color) {
  r = std::min({r, w / 2, h / 2});
  if (r < 1.5f) return rect(x, y, w, h, color);
  const int slices = r > font_ * 0.6f ? 6 : 4;
  const float step = r / slices;
  for (int i = 0; i < slices; ++i) {
    const float dy = r - (i + 0.5f) * step, d = r - std::sqrt(std::max(0.0f, r * r - dy * dy));
    rect(x + d, y + i * step, w - 2 * d, step, color);
    rect(x + d, y + h - (i + 1) * step, w - 2 * d, step, color);
  }
  rect(x, y + r, w, h - 2 * r, color);
}

// `y` is the top of a line `size` tall; the overlay places text by its baseline.
void Menu::text(float x, float y, float size, uint32_t color, const std::string &s) {
  cmds_->push_back({.type = mm::DrawCommandType::Text, .x = x, .y = y + size * 0.85f, .color = color, .size = size, .text = s});
}

float Menu::textWidth(const std::string &s, float size) const {
  float em = 0;
  for (size_t i = 0; i < s.size();) em += emOf(nextCp(s, i));
  return em * size;
}

// `s` cut to fit `maxW`, ending in an ellipsis when cut.
std::string Menu::fit(std::string s, float size, float maxW) const {
  if (textWidth(s, size) <= maxW) return s;
  std::string out;
  float w = textWidth("\xE2\x80\xA6", size);
  for (size_t i = 0; i < s.size();) {
    const size_t start = i;
    const float cw = emOf(nextCp(s, i)) * size;
    if (w + cw > maxW) break;
    w += cw;
    out.append(s, start, i - start);
  }
  return out + "\xE2\x80\xA6";
}

// ---- lifecycle ------------------------------------------------------------------------------------------------

void Menu::init(std::function<void()> redraw) {
  redraw_ = std::move(redraw);
  pvThread_ = std::thread([this] { previewLoop(); });
}

void Menu::shutdown() {
  {
    std::lock_guard lock(pvMu_);
    pvStop_ = true;
  }
  pvCv_.notify_all();
  if (pvThread_.joinable()) pvThread_.join();
  open_ = false;
}

void Menu::open() {
  open_ = true;
  pointer_ = -1;
  kickPreview();
}

void Menu::close() {
  open_ = false;
  pointer_ = -1;
  sliding_ = scrolling_ = false;
}

// ---- mini preview ---------------------------------------------------------------------------------------------

void Menu::kickPreview() {
  {
    std::lock_guard lock(pvMu_);
    pvWanted_ = {model_.view.rotation, static_cast<int>(model_.view.layers), model_.view.layer, azimuth_, model_.view.mirror};
    pvKick_ = true;
  }
  pvCv_.notify_one();
}

void Menu::previewLoop() {
  std::unique_lock lock(pvMu_);
  while (!pvStop_) {
    pvCv_.wait(lock, [&] { return pvStop_ || pvKick_; });
    if (pvStop_) break;
    pvKick_ = false;
    // Let a dragged slider settle: only the last view is drawn.
    if (pvCv_.wait_for(lock, std::chrono::milliseconds(120), [&] { return pvStop_; })) break;
    const Wanted w = pvWanted_;
    lock.unlock();
    const auto snap = hologram::snapshot();
    bool changed = false;
    std::string id;
    if (!snap.structure) {
      lock.lock();
      changed = !pvImage_.empty();
      pvImage_.clear(), pvStructure_.reset();
    } else {
      char key[160];
      std::snprintf(key, sizeof key, "%p/%d.%d.%d/%d.%d.%d.%d.%d", static_cast<const void *>(snap.structure.get()),
                    snap.structure->size[0], snap.structure->size[1], snap.structure->size[2], w.rotation, w.mirror, w.layers,
                    w.layer, w.azimuth);
      lock.lock();
      const auto cached = pvCache_.find(key);
      if (cached != pvCache_.end()) {
        id = cached->second;
      } else if (pvCount_ < 120) {  // every picture stays registered with the overlay, so the number of them is capped
        lock.unlock();
        preview::Options opt;
        opt.size = 224;
        opt.azimuth = w.azimuth;
        opt.view = snap.view;
        opt.view.rotation = w.rotation, opt.view.mirror = w.mirror;
        opt.view.layers = static_cast<View::Layers>(w.layers), opt.view.layer = w.layer;
        const preview::Image img = preview::render(*snap.structure, opt);
        char name[48];
        std::snprintf(name, sizeof name, "bematica.preview.%d", pvCount_);
        const bool ok = mm::registerImage(name, {img.rgba.data(), img.rgba.size()}, img.w, img.h);
        lock.lock();
        if (ok) {
          id = name;
          ++pvCount_;
          pvCache_[key] = id;
        }
      }
      if (!id.empty() && (id != pvImage_ || pvStructure_ != snap.structure)) {
        pvImage_ = id, pvImageSize_ = 224, pvStructure_ = snap.structure, pvShown_ = w;
        changed = true;
      }
    }
    if (changed && !pvStop_) {
      lock.unlock();
      if (redraw_) redraw_();
      lock.lock();
    }
  }
}

// ---- column layout --------------------------------------------------------------------------------------------

void Menu::beginCol(int c, float x, float y, float w, float h) {
  cols_[c].x = x, cols_[c].y = y, cols_[c].w = w, cols_[c].h = h;
  curCol_ = c;
  colY_ = 0;
  cols_[c].content = 0;
}

bool Menu::row(float h, float &y) {
  Col &c = cols_[curCol_];
  const float maxScroll = std::max(0.0f, c.content - c.h);
  float &scroll = scroll_[tab_][curCol_];
  scroll = std::clamp(scroll, 0.0f, maxScroll);
  y = c.y + colY_ - scroll;
  colY_ += h + font_ * 0.35f;
  c.content = colY_;
  return y >= c.y - 0.5f && y + h <= c.y + c.h + 0.5f;
}

void Menu::section(const std::string &title) {
  float y;
  const float h = font_ * 1.5f;
  if (!row(h, y)) return;
  const Col &c = cols_[curCol_];
  text(c.x + font_ * 0.3f, y + font_ * 0.35f, font_ * 0.8f, kAccent, title);
}

void Menu::note(const std::string &s) {
  // Wrapped to the column width.
  const Col &c = cols_[curCol_];
  const float size = font_ * 0.78f, maxW = c.w - font_ * 0.6f;
  std::vector<std::string> lines;
  std::string line;
  for (size_t i = 0; i < s.size();) {
    const size_t start = i;
    const uint32_t cp = nextCp(s, i);
    if (cp == '\n') {
      lines.push_back(line), line.clear();
      continue;
    }
    if (textWidth(line, size) + emOf(cp) * size > maxW && !line.empty()) lines.push_back(line), line.clear();
    line.append(s, start, i - start);
  }
  if (!line.empty()) lines.push_back(line);
  for (const auto &l : lines) {
    float y;
    if (!row(size * 1.3f, y)) continue;
    text(c.x + font_ * 0.3f, y, size, kDim, l);
  }
}

void Menu::toggle(const std::string &label, const std::string &desc, const char *key, bool MenuModel::*flag, bool enabled) {
  float y;
  const float h = desc.empty() ? font_ * 2.4f : font_ * 3.1f;
  if (!row(h, y)) return;
  const Col &c = cols_[curCol_];
  const bool on = model_.*flag;
  roundRect(c.x, y, c.w, h, font_ * 0.55f, on ? kCardOn : kCard);
  const float swW = font_ * 2.5f, swH = font_ * 1.35f, swX = c.x + c.w - font_ * 0.8f - swW, swY = y + (h - swH) / 2;
  const float textW = swX - c.x - font_ * 1.6f;
  const uint32_t main = enabled ? kText : kDim;
  text(c.x + font_ * 0.8f, desc.empty() ? y + (h - font_) / 2 : y + font_ * 0.42f, font_, main, fit(label, font_, textW));
  if (!desc.empty()) text(c.x + font_ * 0.8f, y + font_ * 1.72f, font_ * 0.76f, kDim, fit(desc, font_ * 0.76f, textW));
  roundRect(swX, swY, swW, swH, swH / 2, on ? kAccent : kOff);
  const float m = swH * 0.14f, kn = swH - 2 * m;
  roundRect(on ? swX + swW - m - kn : swX + m, swY + m, kn, kn, kn / 2, kKnob);
  if (enabled) addHit({c.x, y, c.w, h, Kind::Toggle, key, "", flag, nullptr, 0, 0, 1, 0, 0, curCol_});
}

void Menu::slider(const std::string &label, const char *key, int MenuModel::*value, int lo, int hi, int step, const char *unit,
                  bool enabled) {
  float y;
  const float h = font_ * 3.2f;
  if (!row(h, y)) return;
  const Col &c = cols_[curCol_];
  roundRect(c.x, y, c.w, h, font_ * 0.55f, kCard);
  const int v = model_.*value;
  const std::string shown = std::to_string(v) + unit;
  text(c.x + font_ * 0.8f, y + font_ * 0.42f, font_, enabled ? kText : kDim, fit(label, font_, c.w - font_ * 5));
  text(c.x + c.w - font_ * 0.8f - textWidth(shown, font_), y + font_ * 0.42f, font_, kAccent, shown);
  const float tx = c.x + font_ * 0.8f, tw = c.w - font_ * 1.6f, th = font_ * 0.32f, ty = y + h - font_ * 0.85f - th / 2;
  const float frac = hi > lo ? static_cast<float>(v - lo) / (hi - lo) : 0;
  roundRect(tx, ty, tw, th, th / 2, kOff);
  roundRect(tx, ty, std::max(th, tw * frac), th, th / 2, kAccent);
  const float kn = font_ * 1.0f;
  roundRect(tx + tw * frac - kn / 2, ty + th / 2 - kn / 2, kn, kn, kn / 2, kKnob);
  if (enabled)
    addHit({c.x, y, c.w, h, Kind::Slider, key, "", nullptr, value, lo, hi, step, tx, tw, curCol_});
}

void Menu::button(const std::string &label, const char *key, const char *value, bool enabled) {
  buttons({{label.c_str(), key, value}}, 1, enabled);
}

void Menu::buttons(const std::vector<std::array<const char *, 3>> &items, int perRow, bool enabled) {
  const Col &c = cols_[curCol_];
  const float gap = font_ * 0.4f, h = font_ * 2.3f;
  for (size_t start = 0; start < items.size(); start += perRow) {
    float y;
    const bool visible = row(h, y);
    const size_t n = std::min<size_t>(perRow, items.size() - start);
    const float bw = (c.w - gap * (perRow - 1)) / perRow;
    for (size_t k = 0; k < n && visible; ++k) {
      const auto &it = items[start + k];
      const float bx = c.x + k * (bw + gap);
      roundRect(bx, y, bw, h, font_ * 0.55f, kButton);
      const std::string label = fit(it[0], font_, bw - font_ * 0.6f);
      text(bx + (bw - textWidth(label, font_)) / 2, y + (h - font_) / 2, font_, enabled ? kText : kDim, label);
      if (enabled) addHit({bx, y, bw, h, Kind::Button, it[1], it[2], nullptr, nullptr, 0, 0, 1, 0, 0, curCol_});
    }
  }
}

void Menu::segments(const std::string &label, const char *key, const std::vector<std::pair<const char *, const char *>> &options,
                    const char *current) {
  const Col &c = cols_[curCol_];
  float y;
  if (row(font_ * 1.3f, y)) text(c.x + font_ * 0.3f, y, font_ * 0.8f, kDim, label);
  const float h = font_ * 2.3f;
  if (!row(h, y)) return;
  const float gap = font_ * 0.3f, bw = (c.w - gap * (options.size() - 1)) / options.size();
  for (size_t k = 0; k < options.size(); ++k) {
    const float bx = c.x + k * (bw + gap);
    const bool on = std::strcmp(options[k].second, current) == 0;
    roundRect(bx, y, bw, h, font_ * 0.55f, on ? kCardOn : kButton);
    if (on) roundRect(bx + bw * 0.25f, y + h - font_ * 0.2f, bw * 0.5f, font_ * 0.12f, font_ * 0.06f, kAccent);
    const std::string t = fit(options[k].first, font_, bw - font_ * 0.5f);
    text(bx + (bw - textWidth(t, font_)) / 2, y + (h - font_) / 2, font_, on ? kAccent : kText, t);
    addHit({bx, y, bw, h, Kind::Segment, key, options[k].second, nullptr, nullptr, 0, 0, 1, 0, 0, curCol_});
  }
}

// ---- pages ----------------------------------------------------------------------------------------------------------

void Menu::drawSidebar() {
  static constexpr const char *kTabs[] = {"構造物", "設置", "ホログラム", "設定"};
  const float px = (sw_ - std::min(sw_ * 0.9f, sh_ * 2.05f)) / 2, py = sh_ * 0.05f;
  const float sbX = px + pad_ * 0.5f, sbY = py + pad_ * 0.5f, sbW = font_ * 8.6f, sbH = sh_ * 0.9f - pad_;
  roundRect(sbX, sbY, sbW, sbH, font_ * 0.8f, kSide);
  text(sbX + font_ * 0.9f, sbY + font_ * 0.8f, font_ * 1.25f, kAccent, "BE-Matica");
  text(sbX + font_ * 0.9f, sbY + font_ * 2.35f, font_ * 0.75f, kDim, "設計図 MOD");
  const float th = font_ * 2.7f;
  for (int i = 0; i < 4; ++i) {
    const float ty = sbY + font_ * 4.0f + i * (th + font_ * 0.3f), tx = sbX + font_ * 0.5f, tw = sbW - font_;
    const bool on = i == tab_;
    roundRect(tx, ty, tw, th, font_ * 0.6f, on ? kCardOn : 0x00000000);
    if (on) roundRect(tx, ty + th * 0.22f, font_ * 0.18f, th * 0.56f, font_ * 0.09f, kAccent);
    text(tx + font_ * 0.8f, ty + (th - font_) / 2, font_, on ? kAccent : kText, kTabs[i]);
    addHit({tx, ty, tw, th, Kind::Tab, "_tab", std::to_string(i), nullptr, nullptr, 0, 0, 1, 0, 0, -1});
  }
  // Build progress at the bottom of the sidebar.
  const float bx = sbX + font_ * 0.9f, bw = sbW - font_ * 1.8f, by = sbY + sbH - font_ * 2.7f;
  const int pct = model_.total ? static_cast<int>(model_.built * 100 / model_.total) : 0;
  text(bx, by, font_ * 0.8f, kDim, "完成度");
  const std::string pt = model_.total ? std::to_string(pct) + "%" : "--";
  text(bx + bw - textWidth(pt, font_ * 0.8f), by, font_ * 0.8f, kAccent, pt);
  roundRect(bx, by + font_ * 1.2f, bw, font_ * 0.35f, font_ * 0.17f, kOff);
  if (model_.total) roundRect(bx, by + font_ * 1.2f, std::max(font_ * 0.35f, bw * pct / 100), font_ * 0.35f, font_ * 0.17f, kAccent);
}

void Menu::drawStructure(float x, float y, float w, float h) {
  const float gap = pad_, leftW = w * 0.42f - gap / 2, rightX = x + leftW + gap, rightW = w - leftW - gap;
  // Left: import / refresh, then the files.
  beginCol(0, x, y, leftW, h);
  buttons({{"読み込む", "import", ""}, {"一覧を更新", "refresh", ""}}, 2);
  section("構造物の一覧  (" + std::to_string(model_.files.size()) + ")");
  if (model_.files.empty()) note("まだ構造物がありません。「読み込む」から .mcstructure か .litematic を選んでください。");
  for (const auto &f : model_.files) {
    float ry;
    const float rh = font_ * 2.3f;
    if (!row(rh, ry)) continue;
    const bool on = f == model_.loaded;
    roundRect(x, ry, leftW, rh, font_ * 0.55f, on ? kCardOn : kCard);
    if (on) roundRect(x, ry + rh * 0.22f, font_ * 0.18f, rh * 0.56f, font_ * 0.09f, kAccent);
    text(x + font_ * 0.8f, ry + (rh - font_) / 2, font_, on ? kAccent : kText, fit(f, font_, leftW - font_ * 1.6f));
    addHit({x, ry, leftW, rh, Kind::Item, "file", f, nullptr, nullptr, 0, 0, 1, 0, 0, 0});
  }
  if (!model_.status.empty()) {
    section("状態");
    note(model_.status);
  }

  // Right: the preview card (not scrolled).
  beginCol(1, rightX, y, rightW, h);
  roundRect(rightX, y, rightW, h, font_ * 0.8f, kCard);
  const float side = std::max(font_ * 4, std::min(rightW - pad_ * 2, h - font_ * 6.4f));
  const float ix = rightX + (rightW - side) / 2, iy = y + pad_;
  std::string image;
  {
    std::lock_guard lock(pvMu_);
    image = pvImage_;
  }
  if (model_.loaded.empty()) {
    const std::string t = "構造物を選ぶと、ここにプレビューが出ます";
    text(rightX + (rightW - textWidth(t, font_)) / 2, y + h / 2 - font_, font_, kDim, t);
    return;
  }
  roundRect(ix, iy, side, side, font_ * 0.6f, 0x30000000);
  if (!image.empty()) {
    cmds_->push_back({.type = mm::DrawCommandType::Image, .x = std::round(ix), .y = std::round(iy), .w = side, .h = side,
                      .color = 0xFFFFFFFF, .imageId = image});
  } else {
    const std::string t = "プレビューを作成中…";
    text(ix + (side - textWidth(t, font_)) / 2, iy + side / 2 - font_ / 2, font_, kDim, t);
  }
  // Turn the picture: a quarter turn each way.
  const float bs = font_ * 2.3f;
  const struct {
    const char *label, *value;
    float bx;
  } turns[] = {{"<", "-1", ix + font_ * 0.4f}, {">", "1", ix + side - bs - font_ * 0.4f}};
  for (const auto &t : turns) {
    const float by = iy + side - bs - font_ * 0.4f;
    roundRect(t.bx, by, bs, bs, bs / 2, 0x66000000);
    text(t.bx + (bs - textWidth(t.label, font_)) / 2, by + (bs - font_) / 2, font_, kText, t.label);
    addHit({t.bx, by, bs, bs, Kind::Button, "_pv", t.value, nullptr, nullptr, 0, 0, 1, 0, 0, -1});
  }
  const float ty = iy + side + font_ * 0.5f;
  text(rightX + font_ * 0.8f, ty, font_, kText, fit(model_.loaded, font_, rightW - font_ * 1.6f));
  const std::string info = std::to_string(model_.size[0]) + " × " + std::to_string(model_.size[1]) + " × " +
                           std::to_string(model_.size[2]) + "    必要ブロック " + std::to_string(model_.blocks) + " 個";
  text(rightX + font_ * 0.8f, ty + font_ * 1.45f, font_ * 0.8f, kDim, fit(info, font_ * 0.8f, rightW - font_ * 1.6f));
}

void Menu::drawPlacement(float x, float y, float w, float h) {
  const float gap = pad_, cw = (w - gap) / 2;
  beginCol(0, x, y, cw, h);
  section("イージープレース");
  if (!model_.easyPlaceOk) note("イージープレースのフックを読み込めていないため、この機能は使えません。");
  toggle("イージープレース", "ゴーストブロックをタップして、その場所に設置", "easyplace", &MenuModel::easyplace, model_.easyPlaceOk);
  toggle("空中設置", "隣に何もない場所にも設置", "airplace", &MenuModel::airplace, model_.easyPlaceOk);
  toggle("ブロック自動選択", "必要なブロックを手に持ち替える", "autoselect", &MenuModel::autoselect, model_.easyPlaceOk);
  toggle("プリンター", "設置ボタン長押しで、リーチ内を順に埋める", "printer", &MenuModel::printer, model_.easyPlaceOk);
  beginCol(1, x + cw + gap, y, cw, h);
  section("オートプレース");
  toggle("オートプレース", "タップ不要。表示中の層をリーチ内で自動設置", "autoplace", &MenuModel::autoplace, model_.easyPlaceOk);
  slider("設置速度", "autoplace_cps", &MenuModel::autoplaceCps, 1, 100, 1, " cps", model_.easyPlaceOk);
  toggle("サーバーでも使う", "プリンター・オートプレースをサーバーで有効化", "printer_servers", &MenuModel::printerServers,
         model_.easyPlaceOk);
  note("不正対策のあるサーバーでは、キックやBANの対象になることがあります。許可されたサーバーだけで使ってください。");
  section("一括設置");
  button("構造物を貼り付け", "paste", "", model_.easyPlaceOk);
  note("クリエイティブのシングルプレイ、または自分のワールドで、ホログラム全体を一度に設置します。元に戻せません。");
}

void Menu::drawHologram(float x, float y, float w, float h) {
  const float gap = pad_, cw = (w - gap) / 2;
  beginCol(0, x, y, cw, h);
  section("見た目");
  toggle("ホログラムを表示", "", "hologram", &MenuModel::hologram, model_.hologramOk);
  toggle("本物のテクスチャ", "ゲームのモデルで描画(実験的)", "textured", &MenuModel::textured, model_.hologramOk);
  toggle("ブロックの輪郭", "ゴーストブロックに水色の枠線", "outlines", &MenuModel::outlines, model_.hologramOk);
  toggle("色付きの塗りつぶし", "オフにすると輪郭だけ", "fill", &MenuModel::fill, model_.hologramOk);
  slider("ホログラムの不透明度", "opacity", &MenuModel::opacity, 10, 100, 5, "%", model_.hologramOk);

  beginCol(1, x + cw + gap, y, cw, h);
  const bool loaded = !model_.loaded.empty() && model_.hologramOk;
  section("表示する層");
  const char *mode = model_.view.layers == View::Layers::Single ? "single" : model_.view.layers == View::Layers::UpTo ? "upto" : "all";
  segments("表示", "layers", {{"すべて", "all"}, {"1層だけ", "single"}, {"この層まで", "upto"}}, mode);
  if (model_.layerCount > 0) slider("層", "layer", &MenuModel::layerNo, 1, model_.layerCount, 1, "", loaded);
  buttons({{"層を上げる", "layer_up", ""}, {"層を下げる", "layer_down", ""}}, 2, loaded);
  section("位置");
  if (model_.locked) note("配置がロックされています。設定でロックを解除すると動かせます。");
  const bool free = loaded && !model_.locked;
  buttons({{"前へ", "forward", ""}, {"左へ", "left", ""}, {"右へ", "right", ""}, {"後ろへ", "back", ""}, {"上げる", "up", ""},
           {"下げる", "down", ""}, {"90°回転", "rotate", ""}, {"反転", "mirror", ""}, {"自分の位置へ", "move", ""}},
          3, free);
}

void Menu::drawSettings(float x, float y, float w, float h) {
  const float gap = pad_, cw = (w - gap) / 2;
  beginCol(0, x, y, cw, h);
  section("配置");
  toggle("配置をロック", "移動・回転・反転をできなくする", "lock", &MenuModel::locked);
  toggle("自動ロック", "この割合まで完成したら自動でロック", "autolock", &MenuModel::autolock);
  slider("自動ロックする完成度", "autolock_pct", &MenuModel::autolockPct, 1, 100, 1, "%", model_.autolock);
  toggle("配置を記憶", "再起動や入り直しでも前回の位置に戻す", "remember", &MenuModel::remember);
  section("表示");
  toggle("注目ブロック情報", "照準の先のブロックと、構造物が求めるブロック", "lookat", &MenuModel::lookat);
  toggle("マイクラ風パネル", "画面上のパネルをゲームと同じ見た目に", "mcstyle", &MenuModel::mcstyle);
  beginCol(1, x + cw + gap, y, cw, h);
  section("ランチャー");
  button("ランチャーのMOD設定を開く", "_launcher", "");
  note("このメニューにない項目や、他のMODの設定は、ランチャー標準のMOD設定から変更できます。");
  section("このMODについて");
  note("BE-Matica  設計図MOD\n統合版 Minecraft の建築を、ゴーストブロックで手助けします。\n構造物は .mcstructure と Java版の .litematic に対応しています。");
}

// ---- draw ------------------------------------------------------------------------------------------------------

void Menu::draw(std::vector<mm::DrawCommand> &cmds, float sw, float sh) {
  cmds_ = &cmds;
  hits_.clear();
  sw_ = sw, sh_ = sh;
  font_ = sh * 0.034f;
  pad_ = font_ * 0.8f;
  cols_[0] = cols_[1] = {};
  if (tab_ == 0) kickPreview();

  // Everything outside the panel dims the game and closes the menu when tapped.
  rect(0, 0, sw, sh, kBackdrop);
  addHit({0, 0, sw, sh, Kind::Backdrop, "", "", nullptr, nullptr, 0, 0, 1, 0, 0, -1});
  const float pw = std::min(sw * 0.9f, sh * 2.05f), ph = sh * 0.9f, px = (sw - pw) / 2, py = (sh - ph) / 2;
  roundRect(px - 2, py - 2, pw + 4, ph + 4, font_ * 1.1f, kShadow);
  roundRect(px, py, pw, ph, font_ * 1.0f, kGlass);
  rect(px + font_, py + 1, pw - font_ * 2, 1.5f, kLine);  // the glass' top highlight
  addHit({px, py, pw, ph, Kind::Tab, "_none", "", nullptr, nullptr, 0, 0, 1, 0, 0, -1});  // swallows taps on the panel
  drawSidebar();

  const float sbW = font_ * 8.6f + pad_ * 0.5f;
  const float cx = px + sbW + pad_ * 1.5f, cwid = pw - sbW - pad_ * 2.5f, titleH = font_ * 2.6f;
  static constexpr const char *kTitles[] = {"構造物", "設置", "ホログラム", "設定"};
  text(cx, py + pad_ + (titleH - font_ * 1.2f) / 2, font_ * 1.2f, kText, kTitles[tab_]);
  const float cs = font_ * 2.0f, cbx = px + pw - pad_ - cs, cby = py + pad_ + (titleH - cs) / 2;
  roundRect(cbx, cby, cs, cs, cs / 2, kButton);
  text(cbx + (cs - textWidth("×", font_ * 1.1f)) / 2, cby + (cs - font_ * 1.1f) / 2, font_ * 1.1f, kText, "×");
  addHit({cbx - pad_ * 0.4f, cby - pad_ * 0.4f, cs + pad_ * 0.8f, cs + pad_ * 0.8f, Kind::Close, "", "", nullptr, nullptr, 0, 0, 1, 0, 0, -1});

  const float cy = py + pad_ + titleH, ch = py + ph - pad_ - cy;
  switch (tab_) {
  case 0: drawStructure(cx, cy, cwid, ch); break;
  case 1: drawPlacement(cx, cy, cwid, ch); break;
  case 2: drawHologram(cx, cy, cwid, ch); break;
  default: drawSettings(cx, cy, cwid, ch); break;
  }
  // Scrollbars for the columns that overflow.
  for (int c = 0; c < 2; ++c) {
    const Col &col = cols_[c];
    if (tab_ == 0 && c == 1) continue;
    if (col.h <= 0 || col.content <= col.h) continue;
    const float barH = std::max(font_ * 1.5f, col.h * col.h / col.content);
    const float t = scroll_[tab_][c] / (col.content - col.h);
    roundRect(col.x + col.w + 1, col.y + (col.h - barH) * std::clamp(t, 0.0f, 1.0f), font_ * 0.18f, barH, font_ * 0.09f, kLine);
  }
  cmds_ = nullptr;
}

// ---- touch -------------------------------------------------------------------------------------------------------

void Menu::setSlider(const Hit &h, float x, std::vector<Action> &out) {
  if (!h.num || h.trackW <= 0) return;
  const float t = std::clamp((x - h.trackX) / h.trackW, 0.0f, 1.0f);
  int v = h.lo + static_cast<int>(std::lround(t * (h.hi - h.lo) / h.step)) * h.step;
  v = std::clamp(v, h.lo, h.hi);
  if (v == sliderLast_) return;
  sliderLast_ = v;
  model_.*(h.num) = v;
  if (h.key == "layer") model_.view.layer = v - 1;
  out.push_back({h.key, std::to_string(v)});
}

void Menu::activate(const Hit &h, std::vector<Action> &out) {
  switch (h.kind) {
  case Kind::Backdrop:
  case Kind::Close: close(); break;
  case Kind::Tab:
    if (h.key == "_tab") tab_ = std::clamp(std::atoi(h.value.c_str()), 0, 3);
    break;
  case Kind::Toggle:
    if (h.flag) {
      model_.*(h.flag) = !(model_.*(h.flag));
      out.push_back({h.key, model_.*(h.flag) ? "1" : "0"});
    }
    break;
  case Kind::Button:
    if (h.key == "_pv") {
      azimuth_ = (azimuth_ + std::atoi(h.value.c_str()) + 4) % 4;
      kickPreview();
    } else if (h.key == "_launcher") {
      close();
      mm::requestOpenMenu();
    } else {
      out.push_back({h.key, h.value});
    }
    break;
  case Kind::Item: out.push_back({h.key, h.value}); break;
  case Kind::Segment:
    model_.view.layers = h.value == "single" ? View::Layers::Single : h.value == "upto" ? View::Layers::UpTo : View::Layers::All;
    out.push_back({h.key, h.value});
    break;
  case Kind::Slider: break;
  }
}

bool Menu::touch(const pl::input::TouchEvent &e, std::vector<Action> &out) {
  if (!open_) return false;
  const int action = e.action & 0xff;
  if (pointer_ < 0) {
    if (action != kDown && action != kPointerDown) return true;
    pointer_ = e.pointerId;
    downX_ = lastX_ = e.x;
    downY_ = lastY_ = e.y;
    moved_ = sliding_ = false;
    havePressed_ = false;
    sliderLast_ = -1;
    scrollCol_ = -1;
    for (size_t i = hits_.size(); i-- > 0;)
      if (inside(e.x, e.y, hits_[i].x, hits_[i].y, hits_[i].w, hits_[i].h)) {
        pressed_ = hits_[i];
        havePressed_ = true;
        break;
      }
    for (int c = 0; c < 2; ++c)
      if (!(tab_ == 0 && c == 1) && cols_[c].h > 0 && inside(e.x, e.y, cols_[c].x, cols_[c].y, cols_[c].w, cols_[c].h)) scrollCol_ = c;
    if (havePressed_ && pressed_.kind == Kind::Slider) {
      sliding_ = true;
      setSlider(pressed_, e.x, out);
    }
    return true;
  }
  if (e.pointerId != pointer_) return true;
  if (action == kMove) {
    if (sliding_) {
      setSlider(pressed_, e.x, out);
    } else {
      if (std::hypot(e.x - downX_, e.y - downY_) > font_ * 0.5f) moved_ = true;
      if (moved_ && scrollCol_ >= 0) scroll_[tab_][scrollCol_] -= e.y - lastY_;
    }
    lastX_ = e.x, lastY_ = e.y;
    return true;
  }
  if (action != kUp && action != kPointerUp && action != kCancel) return true;
  pointer_ = -1;
  if (action != kCancel && !moved_ && !sliding_ && havePressed_) activate(pressed_, out);
  sliding_ = false;
  return true;
}

}  // namespace bematica
