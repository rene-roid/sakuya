#include "core/process.hpp"

#include <cstring>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

#include "core/lock.hpp"
#include "core/paths.hpp"
#include "core/util.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
extern char** environ;
#endif

namespace sakuya {
namespace {

std::mutex childrenMutex;
// Never destroyed, like the lock: a detached thread can outlive main().
std::set<Child*>& children = *new std::set<Child*>;

constexpr std::size_t STDERR_TAIL = 4000;

}  // namespace

void LineReader::feed(std::string_view piece) {
  rest_ += piece;
  std::size_t from = 0;
  for (std::size_t at; (at = rest_.find_first_of("\r\n", from)) != std::string::npos; from = at + 1)
    if (at > from) onLine_(rest_.substr(from, at - from));
  rest_.erase(0, from);
}
void LineReader::end() {
  if (!rest_.empty()) onLine_(rest_);
  rest_.clear();
}

#ifdef _WIN32

struct Child::Impl {
  HANDLE process = nullptr, job = nullptr;
  HANDLE in = nullptr, out = nullptr, err = nullptr;
  std::mutex inMutex;
};

static void closeHandle(HANDLE& h) {
  if (h) CloseHandle(h);
  h = nullptr;
}

/** One argument as CommandLineToArgvW reads it back. */
static std::wstring quoted(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  for (std::size_t i = 0;; i++) {
    std::size_t slashes = 0;
    while (i < arg.size() && arg[i] == L'\\') i++, slashes++;
    if (i == arg.size()) {
      out.append(slashes * 2, L'\\');
      break;
    }
    out.append(arg[i] == L'"' ? slashes * 2 + 1 : slashes, L'\\');
    out += arg[i];
  }
  return out + L'"';
}

std::shared_ptr<Child> Child::spawn(const std::string& program, const std::vector<std::string>& args, const SpawnOptions& options) {
  const auto file = program.find_first_of("/\\") == std::string::npos ? findProgram(program) : std::optional(program);
  if (!file) throw std::runtime_error(program + " was not found");
  std::wstring line = quoted(P(*file).wstring());
  for (const auto& arg : args) line += L' ' + quoted(P(arg).wstring());

  std::wstring environment;
  if (!options.env.empty()) {
    auto fold = [](std::wstring s) {
      for (auto& c : s) c = static_cast<wchar_t>(towupper(c));
      return s;
    };
    std::map<std::wstring, std::wstring> all;
    wchar_t* block = GetEnvironmentStringsW();
    for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
      const std::wstring entry = p;
      const auto eq = entry.find(L'=', 1);
      if (eq != std::wstring::npos) all[fold(entry.substr(0, eq))] = entry;
    }
    FreeEnvironmentStringsW(block);
    for (const auto& [k, v] : options.env) all[fold(P(k).wstring())] = P(k).wstring() + L'=' + P(v).wstring();
    for (const auto& [k, v] : all) environment.append(v).push_back(L'\0');
    environment.push_back(L'\0');
  }

  auto child = std::shared_ptr<Child>(new Child);
  child->impl_ = std::make_unique<Impl>();
  Impl& im = *child->impl_;
  SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE inRead = nullptr, outWrite = nullptr, errWrite = nullptr;
  auto openNul = [&](DWORD access) {
    return CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr);
  };
  auto pipe = [&](HANDLE& ours, HANDLE& theirs, bool oursReads) {
    HANDLE r = nullptr, w = nullptr;
    if (!CreatePipe(&r, &w, &inheritable, 1 << 16)) throw std::runtime_error("could not open a pipe");
    ours = oursReads ? r : w;
    theirs = oursReads ? w : r;
    SetHandleInformation(ours, HANDLE_FLAG_INHERIT, 0);
  };
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  std::vector<HANDLE> handles;
  std::vector<char> attributes;
  // One spawn at a time would do too; the list is what keeps another program from inheriting these pipes.
  if (!options.inherit) {
    if (options.stdinPipe) pipe(im.in, inRead, false);
    else inRead = openNul(GENERIC_READ);
    if (options.discardOutput) outWrite = openNul(GENERIC_WRITE);
    else pipe(im.out, outWrite, true);
    if (options.discardOutput || options.mergeStderr) errWrite = outWrite;
    else pipe(im.err, errWrite, true);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = inRead;
    si.StartupInfo.hStdOutput = outWrite;
    si.StartupInfo.hStdError = errWrite;
    handles = {inRead, outWrite};
    if (errWrite != outWrite) handles.push_back(errWrite);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    attributes.resize(size);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                              handles.size() * sizeof(HANDLE), nullptr, nullptr);
  }
  PROCESS_INFORMATION pi{};
  const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | (options.inherit ? 0 : CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT);
  if (options.inherit) si.StartupInfo.cb = sizeof(STARTUPINFOW);
  const BOOL ok = CreateProcessW(P(*file).c_str(), line.data(), nullptr, nullptr, TRUE, flags,
                                 environment.empty() ? nullptr : environment.data(),
                                 options.cwd.empty() ? nullptr : P(options.cwd).c_str(), &si.StartupInfo, &pi);
  const DWORD error = GetLastError();
  if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
  if (errWrite && errWrite != outWrite) CloseHandle(errWrite);
  closeHandle(outWrite);
  closeHandle(inRead);
  if (!ok) throw std::runtime_error("could not start " + program + " (error " + std::to_string(error) + ")");
  // A job object takes along whatever the program started, which Windows has no other way to find.
  im.job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
  limit.BasicLimitInformation.LimitFlags = options.track ? JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE : 0;
  SetInformationJobObject(im.job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
  AssignProcessToJobObject(im.job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  im.process = pi.hProcess;
  child->pid_ = long(pi.dwProcessId);
  if (options.track) {
    std::lock_guard guard(childrenMutex);
    children.insert(child.get());
  }
  return child;
}

Child::~Child() {
  {
    std::lock_guard guard(childrenMutex);
    children.erase(this);
  }
  closeHandle(impl_->in);
  closeHandle(impl_->out);
  closeHandle(impl_->err);
  closeHandle(impl_->process);
  closeHandle(impl_->job);
}

static std::string readFrom(HANDLE h) {
  if (!h) return "";
  Unlocked wait;
  char buf[65536];
  DWORD n = 0;
  return ReadFile(h, buf, sizeof buf, &n, nullptr) ? std::string(buf, n) : "";
}
std::string Child::readOut() { return readFrom(impl_->out); }
std::string Child::readErr() { return readFrom(impl_->err); }

bool Child::write(std::string_view data) {
  Unlocked wait;
  std::lock_guard guard(impl_->inMutex);
  while (!data.empty()) {
    DWORD n = 0;
    if (!impl_->in || !WriteFile(impl_->in, data.data(), DWORD(std::min<std::size_t>(data.size(), 1 << 20)), &n, nullptr)) return false;
    data.remove_prefix(n);
  }
  return true;
}
void Child::closeStdin() {
  std::lock_guard guard(impl_->inMutex);
  closeHandle(impl_->in);
}
int Child::wait() {
  Unlocked wait;
  WaitForSingleObject(impl_->process, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(impl_->process, &code);
  return int(code);
}
bool Child::running() { return WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT; }
void Child::kill(bool) { TerminateJobObject(impl_->job, 1); }

#else

struct Child::Impl {
  int in = -1, out = -1, err = -1;
  bool ownGroup = false;
  std::mutex inMutex;
  std::mutex waitMutex;
  std::optional<int> code;
};

static void closeFd(int& fd) {
  if (fd >= 0) ::close(fd);
  fd = -1;
}

std::shared_ptr<Child> Child::spawn(const std::string& program, const std::vector<std::string>& args, const SpawnOptions& options) {
  const auto file = program.find('/') == std::string::npos ? findProgram(program) : std::optional(program);
  if (!file) throw std::runtime_error("spawn " + program + " ENOENT");

  // Every descriptor is close-on-exec: another program started meanwhile must not hold these pipes open.
  auto pipe = [](int& ours, int& theirs, bool oursReads) {
    int fds[2];
#ifdef __APPLE__
    if (::pipe(fds)) throw std::runtime_error("could not open a pipe");
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#else
    if (pipe2(fds, O_CLOEXEC)) throw std::runtime_error("could not open a pipe");
#endif
    ours = fds[oursReads ? 0 : 1];
    theirs = fds[oursReads ? 1 : 0];
  };

  auto child = std::shared_ptr<Child>(new Child);
  child->impl_ = std::make_unique<Impl>();
  Impl& im = *child->impl_;
  im.ownGroup = options.ownGroup;
  int inRead = -1, outWrite = -1, errWrite = -1;
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  Finally cleanup([&] {
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    closeFd(inRead);
    closeFd(outWrite);
    closeFd(errWrite);
  });

  if (!options.inherit) {
    if (options.stdinPipe) {
      pipe(im.in, inRead, false);
      posix_spawn_file_actions_adddup2(&actions, inRead, 0);
    } else {
      posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    }
    if (options.discardOutput) {
      posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
      posix_spawn_file_actions_adddup2(&actions, 1, 2);
    } else {
      pipe(im.out, outWrite, true);
      posix_spawn_file_actions_adddup2(&actions, outWrite, 1);
      if (options.mergeStderr) {
        posix_spawn_file_actions_adddup2(&actions, outWrite, 2);
      } else {
        pipe(im.err, errWrite, true);
        posix_spawn_file_actions_adddup2(&actions, errWrite, 2);
      }
    }
  }
  std::vector<char*> argv{const_cast<char*>(program.c_str())};
  std::string start = *file;
#if defined(__GLIBC__) && __GLIBC__ == 2 && __GLIBC_MINOR__ < 29
  // Too old to start a program in another folder. The shell can, and then becomes the program.
  static constexpr const char* CD[] = {"sh", "-c", "cd \"$0\" && exec \"$@\""};
  if (!options.cwd.empty()) {
    argv = {const_cast<char*>(CD[0]), const_cast<char*>(CD[1]), const_cast<char*>(CD[2]), const_cast<char*>(options.cwd.c_str()),
            const_cast<char*>(file->c_str())};
    start = "/bin/sh";
  }
#else
  if (!options.cwd.empty()) posix_spawn_file_actions_addchdir_np(&actions, options.cwd.c_str());
#endif

  // The server blocks the stop signals in its threads and ignores SIGPIPE; a program would inherit both.
  sigset_t none, all;
  sigemptyset(&none);
  sigfillset(&all);
  posix_spawnattr_setsigmask(&attr, &none);
  sigdelset(&all, SIGKILL);
  sigdelset(&all, SIGSTOP);
  posix_spawnattr_setsigdefault(&attr, &all);
  short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
  if (options.ownGroup) {
    flags |= POSIX_SPAWN_SETPGROUP;
    posix_spawnattr_setpgroup(&attr, 0);
  }
  posix_spawnattr_setflags(&attr, flags);

  for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
  argv.push_back(nullptr);

  std::vector<std::string> kept;
  std::vector<char*> envp;
  if (!options.env.empty()) {
    for (char** e = environ; *e; e++) {
      const std::string_view entry = *e;
      if (!options.env.contains(std::string(entry.substr(0, entry.find('='))))) kept.emplace_back(entry);
    }
    for (const auto& [k, v] : options.env) kept.push_back(k + "=" + v);
    for (auto& entry : kept) envp.push_back(entry.data());
    envp.push_back(nullptr);
  }
  pid_t pid = 0;
  const int rc = posix_spawn(&pid, start.c_str(), &actions, &attr, argv.data(), envp.empty() ? environ : envp.data());
  if (rc) {
    closeFd(im.in);
    closeFd(im.out);
    closeFd(im.err);
    throw std::runtime_error("could not start " + program + ": " + std::string(strerror(rc)));
  }
  child->pid_ = pid;
  if (options.track) {
    std::lock_guard guard(childrenMutex);
    children.insert(child.get());
  }
  return child;
}

Child::~Child() {
  {
    std::lock_guard guard(childrenMutex);
    children.erase(this);
  }
  if (!impl_) return;
  closeFd(impl_->in);
  closeFd(impl_->out);
  closeFd(impl_->err);
  // Nobody asked how it ended; without this it stays behind as a zombie.
  if (!impl_->code && pid_) std::thread([pid = pid_t(pid_)] { waitpid(pid, nullptr, 0); }).detach();
}

static std::string readFrom(int fd) {
  if (fd < 0) return "";
  Unlocked wait;
  char buf[65536];
  for (;;) {
    const ssize_t n = ::read(fd, buf, sizeof buf);
    if (n > 0) return std::string(buf, static_cast<std::size_t>(n));
    if (n < 0 && errno == EINTR) continue;
    return "";
  }
}
std::string Child::readOut() { return readFrom(impl_->out); }
std::string Child::readErr() { return readFrom(impl_->err); }

bool Child::write(std::string_view data) {
  Unlocked wait;
  std::lock_guard guard(impl_->inMutex);
  while (!data.empty()) {
    if (impl_->in < 0) return false;
    const ssize_t n = ::write(impl_->in, data.data(), data.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    data.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}
void Child::closeStdin() {
  std::lock_guard guard(impl_->inMutex);
  closeFd(impl_->in);
}

static int exitCode(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status); }

int Child::wait() {
  Unlocked others;
  // Wait without reaping first, so that kill() can't hit a process id that was handed to someone else.
  siginfo_t info{};
  while (waitid(P_PID, id_t(pid_), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {
  }
  std::lock_guard guard(impl_->waitMutex);
  if (!impl_->code) {
    int status = 0;
    while (waitpid(pid_t(pid_), &status, 0) < 0 && errno == EINTR) {
    }
    impl_->code = exitCode(status);
  }
  return *impl_->code;
}

bool Child::running() {
  std::lock_guard guard(impl_->waitMutex);
  if (impl_->code) return false;
  int status = 0;
  if (waitpid(pid_t(pid_), &status, WNOHANG) != pid_t(pid_)) return true;
  impl_->code = exitCode(status);
  return false;
}

void Child::kill(bool force) {
  std::lock_guard guard(impl_->waitMutex);
  if (impl_->code) return;
  const int signal = force ? SIGKILL : SIGTERM;
  ::kill(impl_->ownGroup ? -pid_t(pid_) : pid_t(pid_), signal);
}

#endif

long processId() {
#ifdef _WIN32
  return long(GetCurrentProcessId());
#else
  return long(getpid());
#endif
}

void killChildren() {
  std::lock_guard guard(childrenMutex);
  for (Child* child : children) child->kill();
}

RunResult runProgram(const std::string& program, const std::vector<std::string>& args, const SpawnOptions& options,
                     const std::function<void(const std::string&)>& onOut) {
  auto child = Child::spawn(program, args, options);
  RunResult result;
  std::string err;
  // Both streams at once: a program stops when the pipe nobody reads is full.
  std::thread reader;
  if (!options.mergeStderr && !options.discardOutput && !options.inherit)
    reader = std::thread([&] {
      for (std::string piece; !(piece = child->readErr()).empty();) {
        err += piece;
        if (err.size() > STDERR_TAIL * 4) err = tail(err, STDERR_TAIL);
      }
    });
  std::exception_ptr failed;
  try {
    for (std::string piece; !(piece = child->readOut()).empty();) {
      if (onOut) onOut(piece);
      else result.out += piece;
    }
  } catch (...) {
    failed = std::current_exception();
    child->kill(true);
  }
  {
    Unlocked wait;
    if (reader.joinable()) reader.join();
  }
  result.code = child->wait();
  result.err = tail(err, STDERR_TAIL);
  if (failed) std::rethrow_exception(failed);
  return result;
}

std::string run(const std::string& program, const std::vector<std::string>& args) {
  RunResult result = runProgram(program, args);
  if (result.code != 0)
    throw std::runtime_error(basename(program) + " exited with " + (result.code < 0 ? "null" : std::to_string(result.code)) + ": " +
                             tail(result.err, 300));
  return std::move(result.out);
}

}  // namespace sakuya
