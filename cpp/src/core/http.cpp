#include "core/http.hpp"

#include <httplib.h>

#include <condition_variable>
#include <fstream>
#include <mutex>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/unicode.hpp"
#include "core/validate.hpp"

namespace sakuya {
namespace {

constexpr std::size_t JSON_LIMIT = 2 * 1024 * 1024;
/** Up to this size a file is read whole, which costs less than sending it in pieces. */
constexpr i64 WHOLE_FILE = 256 * 1024;

std::string uploadTempDir;

std::string decodeSegment(std::string_view s) {
  std::string out;
  auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  for (std::size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%') {
      const int a = i + 2 < s.size() ? hex(s[i + 1]) : -1;
      const int b = i + 2 < s.size() ? hex(s[i + 2]) : -1;
      if (a < 0 || b < 0) throw HttpError(400, "Failed to decode the address");
      out += static_cast<char>(a << 4 | b);
      i += 2;
    } else {
      out += s[i];
    }
  }
  return out;
}

std::vector<std::string> pathParts(std::string_view target) {
  target = target.substr(0, target.find_first_of("?#"));
  while (!target.empty() && target.back() == '/') target.remove_suffix(1);
  std::vector<std::string> parts;
  if (target.empty()) return parts;
  target.remove_prefix(target[0] == '/');
  for (const auto& part : split(target, '/')) parts.push_back(decodeSegment(part));
  return parts;
}

/** A file to read from several places at once. */
class OpenFile {
 public:
  explicit OpenFile(const std::string& path) {
#ifdef _WIN32
    in_.open(P(path), std::ios::binary);
#else
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
#endif
  }
  ~OpenFile() {
#ifndef _WIN32
    if (fd_ >= 0) ::close(fd_);
#endif
  }
#ifdef _WIN32
  bool ok() const { return in_.is_open(); }
  i64 read(char* to, std::size_t n, i64 at) {
    in_.clear();
    in_.seekg(at);
    in_.read(to, static_cast<std::streamsize>(n));
    return in_.gcount();
  }
  std::ifstream in_;
#else
  bool ok() const { return fd_ >= 0; }
  i64 read(char* to, std::size_t n, i64 at) const { return ::pread(fd_, to, n, at); }
  int fd_ = -1;
#endif
};

std::string httpDate(i64 ms) {
  const time_t t = static_cast<time_t>(ms / 1000);
  tm parts{};
#ifdef _WIN32
  gmtime_s(&parts, &t);
#else
  gmtime_r(&t, &parts);
#endif
  static const char* DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char buf[64];
  std::snprintf(buf, sizeof buf, "%s, %02d %s %04d %02d:%02d:%02d GMT", DAYS[parts.tm_wday], parts.tm_mday, MONTHS[parts.tm_mon],
                parts.tm_year + 1900, parts.tm_hour, parts.tm_min, parts.tm_sec);
  return buf;
}

std::string hexNumber(i64 n) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%llx", static_cast<unsigned long long>(n));
  return buf;
}

bool etagMatches(const std::string& header, const std::string& etag) {
  if (trim(header) == "*") return true;
  const std::string bare = etag.substr(2);  // without W/: only the opaque part is compared
  for (const auto& item : split(header, ',')) {
    const std::string tag = trim(item);
    if (tag == etag || tag == bare) return true;
  }
  return false;
}

void sendFile(httplib::Request& req, httplib::Response& res, const std::string& path, const std::string& cacheControl,
              const std::string& contentType) {
  const auto stat = statFile(path);
  auto file = std::make_shared<OpenFile>(path);
  if (!stat || stat->isDir || !file->ok()) {
    res.status = 404;
    res.headers.erase("Cache-Control");
    res.set_content(R"({"error":"Not found"})", "application/json; charset=utf-8");
    return;
  }
  // The same form the Bun server used, so what browsers have cached stays good.
  const std::string etag = "W/\"" + hexNumber(stat->size) + "-" + hexNumber(stat->mtimeMs) + "\"";
  const std::string modified = httpDate(stat->mtimeMs);
  res.set_header("Cache-Control", "private, " + cacheControl);
  res.set_header("ETag", etag);
  res.set_header("Last-Modified", modified);
  res.set_header("Accept-Ranges", "bytes");

  const std::string noneMatch = req.get_header_value("If-None-Match");
  const bool same = !noneMatch.empty() ? etagMatches(noneMatch, etag) : req.get_header_value("If-Modified-Since") == modified;
  if (same) {
    res.status = 304;
    return;
  }
  // The rest of a file that has changed since doesn't fit what the client already has.
  if (const std::string ifRange = req.get_header_value("If-Range"); !ifRange.empty() && ifRange != etag && ifRange != modified)
    req.ranges.clear();

  const std::string type = contentType.empty() ? mimeType(path) : contentType;
  if (stat->size <= WHOLE_FILE) {
    std::string body(static_cast<std::size_t>(stat->size), '\0');
    i64 got = 0;
    while (got < stat->size) {
      const i64 n = file->read(body.data() + got, static_cast<std::size_t>(stat->size - got), got);
      if (n <= 0) break;
      got += n;
    }
    body.resize(static_cast<std::size_t>(got));
    res.set_content(std::move(body), type);
    return;
  }
  res.set_content_provider(static_cast<std::size_t>(stat->size), type,
                           [file](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
                             thread_local std::vector<char> buf(256 * 1024);
                             const i64 n = file->read(buf.data(), std::min(buf.size(), length), static_cast<i64>(offset));
                             return n > 0 && sink.write(buf.data(), static_cast<std::size_t>(n));
                           });
}

bool isLoopback(std::string_view ip) { return startsWith(ip, "127.") || ip == "::1" || startsWith(ip, "::ffff:127."); }

}  // namespace

void setUploadTempDir(const std::string& dir) { uploadTempDir = dir; }

// --- Uploads -----------------------------------------------------------------------------------------

UploadedFile::UploadedFile(UploadedFile&& other) noexcept
    : field(std::move(other.field)), filename(std::move(other.filename)), tempPath(std::move(other.tempPath)), size(other.size) {
  other.tempPath.clear();
}
UploadedFile::~UploadedFile() {
  if (!tempPath.empty()) removeAll(tempPath);
}
void UploadedFile::moveTo(const std::string& path) {
  try {
    renameFile(tempPath, path);
  } catch (const std::filesystem::filesystem_error&) {
    // Another file system, such as a library folder on its own drive.
    std::filesystem::copy_file(P(tempPath), P(path), std::filesystem::copy_options::overwrite_existing);
    removeAll(tempPath);
  }
  tempPath.clear();
}

std::optional<std::string> Form::field(std::string_view name) const {
  for (const auto& [key, value] : fields)
    if (key == name) return value;
  return std::nullopt;
}
UploadedFile* Form::file(std::string_view name) {
  for (auto& f : files)
    if (f.field == name) return &f;
  return nullptr;
}

Form Request::form() {
  if (!reader_ || !raw_.is_multipart_form_data()) throw HttpError(400, "Expected a multipart form");
  Form form;
  Unlocked reading;
  std::ofstream out;
  std::string* text = nullptr;
  bool failed = false;
  auto finish = [&] {
    if (!out.is_open()) return;
    out.close();
    failed |= out.fail();
  };
  const bool ok = (*reader_)(
      [&](const httplib::FormData& part) {
        finish();
        if (!part.filename.empty() || part.headers.find("Content-Type") != part.headers.end()) {
          UploadedFile file;
          file.field = part.name;
          file.filename = part.filename;
          file.tempPath = joinPath(uploadTempDir, toHex(randomBytes(12)));
          out.open(P(file.tempPath), std::ios::binary);
          form.files.push_back(std::move(file));
          text = nullptr;
          return out.is_open();
        }
        form.fields.emplace_back(part.name, "");
        text = &form.fields.back().second;
        return true;
      },
      [&](const char* data, std::size_t n) {
        if (text) {
          text->append(data, n);
          return text->size() <= JSON_LIMIT;
        }
        out.write(data, static_cast<std::streamsize>(n));
        if (!form.files.empty()) form.files.back().size += static_cast<i64>(n);
        return static_cast<bool>(out);
      });
  finish();
  if (failed || (!ok && out.fail())) throw HttpError(507, "Could not store the upload: is the disk full?");
  if (!ok) throw HttpError(400, "The upload was cut short or isn't a valid form");
  return form;
}

void Request::saveBody(const std::string& path) {
  Unlocked reading;
  Finally discard([&] { removeAll(path); });
  std::ofstream out(P(path), std::ios::binary);
  const bool framed = raw_.has_header("Content-Length") || raw_.has_header("Transfer-Encoding");
  const bool ok = !reader_ || !framed || (*reader_)([&](const char* data, std::size_t n) {
    return static_cast<bool>(out.write(data, static_cast<std::streamsize>(n)));
  });
  out.close();
  if (out.fail()) throw HttpError(507, "Could not store the upload: is the disk full?");
  if (!ok) throw HttpError(400, "The upload was cut short");
  discard.dismiss();
}

// --- Request -------------------------------------------------------------------------------------------

const std::string& Request::method() const { return raw_.method; }
std::string Request::path() const { return raw_.path; }

const std::string& Request::param(std::string_view name) const {
  for (const auto& [key, value] : params_)
    if (key == name) return value;
  throw std::logic_error("no route parameter " + std::string(name));
}

i64 Request::id(std::string_view name) const {
  const auto n = parseNumber(param(name));
  if (!n || *n != std::floor(*n) || *n < 0 || *n > 9007199254740991.0) throw HttpError(400, "Invalid id");
  return static_cast<i64>(*n);
}

std::optional<std::string> Request::query(std::string_view name) const {
  const auto it = raw_.params.find(std::string(name));
  return it == raw_.params.end() ? std::nullopt : std::optional(it->second);
}

std::vector<std::string> Request::queryAll(std::string_view name) const {
  std::vector<std::string> out;
  const auto [from, to] = raw_.params.equal_range(std::string(name));
  for (auto it = from; it != to; ++it) out.push_back(validUtf8(it->second));
  return out;
}

Json Request::queryObject() const {
  Json out = Json::object();
  for (const auto& [key, value] : raw_.params)
    if (!out.contains(key)) out[key] = validUtf8(value);
  return out;
}

std::string Request::header(const char* name) const { return raw_.get_header_value(name); }

std::string Request::ip() const {
  std::string ip = raw_.remote_addr;
  if (!isLoopback(ip)) return ip;
  // The Vite server and any reverse proxy here connect from loopback: the address nearest to us that
  // isn't this machine is the client.
  const auto hops = split(header("X-Forwarded-For"), ',');
  for (auto it = hops.rbegin(); it != hops.rend(); ++it) {
    const std::string hop = trim(*it);
    if (hop.empty()) continue;
    ip = hop;
    if (!isLoopback(hop)) break;
  }
  return ip;
}

const Json& Request::body() {
  if (body_) return *body_;
  body_ = Json::object();
  const bool framed = raw_.has_header("Content-Length") || raw_.has_header("Transfer-Encoding");
  if (!reader_ || !framed || !contains(asciiLower(header("Content-Type")), "application/json")) return *body_;
  std::string text;
  bool tooLarge = false;
  bool ok;
  {
    Unlocked reading;
    ok = (*reader_)([&](const char* data, std::size_t n) {
      tooLarge = text.size() + n > JSON_LIMIT;
      if (!tooLarge) text.append(data, n);
      return !tooLarge;
    });
  }
  if (tooLarge) throw HttpError(413, "request entity too large");
  if (!ok) throw HttpError(400, "The request was cut short");
  if (trim(text).empty()) return *body_;
  try {
    body_ = Json::parse(validUtf8(text));
  } catch (const Json::exception&) {
    throw HttpError(400, "The request is not valid JSON");
  }
  if (!body_->is_object() && !body_->is_array()) throw HttpError(400, "The request is not valid JSON");
  return *body_;
}

// --- Response ------------------------------------------------------------------------------------------

Response& Response::status(int code) {
  raw_.status = code;
  return *this;
}
Response& Response::header(const char* name, const std::string& value) {
  raw_.headers.erase(name);
  raw_.set_header(name, value);
  return *this;
}
void Response::json(const Json& value) { send("application/json; charset=utf-8", dump(value)); }
void Response::error(int code, const std::string& message) { status(code).json({{"error", message}}); }
void Response::send(const std::string& contentType, std::string body) { raw_.set_content(std::move(body), contentType); }
void Response::end(int code) {
  raw_.status = code;
  raw_.body.clear();
}
void Response::file(const std::string& path, const std::string& cacheControl, const std::string& contentType) {
  file_ = File{path, cacheControl, contentType};
}

// --- Server-sent events -----------------------------------------------------------------------------

struct EventStream::State {
  std::mutex mutex;
  std::condition_variable changed;
  std::string pending;
  bool closed = false;
  std::vector<std::function<void()>> cleanups;
};

void EventStream::send(const Json& event) {
  std::string text = "data: ";
  dumpTo(text, event);
  text += "\n\n";
  std::lock_guard guard(state_->mutex);
  if (state_->closed) return;
  // A client this far behind has stopped reading; it reconnects and starts from a fresh snapshot.
  if (state_->pending.size() > 16 * 1024 * 1024) state_->closed = true;
  else state_->pending += text;
  state_->changed.notify_one();
}

void EventStream::onClose(std::function<void()> fn) { state_->cleanups.push_back(std::move(fn)); }

EventStream Response::events() {
  auto state = std::make_shared<EventStream::State>();
  header("Cache-Control", "no-cache");
  // nginx would otherwise hold events back until it has a buffer full.
  header("X-Accel-Buffering", "no");
  raw_.status = 200;
  raw_.set_chunked_content_provider(
      "text/event-stream",
      [state, idle = 0](std::size_t, httplib::DataSink& sink) mutable {
        std::string text;
        {
          std::unique_lock guard(state->mutex);
          state->changed.wait_for(guard, std::chrono::seconds(1), [&] { return state->closed || !state->pending.empty(); });
          if (state->closed) return false;
          text.swap(state->pending);
        }
        if (text.empty()) {
          if (!sink.is_writable()) return false;
          if (++idle < 25) return true;
          text = ": ping\n\n";
        }
        idle = 0;
        return sink.write(text.data(), text.size());
      },
      [state](bool) {
        {
          std::lock_guard guard(state->mutex);
          state->closed = true;
        }
        Locked lock;
        for (const auto& fn : state->cleanups) fn();
        state->cleanups.clear();
      });
  return EventStream(state);
}

// --- Router ---------------------------------------------------------------------------------------------

void Router::add(const char* method, std::string pattern, Handler fn, RouteOptions options) {
  routes_.push_back({method, split(std::string_view(pattern).substr(1), '/'), std::move(fn), options});
}

const Router::Route* Router::find(const std::string& method, const std::vector<std::string>& parts, bool& otherMethod) const {
  for (const auto& route : routes_) {
    if (route.parts.size() != parts.size()) continue;
    bool match = true;
    for (std::size_t i = 0; match && i < parts.size(); i++) match = route.parts[i][0] == ':' ? !parts[i].empty() : route.parts[i] == parts[i];
    if (!match) continue;
    if (route.method == method) return &route;
    otherMethod = true;
  }
  return nullptr;
}

void Router::handle(httplib::Request& raw, httplib::Response& rawRes, const httplib::ContentReader* reader) const {
  Request req(raw, reader);
  Response res(rawRes);
  try {
    const bool reads = raw.method == "GET" || raw.method == "HEAD" || raw.method == "OPTIONS";
    if (!reads && refuseWrite && refuseWrite(req)) return res.error(403, "Refused a request from another website");
    const auto parts = pathParts(raw.target);
    if (parts.empty() || parts[0] != "api") {
      if (reads && fallback && fallback(req, res)) return;
      return res.error(404, "Not found");
    }
    bool otherMethod = false;
    const Route* route = find(raw.method == "HEAD" ? "GET" : raw.method, parts, otherMethod);
    {
      Locked lock;
      if (!(route && route->options.open) && allowed && !allowed(req)) return res.error(401, "Unauthorized");
      if (!route) return res.error(otherMethod ? 405 : 404, "Not found");
      for (std::size_t i = 0; i < parts.size(); i++)
        if (route->parts[i][0] == ':') req.params_.emplace_back(std::string_view(route->parts[i]).substr(1), parts[i]);
      rawRes.status = 200;
      route->fn(req, res);
    }
    if (res.file_) sendFile(raw, rawRes, res.file_->path, res.file_->cacheControl, res.file_->contentType);
  } catch (const ValidationError& err) {
    res.status(400).json({{"error", err.what()}, {"issues", err.issues}});
  } catch (const HttpError& err) {
    if (err.status >= 500) logError(raw.method + " " + raw.path + ": " + err.what());
    res.error(err.status, err.what());
  } catch (const std::exception& err) {
    logError(raw.method + " " + raw.path + ": " + err.what());
    res.error(500, err.what());
  }
}

void Router::attach(httplib::Server& server) {
  server.set_pre_routing_handler([this](const httplib::Request& req, httplib::Response& res) {
    if (req.method != "GET" && req.method != "HEAD") return httplib::Server::HandlerResponse::Unhandled;
    // The library only hands out a const one, but it is ours for the length of the request.
    handle(const_cast<httplib::Request&>(req), res, nullptr);
    return httplib::Server::HandlerResponse::Handled;
  });
  const auto withBody = [this](const httplib::Request& req, httplib::Response& res, const httplib::ContentReader& reader) {
    handle(const_cast<httplib::Request&>(req), res, &reader);
  };
  server.Post("/.*", withBody);
  server.Put("/.*", withBody);
  server.Patch("/.*", withBody);
  server.Delete("/.*", withBody);
}

// --- Helpers ----------------------------------------------------------------------------------------------

std::string mimeType(std::string_view path) {
  static const std::unordered_map<std::string_view, const char*> TYPES = {
      {".jpg", "image/jpeg"},   {".jpeg", "image/jpeg"},      {".png", "image/png"},        {".webp", "image/webp"},
      {".gif", "image/gif"},    {".avif", "image/avif"},      {".bmp", "image/bmp"},        {".tiff", "image/tiff"},
      {".tif", "image/tiff"},   {".svg", "image/svg+xml"},    {".ico", "image/x-icon"},     {".mp4", "video/mp4"},
      {".m4v", "video/x-m4v"},  {".webm", "video/webm"},      {".mkv", "video/x-matroska"}, {".mov", "video/quicktime"},
      {".avi", "video/x-msvideo"}, {".ts", "video/mp2t"},     {".wmv", "video/x-ms-wmv"},   {".html", "text/html; charset=utf-8"},
      {".js", "text/javascript; charset=utf-8"},              {".css", "text/css; charset=utf-8"},
      {".json", "application/json; charset=utf-8"},           {".webmanifest", "application/manifest+json"},
      {".txt", "text/plain; charset=utf-8"},                  {".woff2", "font/woff2"},     {".woff", "font/woff"},
      {".map", "application/json"}};
  const auto it = TYPES.find(lowerExt(path));
  return it == TYPES.end() ? "application/octet-stream" : it->second;
}

std::string encodeCursor(const Json& parts) { return base64UrlEncode(dump(parts)); }

Json decodeCursor(const std::string& cursor) {
  const auto text = base64UrlDecode(cursor);
  Json parts = text ? Json::parse(*text, nullptr, false) : Json();
  bool ok = parts.is_array();
  if (ok)
    for (const auto& part : parts) ok &= part.is_null() || part.is_string() || part.is_number();
  if (!ok) throw HttpError(400, "Invalid cursor");
  return parts;
}

std::string sanitizeFilename(std::string_view name) {
  // Letters and digits of any script stay: "東京.png" used to be stored, and searched, as "_.png".
  std::string valid = validUtf8(name);
  // A browser on another system may have sent its own separator.
  if (const auto slash = valid.find_last_of("/\\"); slash != std::string::npos) valid = valid.substr(slash + 1);
  std::vector<std::string> chars;
  bool inBad = false;
  eachChar(valid, [&](char32_t c, std::string_view bytes) {
    const bool good = isWordChar(c) || (c < 128 && c && std::strchr("_.-()[] ", static_cast<int>(c)));
    if (good) chars.emplace_back(bytes);
    else if (!inBad) chars.emplace_back("_");
    inBad = !good;
  });
  // File systems stop at 255 bytes, a CJK letter takes three, and callers put a prefix in front.
  std::size_t size = 0;
  std::size_t from = chars.size();
  while (from > 0 && size + chars[from - 1].size() <= 180) size += chars[--from].size();
  std::string out;
  for (; from < chars.size(); from++) out += chars[from];
  return out;
}

std::string localUrl(std::string host, int port) {
  if (host == "0.0.0.0" || host == "::") host = "localhost";
  if (contains(host, ":")) host = "[" + host + "]";
  return "http://" + host + ":" + std::to_string(port);
}

}  // namespace sakuya
