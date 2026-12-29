#pragma once
#include <memory>
#include <string>

#include "core/http.hpp"

namespace sakuya {

/** Everything a request or job needs, short of the network: folders, images, database, caches. */
void openApp(const char* program);

/** Health, sign-in and the web UI, with the checks every request goes through. */
void setUpRouter(Router& router);

/** One HTTP server. */
class Server {
 public:
  Server();
  ~Server();
  Router router;
  /** Takes the port, 0 for any free one. Throws when it can't. */
  int bind(const std::string& host, int port);
  /** Answers requests until `stop`. */
  void run();
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sakuya
