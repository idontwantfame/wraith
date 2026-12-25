// Host stand-in for the header tools/web_assets.py generates.
#pragma once

#include <cstddef>
#include <cstdint>

namespace fogger::web {
struct Asset {
  const char* path;
  const char* contentType;
  const uint8_t* gzip;
  size_t gzipLen;
};
inline const uint8_t kPage[] = {'P', 'A', 'G', 'E'};
inline const Asset kAssets[] = {{"/app.js", "text/javascript", kPage, 4},
                                {"/index.html", "text/html", kPage, 4}};
constexpr size_t kAssetCount = 2;
}  // namespace fogger::web
