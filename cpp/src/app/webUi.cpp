#include "app/webUi.hpp"

#include <string_view>
#include <unordered_map>

#include "core/http.hpp"

namespace sakuya {

static const WebAsset* find(std::string_view path) {
  static const auto byPath = [] {
    std::unordered_map<std::string_view, const WebAsset*> all;
    for (std::size_t i = 0; i < WEB_ASSET_COUNT; i++) all[WEB_ASSETS[i].path] = &WEB_ASSETS[i];
    return all;
  }();
  const auto it = byPath.find(path);
  return it == byPath.end() ? nullptr : it->second;
}

bool serveWebUi(Request& req, Response& res) {
  if (!WEB_ASSET_COUNT) return false;
  std::string path = req.path();
  const bool hashed = startsWith(path, "/assets/");
  const WebAsset* asset = endsWith(path, ".gz") ? nullptr : find(path);
  if (!asset) {
    // Not index.html: the browser would run a missing chunk's HTML as a script.
    if (hashed) {
      res.end(404);
      return true;
    }
    path = "/index.html";
    asset = find(path);
    if (!asset) return false;
  }
  // Vite puts a content hash in every name under assets/, so a browser never has to ask twice.
  res.header("Cache-Control", hashed ? "public, max-age=31536000, immutable" : "public, max-age=0");
  if (const WebAsset* packed = find(path + ".gz")) {
    res.header("Vary", "Accept-Encoding");
    if (contains(req.header("Accept-Encoding"), "gzip")) {
      asset = packed;
      res.header("Content-Encoding", "gzip");
    }
  }
  if (!hashed) {
    const std::string etag = "\"" + std::to_string(std::hash<std::string_view>{}({asset->data, asset->size})) + "\"";
    res.header("ETag", etag);
    if (req.header("If-None-Match") == etag) {
      res.end(304);
      return true;
    }
  }
  res.status(200).send(mimeType(path), std::string(asset->data, asset->size));
  return true;
}

}  // namespace sakuya
