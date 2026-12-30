#include "app/server.hpp"

#include <httplib.h>

#include <cerrno>
#include <cstring>

#include "app/auth.hpp"
#include "app/config.hpp"
#include "app/database.hpp"
#include "app/webUi.hpp"
#include "core/image.hpp"
#include "core/lock.hpp"
#include "core/paths.hpp"
#include "lib/idSets.hpp"
#include "services/tags.hpp"

namespace sakuya {
namespace {

/**
 * libvips' own number. With glibc's allocator more threads per picture mostly means more fragmented
 * memory; a limit in the config can only lower it.
 */
int imageThreads() {
#ifdef __GLIBC__
  const int own = 1;
#else
  const int own = availableCpus();
#endif
  return std::max(1, std::min(own, app().limits.imageThreads.value_or(own)));
}

}  // namespace

void openApp(const char* program) {
  initApp();
  initImages(program, imageThreads());
  Locked lock;
  openDatabase(app().dbPath);
  initChangeTracking();
  initTags();
  // Uploads a killed server was still receiving.
  removeAll(app().tempDir);
  makeDirs(app().tempDir);
  setUploadTempDir(app().tempDir);
}

void setUpRouter(Router& router) {
  router.refuseWrite = isCrossSite;
  router.allowed = isAuthed;
  router.fallback = serveWebUi;
  router.get("/api/health", [](Request&, Response& res) { res.json({{"ok", true}}); }, {.open = true});
  registerAuthRoutes(router);
}

struct Server::Impl {
  httplib::Server http;
};

Server::Server() : impl_(std::make_unique<Impl>()) {
  auto& http = impl_->http;
  // A browser keeps six connections open per tab and event streams stay open for hours. Waiting ones are
  // parked, so only those that ask for something use a thread.
  http.set_keep_alive_parking(true);
  http.set_keep_alive_timeout(75);
  http.set_keep_alive_max_count(1'000'000);
  http.new_task_queue = [] { return new httplib::ThreadPool(16, 512); };
  http.set_tcp_nodelay(true);
  http.set_payload_max_length(SIZE_MAX);  // the routes limit what they read; an upload has no limit
  http.set_read_timeout(120);
  http.set_write_timeout(120);
  http.set_socket_options([](socket_t socket) {
    // Not the library's default: SO_REUSEPORT would let a second Sakuya take the same port.
#ifdef _WIN32
    httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    httplib::set_socket_opt(socket, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
  });
}
Server::~Server() = default;

int Server::bind(const std::string& host, int port) {
  errno = 0;
  const int bound = port ? (impl_->http.bind_to_port(host, port) ? port : -1) : impl_->http.bind_to_any_port(host);
  if (bound > 0) return bound;
#ifdef _WIN32
  const int code = WSAGetLastError();
  const bool taken = code == WSAEADDRINUSE || code == WSAEACCES;
#else
  const int code = errno;
  const bool taken = code == EADDRINUSE;
#endif
  if (taken)
    throw std::runtime_error("Port " + std::to_string(port) + " is already in use. Is Sakuya already running? Stop it, or change server.port in " +
                             app().configFile + ".");
  throw std::runtime_error("Could not listen on " + host + ":" + std::to_string(port) + (code ? std::string(": ") + std::strerror(code) : ""));
}

void Server::run() {
  router.attach(impl_->http);
  impl_->http.listen_after_bind();
}
void Server::stop() { impl_->http.stop(); }

}  // namespace sakuya
