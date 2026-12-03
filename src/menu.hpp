#pragma once

#include "mesh.hpp"

#include <pl/Input.hpp>
#include <pl/ModMenu.hpp>

#include <array>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bematica {

// Everything the menu shows, pushed by the mod whenever a setting or the structure changes.
struct MenuModel {
  std::vector<std::string> files;
  std::string loaded;                // file name of the shown structure, empty for none
  std::array<int, 3> size{};         // x, y, z of the shown structure
  size_t blocks = 0;                 // blocks it needs
  size_t built = 0, total = 0;       // build progress
  int layerCount = 0;
  int layerNo = 1;                   // the shown layer, counting from 1
  View view;                         // rotation, mirror and the layer view (layer counts from 0)
  bool hologramOk = false, easyPlaceOk = false;
  bool hologram = true, textured = false, mcstyle = true, outlines = true, fill = true;
  bool easyplace = false, airplace = true, autoselect = true, printer = false, autoplace = false, printerServers = false;
  bool locked = false, autolock = true, remember = true, lookat = true;
  int opacity = 45, autoplaceCps = 10, autolockPct = 10;
  std::string status;
};

// BE-Matica's own full-screen menu, drawn with the launcher's overlay commands (opened from the floating panel's gear).
// Four pages: structure (list + mini preview), placement, hologram, settings. Not thread-safe by itself: the panel calls it
// under its lock. The preview is drawn by a worker thread, which calls `redraw` (without any lock held) when it is ready.
class Menu {
public:
  struct Action {
    std::string key, value;  // the same keys as the settings page
  };

  void init(std::function<void()> redraw);
  void shutdown();  // stops the worker

  void setModel(MenuModel model) {
    model.built = model_.built, model.total = model_.total;  // progress arrives separately
    model_ = std::move(model);
  }
  void setProgress(size_t built, size_t total) { model_.built = built, model_.total = total; }
  bool isOpen() const { return open_; }
  void open();
  void close();

  // Adds the menu to `cmds` (the whole screen) for a surface of sw x sh pixels, and rebuilds the tap targets.
  void draw(std::vector<pl::modmenu::DrawCommand> &cmds, float sw, float sh);
  // True when the menu took the touch (always, while it is open). `out` gets what to forward to the mod once the caller
  // has released its lock.
  bool touch(const pl::input::TouchEvent &e, std::vector<Action> &out);

private:
  enum class Kind { Tab, Close, Backdrop, Button, Toggle, Slider, Item, Segment };
  struct Hit {
    float x, y, w, h;
    Kind kind;
    std::string key, value;
    bool MenuModel::*flag = nullptr;  // Toggle: the model field it flips
    int MenuModel::*num = nullptr;    // Slider: the model field it sets
    int lo = 0, hi = 0, step = 1;     // Slider
    float trackX = 0, trackW = 0;
    int col = -1;                     // the scrolling column it sits in
  };
  struct Col {
    float x = 0, y = 0, w = 0, h = 0;
    float content = 0;  // height of everything in it, from the last draw
  };

  // Drawing helpers (see menu.cpp).
  void rect(float x, float y, float w, float h, uint32_t color);
  void roundRect(float x, float y, float w, float h, float r, uint32_t color);
  void text(float x, float y, float size, uint32_t color, const std::string &s);
  float textWidth(const std::string &s, float size) const;
  std::string fit(std::string s, float size, float maxW) const;
  void addHit(Hit h) { hits_.push_back(std::move(h)); }

  void drawSidebar();
  void drawStructure(float x, float y, float w, float h);
  void drawPlacement(float x, float y, float w, float h);
  void drawHologram(float x, float y, float w, float h);
  void drawSettings(float x, float y, float w, float h);

  // Column layout: rows are stacked from the top of column `c` and scroll with it.
  void beginCol(int c, float x, float y, float w, float h);
  bool row(float h, float &y);  // false when the row is not fully inside the column (nothing is drawn then)
  void section(const std::string &title);
  void toggle(const std::string &label, const std::string &desc, const char *key, bool MenuModel::*flag, bool enabled = true);
  void slider(const std::string &label, const char *key, int MenuModel::*value, int lo, int hi, int step, const char *unit,
              bool enabled = true);
  void button(const std::string &label, const char *key, const char *value, bool enabled = true);
  void buttons(const std::vector<std::array<const char *, 3>> &items, int perRow, bool enabled = true);  // {label, key, value}
  void segments(const std::string &label, const char *key, const std::vector<std::pair<const char *, const char *>> &options,
                const char *current);
  void note(const std::string &s);

  void activate(const Hit &h, std::vector<Action> &out);
  void setSlider(const Hit &h, float x, std::vector<Action> &out);
  void kickPreview();
  void previewLoop();

  bool open_ = false;
  std::function<void()> redraw_;
  MenuModel model_;
  int tab_ = 0;
  int azimuth_ = 0;  // which corner the preview is seen from
  float scroll_[4][2] = {};
  Col cols_[2];
  float sw_ = 0, sh_ = 0, font_ = 0, pad_ = 0;

  // Per draw
  std::vector<pl::modmenu::DrawCommand> *cmds_ = nullptr;
  std::vector<Hit> hits_;
  int curCol_ = 0;
  float colY_ = 0;  // where the next row starts, relative to the top of the column

  // Touch
  int pointer_ = -1;
  float downX_ = 0, downY_ = 0, lastX_ = 0, lastY_ = 0;
  bool moved_ = false, sliding_ = false, scrolling_ = false;
  int scrollCol_ = -1;
  Hit pressed_{};
  bool havePressed_ = false;
  int sliderLast_ = -1;

  // Mini preview: the worker renders the shown structure in the model's view and registers it as an overlay image.
  struct Wanted {
    int rotation = 0, layers = 0, layer = 0, azimuth = 0;
    bool mirror = false;
  };
  std::mutex pvMu_;
  std::condition_variable pvCv_;
  std::thread pvThread_;
  bool pvStop_ = false, pvKick_ = false;
  Wanted pvWanted_;
  std::string pvImage_;            // overlay image id of the latest picture ("" for none)
  int pvImageSize_ = 0;
  std::shared_ptr<const Structure> pvStructure_;  // what pvImage_ shows
  Wanted pvShown_;
  int pvCount_ = 0;
  std::map<std::string, std::string> pvCache_;  // key -> image id
};

}  // namespace bematica
