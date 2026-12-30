#pragma once
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sakuya {

/** The system we were built for: some programs are named or called differently on each. */
enum class Os { Linux, Mac, Windows };
#if defined(_WIN32)
constexpr Os OS = Os::Windows;
#elif defined(__APPLE__)
constexpr Os OS = Os::Mac;
#else
constexpr Os OS = Os::Linux;
#endif

struct SpawnOptions {
  /** Open a pipe to write to; otherwise the program reads nothing. */
  bool stdinPipe = false;
  /** Both into one stream, in the order they were written. `readErr` then gives nothing. */
  bool mergeStderr = false;
  /** Neither is wanted. */
  bool discardOutput = false;
  /** The program shares this process's terminal, input included. */
  bool inherit = false;
  std::string cwd;
  /** Set on top of our own environment. */
  std::map<std::string, std::string> env;
  /** A process group of its own, so that `kill` reaches what it starts too. */
  bool ownGroup = false;
  /** Stop it when the server stops. */
  bool track = true;
};

/** A running program. The calls that wait let go of the app lock while they do. */
class Child {
 public:
  /** Throws when it can't be started. `program` is a path or a name on PATH. */
  static std::shared_ptr<Child> spawn(const std::string& program, const std::vector<std::string>& args, const SpawnOptions& = {});
  ~Child();
  Child(const Child&) = delete;

  long pid() const { return pid_; }
  /** The next piece of output; "" at the end. */
  std::string readOut();
  std::string readErr();
  /** False when it no longer reads. */
  bool write(std::string_view data);
  void closeStdin();
  /** Waits for the end. The exit code, or minus the signal that ended it. Can be called again. */
  int wait();
  bool running();
  /** Ask it to stop, or with `force` make it. */
  void kill(bool force = false);

 private:
  Child() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  long pid_ = 0;
};

/** This process, for the name of a file only it writes. */
long processId();

/** Stop every tracked program. Called when the server stops. */
void killChildren();

struct RunResult {
  int code = 0;
  std::string out;
  /** Only the last few kilobytes: ffmpeg writes a progress line several times a second for hours. */
  std::string err;
};
/** Run to completion. `onOut` gets the output as it comes instead of it being kept. */
RunResult runProgram(const std::string& program, const std::vector<std::string>& args, const SpawnOptions& = {},
                     const std::function<void(const std::string&)>& onOut = nullptr);
/** The output; throws with the end of the error output when it fails. */
std::string run(const std::string& program, const std::vector<std::string>& args);

/** Splits output that arrives in pieces into lines, for a Child's output. */
class LineReader {
 public:
  explicit LineReader(std::function<void(const std::string&)> onLine) : onLine_(std::move(onLine)) {}
  void feed(std::string_view piece);
  /** The last line, when it had no line break. */
  void end();

 private:
  std::function<void(const std::string&)> onLine_;
  std::string rest_;
};

}  // namespace sakuya
