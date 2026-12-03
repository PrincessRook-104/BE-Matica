#include "preview.hpp"

#include "library.hpp"
#include "litematic.hpp"
#include "mcstructure.hpp"

#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using namespace bematica;

static void putU32(std::vector<uint8_t> &v, uint32_t x) { for (int i = 3; i >= 0; --i) v.push_back(static_cast<uint8_t>(x >> (8 * i))); }
static void chunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data) {
  putU32(png, static_cast<uint32_t>(data.size()));
  std::vector<uint8_t> body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  png.insert(png.end(), body.begin(), body.end());
  putU32(png, static_cast<uint32_t>(crc32(0, body.data(), static_cast<uInt>(body.size()))));
}
// Debug only: the picture as a PNG (over a grey background so transparency shows).
static void writePng(const preview::Image &img, const char *path) {
  std::vector<uint8_t> raw;
  for (int y = 0; y < img.h; ++y) {
    raw.push_back(0);
    for (int x = 0; x < img.w; ++x) {
      const uint8_t *p = &img.rgba[(static_cast<size_t>(y) * img.w + x) * 4];
      for (int c = 0; c < 3; ++c) raw.push_back(static_cast<uint8_t>((p[c] * p[3] + 40 * (255 - p[3])) / 255));
    }
  }
  uLongf n = compressBound(static_cast<uLong>(raw.size()));
  std::vector<uint8_t> z(n);
  compress(z.data(), &n, raw.data(), static_cast<uLong>(raw.size()));
  z.resize(n);
  std::vector<uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}, ihdr;
  putU32(ihdr, img.w), putU32(ihdr, img.h);
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
  chunk(png, "IHDR", ihdr), chunk(png, "IDAT", z), chunk(png, "IEND", {});
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
}

static size_t opaque(const preview::Image &i) {
  size_t n = 0;
  for (size_t k = 3; k < i.rgba.size(); k += 4) n += i.rgba[k] > 0;
  return n;
}

int main(int argc, char **argv) {
  // A 4x3x4 box of one block, with the top layer missing in one corner.
  Structure s;
  s.size = {4, 3, 4};
  s.palette.push_back({"minecraft:stone", {}});
  s.layers[0].assign(s.volume(), 0);
  s.layers[1].assign(s.volume(), -1);
  preview::Options opt;
  opt.size = 96;
  const auto full = preview::render(s, opt);
  CHECK(full.w == 96 && full.h == 96 && full.rgba.size() == 96u * 96 * 4);
  CHECK(opaque(full) > 96u * 96 / 5);                 // a solid box fills a good part of the picture
  CHECK(full.rgba[3] == 0);                            // the corner stays empty
  CHECK(full.rgba[(48 * 96 + 48) * 4 + 3] == 255);     // the middle is solid
  // Showing only layer 0 hides the two layers above it, so less is drawn.
  opt.view.layers = View::Layers::Single, opt.view.layer = 0;
  CHECK(opaque(preview::render(s, opt)) < opaque(full));
  // Every corner gives a picture, and an empty structure gives a blank one.
  for (int az = 0; az < 4; ++az) {
    preview::Options o;
    o.size = 64, o.azimuth = az;
    CHECK(opaque(preview::render(s, o)) > 500);
  }
  Structure empty;
  CHECK(opaque(preview::render(empty, {})) == 0);

  // Debug pictures: preview_test <out dir> [structure files...]
  if (argc > 1) {
    std::string dir = argv[1];
    writePng(preview::render(s, {.size = 192}), (dir + "/box.png").c_str());
    for (int i = 2; i < argc; ++i) {
      std::ifstream in(argv[i], std::ios::binary);
      std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      Structure t;
      std::string err;
      LitematicInfo info;
      const bool ok = std::strstr(argv[i], ".litematic") ? loadLitematic(data, t, info, err) : loadMcstructure(data, t, err);
      std::printf("%s: %s %dx%dx%d\n", argv[i], ok ? "ok" : err.c_str(), t.size[0], t.size[1], t.size[2]);
      if (!ok) continue;
      for (int az = 0; az < 2; ++az) {
        preview::Options o;
        o.size = 256, o.azimuth = az;
        writePng(preview::render(t, o), (dir + "/s" + std::to_string(i) + "_" + std::to_string(az) + ".png").c_str());
      }
      preview::Options o;
      o.size = 256;
      o.view.layers = View::Layers::Single, o.view.layer = t.size[1] / 2;
      writePng(preview::render(t, o), (dir + "/s" + std::to_string(i) + "_layer.png").c_str());
    }
  }
  if (!failures) std::puts("preview_test OK");
  return failures ? 1 : 0;
}
