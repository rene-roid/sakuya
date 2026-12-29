#pragma once
#include <cstddef>

namespace sakuya {

class Request;
class Response;

/** A file of the built web UI, compiled in. "/assets/x.js.gz" is the compressed form of "/assets/x.js". */
struct WebAsset {
  const char* path;
  const char* data;
  std::size_t size;
};
extern const WebAsset WEB_ASSETS[];
extern const std::size_t WEB_ASSET_COUNT;

/**
 * Serves the web UI, public because the login screen is part of it. Every address that isn't a file gets
 * index.html, as the pages are routes inside the app. False when this build has no web UI in it.
 */
bool serveWebUi(Request& req, Response& res);

}  // namespace sakuya
