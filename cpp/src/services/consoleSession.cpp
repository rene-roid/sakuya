#include <memory>

#include "app/config.hpp"
#include "core/lock.hpp"
#include "core/process.hpp"
#include "services/downloads.hpp"

namespace sakuya {
namespace {

/** Kept of what a session printed, so that one left running for days can't fill the memory. */
constexpr std::size_t MAX_BUFFER = 200'000;

struct Session {
  std::shared_ptr<Child> child;
  /** Set while gallery-dl is being located, so a second start can't slip in before `child` is there. */
  bool starting = false;
  std::string command;
  i64 startedAt = 0;
  std::string buffer;
};
Session& session() {
  static Session& s = *new Session;
  return s;
}

/** A terminal shows what is typed by itself; a pipe doesn't, so there it is added here. */
constexpr bool IN_TERMINAL = OS == Os::Linux;

void append(const std::string& text) {
  Session& s = session();
  s.buffer += text;
  if (s.buffer.size() > MAX_BUFFER) s.buffer = tail(s.buffer, MAX_BUFFER);
  consoleDataEvents().emit(text);
}

std::string shellQuoted(const std::string& arg) { return "'" + replaceAll(arg, "'", "'\\''") + "'"; }

void follow(const std::shared_ptr<Child>& child) {
  for (std::string piece; !(piece = child->readOut()).empty();) append(piece);
  const int code = child->wait();
  append("\n[process exited with code " + (code < 0 ? "null" : std::to_string(code)) + "]\n");
  session().child = nullptr;
  consoleStatusEvents().emit(consoleStatus());
}

}  // namespace

Events<std::string>& consoleDataEvents() {
  static auto& events = *new Events<std::string>;
  return events;
}
Events<Json>& consoleStatusEvents() {
  static auto& events = *new Events<Json>;
  return events;
}

Json consoleStatus() {
  const Session& s = session();
  if (!s.child) return {{"running", false}, {"pid", nullptr}, {"command", nullptr}, {"startedAt", nullptr}};
  return {{"running", true}, {"pid", s.child->pid()}, {"command", s.command}, {"startedAt", s.startedAt}};
}
const std::string& consoleBuffer() { return session().buffer; }

void startConsole(const std::string& command) {
  Session& s = session();
  if (s.child || s.starting) throw HttpError(409, "A console session is already running");
  s.starting = true;
  Finally started([&s] { s.starting = false; });
  const auto program = detectGalleryDl().path;
  if (!program) throw HttpError(400, "gallery-dl is not installed");

  // gallery-dl only asks for input (a login code, say) when it reads from a terminal, and over a pipe exits
  // with "User input required". On Linux `script` gives it one. browser=false, because the standalone build
  // crashes xdg-open, a shell script, with its own libraries; the address is printed either way. No colours,
  // because in a terminal it would put their codes into the log.
  std::vector<std::string> args = {"--no-colors", "-o", "browser=false"};
  for (auto& arg : parseShellArgs(command)) args.push_back(std::move(arg));
  std::string file = *program;
  if (IN_TERMINAL) {
    std::string line = shellQuoted(file);
    for (const auto& arg : args) line += ' ' + shellQuoted(arg);
    file = "script";
    args = {"-qc", line, "/dev/null"};
  }
  // Unbuffered, so that a question shows up at once.
  s.child = Child::spawn(file, args, {.stdinPipe = true, .mergeStderr = true, .cwd = app().downloaderDir,
                                      .env = {{"PYTHONUNBUFFERED", "1"}, {"PYTHONIOENCODING", "utf-8"}}});
  s.command = command;
  s.startedAt = nowMs();
  s.buffer.clear();
  append("$ gallery-dl " + command + "\n");
  consoleStatusEvents().emit(consoleStatus());
  background("console", [child = s.child] { follow(child); });
}

void writeConsole(const std::string& text) {
  const auto child = session().child;
  if (!child) throw HttpError(409, "No console session is running");
  if (!IN_TERMINAL) append(text + "\n");
  child->write(text + "\n");
}

void stopConsole() {
  if (session().child) session().child->kill();
}

}  // namespace sakuya
