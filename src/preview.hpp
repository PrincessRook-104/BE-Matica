#pragma once

#include "mesh.hpp"

#include <cstdint>
#include <vector>

// Mini preview of a structure: an isometric picture of the blocks the hologram shows, drawn on the CPU as an RGBA image.
// Pure computation (no game or launcher calls), so it can run on a worker thread and in the host tests.
namespace bematica::preview {

struct Options {
  int size = 192;       // the picture is size x size pixels
  int azimuth = 0;      // which corner it is seen from: 0..3 (quarter turns around the structure)
  View view;            // the hologram's rotation, mirror and layer view
};

struct Image {
  int w = 0, h = 0;
  std::vector<uint8_t> rgba;  // straight (not premultiplied) alpha; empty where there is nothing
};

// Layers above the shown one are left out (Single / Up to layer); in Single the layers below are drawn dimmed so the
// shown one stands out. An empty structure gives an empty (fully transparent) image.
Image render(const Structure &s, const Options &opt);

}  // namespace bematica::preview
