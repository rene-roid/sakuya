#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

namespace httplib {
struct Request;
struct Response;
class ContentReader;
class Server;
}  // namespace httplib

namespace sakuya {

/** A file from a multipart form, already on disk in the data folder. Deleted at the end unless moved. */
struct UploadedFile {
  std::string field;
  /** As sent by the client: never use it as a path without `sanitizeFilename`. */
  std::string filename;
  std::string tempPath;
  i64 size = 0;

  UploadedFile() = default;
  UploadedFile(UploadedFile&&) noexcept;
  ~UploadedFile();
  /** Put it at `path`, replacing what is there. */
  void moveTo(const std::string& path);
};

struct Form {
  std::vector<std::pair<std::string, std::string>> fields;
  std::vector<UploadedFile> files;
  std::optional<std::string> field(std::string_view name) const;
  UploadedFile* file(std::string_view name);
};

class Request {
 public:
  Request(httplib::Request& raw, const httplib::ContentReader* reader) : raw_(raw), reader_(reader) {}

  const std::string& method() const;
  /** Decoded; "/api/media/12". */
  std::string path() const;
  /** The `:name` part of the route, decoded. */
  const std::string& param(std::string_view name) const;
  /** A whole number of at least 0, or a 400. */
  i64 id(std::string_view name = "id") const;
  std::optional<std::string> query(std::string_view name) const;
  /** Every value of a parameter that can be given more than once. */
  std::vector<std::string> queryAll(std::string_view name) const;
  /** Every query parameter, as an object of strings for `Input`. */
  Json queryObject() const;
  std::string header(const char* name) const;
  /** The client's address, from the proxy in front when that runs on this machine. */
  std::string ip() const;

  /** The JSON body; an empty object when there is none. A 400 when it isn't valid. */
  const Json& body();
  /** The multipart body. Reads it all, with the app lock released. */
  Form form();
  /** The body as it is, into a file at `path`, with the app lock released. Nothing is left there when it fails. */
  void saveBody(const std::string& path);

  httplib::Request& raw() { return raw_; }
  const httplib::Request& raw() const { return raw_; }

 private:
  friend class Router;
  httplib::Request& raw_;
  const httplib::ContentReader* reader_;
  std::vector<std::pair<std::string_view, std::string>> params_;
  std::optional<Json> body_;
};

/** An open server-sent event stream. */
class EventStream {
 public:
  void send(const Json& event);
  /** Runs once, with the app lock held, when the client is gone. */
  void onClose(std::function<void()> fn);

  struct State;
  explicit EventStream(std::shared_ptr<State> state) : state_(std::move(state)) {}

 private:
  std::shared_ptr<State> state_;
};

class Response {
 public:
  explicit Response(httplib::Response& raw) : raw_(raw) {}

  Response& status(int code);
  Response& header(const char* name, const std::string& value);
  void json(const Json& value);
  /** `{ "error": message }` */
  void error(int code, const std::string& message);
  void send(const std::string& contentType, std::string body);
  /** Nothing but the status. */
  void end(int code);
  /**
   * A file, with ranges, ETag and conditional requests. Sent after the handler returns, without the
   * app lock. For the browser's own cache only: everything under /api is behind the login, so a shared
   * cache in front of the server must not keep a copy. A missing file is a 404.
   */
  void file(const std::string& path, const std::string& cacheControl, const std::string& contentType = "");
  EventStream events();

  httplib::Response& raw() { return raw_; }

 private:
  friend class Router;
  struct File {
    std::string path, cacheControl, contentType;
  };
  httplib::Response& raw_;
  std::optional<File> file_;
};

using Handler = std::function<void(Request&, Response&)>;

struct RouteOptions {
  /** Reachable without logging in. */
  bool open = false;
};

/** Handlers run holding the app lock. The first registered match wins. */
class Router {
 public:
  void get(std::string pattern, Handler fn, RouteOptions options = {}) { add("GET", std::move(pattern), std::move(fn), options); }
  void post(std::string pattern, Handler fn, RouteOptions options = {}) { add("POST", std::move(pattern), std::move(fn), options); }
  void patch(std::string pattern, Handler fn, RouteOptions options = {}) { add("PATCH", std::move(pattern), std::move(fn), options); }
  void put(std::string pattern, Handler fn, RouteOptions options = {}) { add("PUT", std::move(pattern), std::move(fn), options); }
  void del(std::string pattern, Handler fn, RouteOptions options = {}) { add("DELETE", std::move(pattern), std::move(fn), options); }

  /** Asked before every write; true refuses it with a 403. */
  std::function<bool(const Request&)> refuseWrite;
  /** Asked for every route that isn't open; false is a 401. */
  std::function<bool(const Request&)> allowed;
  /** Paths outside /api. False when it has nothing there. */
  std::function<bool(Request&, Response&)> fallback;

  void attach(httplib::Server& server);

 private:
  struct Route {
    std::string method;
    std::vector<std::string> parts;
    Handler fn;
    RouteOptions options;
  };
  void add(const char* method, std::string pattern, Handler fn, RouteOptions options);
  void handle(httplib::Request& raw, httplib::Response& res, const httplib::ContentReader* reader) const;
  const Route* find(const std::string& method, const std::vector<std::string>& parts, bool& otherMethod) const;
  std::vector<Route> routes_;
};

/** Where uploads wait until a handler moves them. Set once at startup. */
void setUploadTempDir(const std::string& dir);

std::string mimeType(std::string_view path);

/** Opaque page marker: the sort key and tiebreakers of the last row sent. */
std::string encodeCursor(const Json& parts);
/** What `encodeCursor` packed: an array of strings, numbers and nulls. Anything else is a 400. */
Json decodeCursor(const std::string& cursor);

/** A client's file name made safe to join onto a folder. */
std::string sanitizeFilename(std::string_view name);

/** Where this machine reaches a server bound to `host`. */
std::string localUrl(std::string host, int port);

}  // namespace sakuya
