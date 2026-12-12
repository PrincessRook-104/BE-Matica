#include "preview.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace bematica::preview {
namespace {

struct Vec {
  double x, y, z;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator*(Vec a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec norm(Vec a) {
  const double l = std::sqrt(dot(a, a));
  return l > 0 ? a * (1 / l) : a;
}

// Brightness of a face by the axis it faces (the camera sits on the +side of every axis it can see).
constexpr double kShade[3] = {0.80, 1.00, 0.62};  // x, y (top), z


// A believable colour for common blocks, by name; the hologram's pastel tint for anything not listed.
struct Named {
  const char *word;
  uint8_t r, g, b;
};
constexpr Named kSpecial[] = {{"water", 64, 110, 220}, {"lava", 240, 120, 30}, {"leaves", 60, 140, 50}, {"grass", 95, 160, 60},
                              {"blackstone", 45, 40, 52}, {"deepslate", 78, 78, 84}, {"ice", 150, 190, 240},
                              {"snow", 240, 245, 250}, {"obsidian", 28, 22, 42}};
constexpr Named kColors[] = {{"light_blue", 100, 160, 225}, {"light_gray", 160, 160, 160}, {"silver", 160, 160, 160},
                             {"white", 235, 235, 235}, {"orange", 235, 140, 50}, {"magenta", 190, 80, 190},
                             {"yellow", 235, 215, 70}, {"lime", 130, 200, 50}, {"pink", 240, 150, 180},
                             {"gray", 90, 90, 96}, {"cyan", 40, 150, 160}, {"purple", 130, 60, 170}, {"blue", 55, 70, 170},
                             {"brown", 115, 75, 45}, {"green", 80, 110, 50}, {"red", 170, 50, 45}, {"black", 30, 30, 36}};
constexpr Named kMaterials[] = {
    {"dark_oak", 70, 50, 30}, {"spruce", 110, 80, 50}, {"birch", 210, 195, 140}, {"jungle", 160, 115, 80},
    {"acacia", 175, 95, 55}, {"mangrove", 115, 50, 50}, {"cherry", 230, 170, 175}, {"bamboo", 200, 190, 80},
    {"crimson", 130, 50, 80}, {"warped", 40, 130, 120}, {"oak", 170, 130, 80}, {"planks", 170, 130, 80}, {"log", 105, 80, 50},
    {"wood", 105, 80, 50}, {"sandstone", 215, 195, 135}, {"sand", 225, 210, 150}, {"dirt", 130, 95, 65}, {"podzol", 110, 80, 50},
    {"farmland", 110, 75, 50}, {"gravel", 135, 130, 128}, {"cobblestone", 125, 125, 125}, {"stone_brick", 120, 120, 120},
    {"granite", 150, 105, 90}, {"diorite", 190, 190, 190}, {"andesite", 135, 135, 135}, {"stone", 128, 128, 128},
    {"nether_brick", 60, 30, 35}, {"netherrack", 110, 50, 50}, {"brick", 150, 90, 75}, {"quartz", 235, 230, 225},
    {"prismarine", 90, 160, 150}, {"terracotta", 160, 95, 70}, {"iron", 200, 200, 200}, {"gold", 240, 210, 70},
    {"diamond", 90, 220, 210}, {"emerald", 60, 190, 90}, {"copper", 190, 110, 80}, {"glass", 185, 220, 230},
    {"bookshelf", 140, 105, 65}, {"hay", 200, 170, 40}, {"pumpkin", 215, 130, 30}, {"melon", 120, 170, 50}};

bool has(const std::string &name, const char *word) { return name.find(word) != std::string::npos; }

std::array<float, 3> colorOf(const std::string &fullName) {
  const std::string name = fullName.rfind("minecraft:", 0) == 0 ? fullName.substr(10) : fullName;
  for (const auto *table : {kSpecial, kColors, kMaterials}) {
    const size_t n = table == kSpecial ? std::size(kSpecial) : table == kColors ? std::size(kColors) : std::size(kMaterials);
    for (size_t i = 0; i < n; ++i)
      if (has(name, table[i].word)) return {table[i].r / 255.0f, table[i].g / 255.0f, table[i].b / 255.0f};
  }
  std::array<float, 3> t;
  blockTint(fullName, t[0], t[1], t[2]);
  return t;
}

}  // namespace

Image render(const Structure &s, const Options &opt) {
  Image img;
  img.w = img.h = std::clamp(opt.size, 16, 1024);
  img.rgba.assign(static_cast<size_t>(img.w) * img.h * 4, 0);
  if (s.volume() == 0 || s.layers[0].size() != s.volume()) return img;

  // The hologram's view without its layer limit: the limit is applied below, so the lower layers can be shown dimmed.
  View all = opt.view;
  all.layers = View::Layers::All;
  const auto size = viewSize(s, all);
  const int dims[3] = {size[0], size[1], size[2]};
  const bool single = opt.view.layers == View::Layers::Single, limited = opt.view.layers != View::Layers::All;
  const int layer = opt.view.layer;

  // Per palette entry: its tint.
  std::vector<std::array<float, 3>> tint(s.palette.size());
  for (size_t k = 0; k < tint.size(); ++k) tint[k] = colorOf(s.palette[k].name);

  // Isometric camera: seen from `azimuth` quarter turns around, 35.264 degrees above the horizon.
  const double phi = (opt.azimuth % 4 + 0.5) * M_PI / 2, theta = std::atan(1.0 / std::sqrt(2.0));
  const Vec toCam = {std::cos(theta) * std::sin(phi), std::sin(theta), std::cos(theta) * std::cos(phi)};
  const Vec dir = toCam * -1;
  Vec right = norm(cross({0, 1, 0}, toCam)), up = cross(toCam, right);
  // `right` x `up` must point at the camera for the picture not to be mirrored.
  if (dot(cross(right, up), toCam) < 0) right = right * -1;

  // Fit: the box's corners projected on the picture plane.
  const Vec center = {dims[0] / 2.0, dims[1] / 2.0, dims[2] / 2.0};
  double minU = 1e30, maxU = -1e30, minV = 1e30, maxV = -1e30;
  for (int c = 0; c < 8; ++c) {
    const Vec p = {(c & 1 ? dims[0] : 0) - center.x, (c & 2 ? dims[1] : 0) - center.y, (c & 4 ? dims[2] : 0) - center.z};
    minU = std::min(minU, dot(p, right)), maxU = std::max(maxU, dot(p, right));
    minV = std::min(minV, dot(p, up)), maxV = std::max(maxV, dot(p, up));
  }
  const double extent = std::max(maxU - minU, maxV - minV);
  const double scale = img.w * 0.94 / std::max(extent, 1e-6);  // pixels per block
  const double midU = (minU + maxU) / 2, midV = (minV + maxV) / 2;
  const double far = std::sqrt(double(dims[0]) * dims[0] + double(dims[1]) * dims[1] + double(dims[2]) * dims[2]) + 2;

  // 2x2 samples per pixel while the structure is small enough for that to stay quick.
  const int ss = static_cast<double>(dims[0]) * dims[1] * dims[2] < 1.5e6 ? 2 : 1;
  const double edgeAt = scale >= 7 ? 0.07 : 0;  // dark seams between blocks only where a block is big enough to show them

  const int maxSteps = dims[0] + dims[1] + dims[2] + 4;
  for (int py = 0; py < img.h; ++py)
    for (int px = 0; px < img.w; ++px) {
      double acc[3] = {0, 0, 0};
      int hits = 0;
      for (int sy = 0; sy < ss; ++sy)
        for (int sx = 0; sx < ss; ++sx) {
          const double u = (px + (sx + 0.5) / ss - img.w / 2.0) / scale + midU;
          const double v = (img.h / 2.0 - (py + (sy + 0.5) / ss)) / scale + midV;
          const Vec o = center + right * u + up * v + toCam * far;
          // Slab test against the box [0, dims].
          const double od[3] = {o.x, o.y, o.z}, dd[3] = {dir.x, dir.y, dir.z};
          double t0 = 0, t1 = 1e30;
          int entry = -1;
          bool miss = false;
          for (int a = 0; a < 3 && !miss; ++a) {
            if (std::fabs(dd[a]) < 1e-12) {
              miss = od[a] < 0 || od[a] > dims[a];
              continue;
            }
            double ta = (0 - od[a]) / dd[a], tb = (dims[a] - od[a]) / dd[a];
            if (ta > tb) std::swap(ta, tb);
            if (ta > t0) t0 = ta, entry = a;
            t1 = std::min(t1, tb);
            miss = t0 > t1;
          }
          if (miss) continue;
          // Amanatides-Woo walk through the voxels.
          double p[3];
          int cell[3], step[3];
          double tMax[3], tDelta[3];
          for (int a = 0; a < 3; ++a) {
            p[a] = od[a] + dd[a] * (t0 + 1e-7);
            cell[a] = std::clamp(static_cast<int>(std::floor(p[a])), 0, dims[a] - 1);
            step[a] = dd[a] > 0 ? 1 : -1;
            tDelta[a] = std::fabs(dd[a]) < 1e-12 ? 1e30 : std::fabs(1.0 / dd[a]);
            const double next = dd[a] > 0 ? cell[a] + 1 : cell[a];
            tMax[a] = std::fabs(dd[a]) < 1e-12 ? 1e30 : t0 + (next - (od[a] + dd[a] * t0)) / dd[a];
            if (tMax[a] < t0) tMax[a] = t0 + tDelta[a];
          }
          int face = entry < 0 ? 1 : entry;
          double hitT = t0;
          for (int i = 0; i < maxSteps; ++i) {
            if (!(limited && cell[1] > layer)) {
              const int32_t idx = expectedAt(s, {0, 0, 0}, all, {cell[0], cell[1], cell[2]});
              if (idx >= 0) {
                double shade = kShade[face];
                if (single && cell[1] < layer) shade *= 0.45;  // below the shown layer: dimmed
                double c[3] = {tint[idx][0] * shade, tint[idx][1] * shade, tint[idx][2] * shade};
                if (single && cell[1] < layer)
                  for (double &ch : c) ch = ch * 0.6 + 0.12;  // and a little greyer
                if (edgeAt > 0) {  // seams: how close the hit is to an edge of its face
                  const double hp[3] = {od[0] + dd[0] * hitT, od[1] + dd[1] * hitT, od[2] + dd[2] * hitT};
                  for (int a = 0; a < 3; ++a) {
                    if (a == face) continue;
                    const double f = hp[a] - std::floor(hp[a]);
                    if (f < edgeAt || f > 1 - edgeAt) {
                      for (double &ch : c) ch *= 0.78;
                      break;
                    }
                  }
                }
                for (int a = 0; a < 3; ++a) acc[a] += c[a];
                ++hits;
                break;
              }
            }
            const int axis = tMax[0] < tMax[1] ? (tMax[0] < tMax[2] ? 0 : 2) : (tMax[1] < tMax[2] ? 1 : 2);
            hitT = tMax[axis];
            cell[axis] += step[axis];
            if (cell[axis] < 0 || cell[axis] >= dims[axis]) break;
            tMax[axis] += tDelta[axis];
            face = axis;
          }
        }
      if (!hits) continue;
      uint8_t *out = &img.rgba[(static_cast<size_t>(py) * img.w + px) * 4];
      for (int a = 0; a < 3; ++a) out[a] = static_cast<uint8_t>(std::clamp(acc[a] / hits, 0.0, 1.0) * 255 + 0.5);
      out[3] = static_cast<uint8_t>(255 * hits / (ss * ss));
    }
  return img;
}

}  // namespace bematica::preview
