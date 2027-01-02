#include <paperbridge/app/platform.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <ranges>
#include <utility>

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <spawn.h>
#include <termios.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char** environ;

namespace paperbridge::platform {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

fs::path fromEnvironment(const char* name) {
    const auto* value = std::getenv(name);
    return value ? fs::path(value) : fs::path{};
}

fs::path base(const char* variable, const char* fallback) {
    if (auto chosen = fromEnvironment(variable); chosen.is_absolute())
        return chosen;
    const auto user = home();
    return user.empty() ? fs::path{} : user / fallback;
}

struct Descriptor {
    int fd;
    explicit Descriptor(int value) : fd(value) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    ~Descriptor() {
        if (fd >= 0)
            close(fd);
    }
};

int openDirectory(const fs::path& path) {
    return ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

std::string ownPath() {
#ifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0)
        return {};
    path.resize(path.find('\0'));
    return path;
#else
    return "/proc/self/exe";
#endif
}

// Attributes and file actions for posix_spawn.
struct Spawn {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    bool ok = false;

    explicit Spawn(short flags) {
        if (posix_spawn_file_actions_init(&actions))
            return;
        if (posix_spawnattr_init(&attributes)) {
            posix_spawn_file_actions_destroy(&actions);
            return;
        }
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
        flags = static_cast<short>(flags | POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
        ok = posix_spawnattr_setflags(&attributes, flags) == 0;
        made_ = true;
    }
    Spawn(const Spawn&) = delete;
    Spawn& operator=(const Spawn&) = delete;
    ~Spawn() {
        if (!made_)
            return;
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&actions);
    }

private:
    bool made_ = false;
};

std::vector<char*> pointers(std::vector<std::string>& words) {
    std::vector<char*> all;
    for (auto& word : words)
        all.push_back(word.data());
    all.push_back(nullptr);
    return all;
}

// Everything but Paperbridge's keys.
std::vector<char*> userEnvironment() {
    std::vector<char*> variables;
    if (environ) {
        for (auto** entry = environ; *entry; ++entry)
            if (!std::string_view(*entry).starts_with("PAPERBRIDGE_"))
                variables.push_back(*entry);
    }
    variables.push_back(nullptr);
    return variables;
}

// A worker process and everything it started. Both end with this object.
struct Child {
    pid_t pid = -1;
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    ~Child() {
        if (pid <= 0)
            return;
        kill(-pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
        }
    }
    bool start(int fd, const std::string& program, std::vector<std::string> words,
               Environment seen) {
        Spawn spawn(POSIX_SPAWN_SETPGROUP);
        auto arguments = pointers(words);
        char locale[] = "LC_ALL=C", path[] = "PATH=/usr/bin:/bin";
        auto variables = seen == Environment::User ? userEnvironment()
                                                   : std::vector<char*>{locale, path, nullptr};
        return spawn.ok && !posix_spawnattr_setpgroup(&spawn.attributes, 0) &&
               !posix_spawn_file_actions_adddup2(&spawn.actions, fd, STDIN_FILENO) &&
               !posix_spawn_file_actions_adddup2(&spawn.actions, fd, STDOUT_FILENO) &&
               !posix_spawn_file_actions_addopen(&spawn.actions, STDERR_FILENO, "/dev/null",
                                                 O_WRONLY, 0) &&
#if defined(__GLIBC__) && defined(__USE_GNU)
#if __GLIBC_PREREQ(2, 34)
               !posix_spawn_file_actions_addclosefrom_np(&spawn.actions, 3) &&
#endif
#endif
               !posix_spawn(&pid, program.c_str(), &spawn.actions, &spawn.attributes,
                            arguments.data(), variables.data());
    }
};

// Writes and reads through one socket, so neither a full input nor a full output can block.
Worker exchange(int fd, Child& child, std::string_view input, std::size_t limit,
                const std::stop_token& stop, Clock::time_point deadline) {
    Worker result;
    std::array<char, 32768> buffer;
    bool eof = false;
    bool writeBroken = false;
    using enum Worker::End;
    const auto stopped = [&](Worker::End end) {
        result.end = end;
        return std::move(result);
    };
    if (input.empty())
        shutdown(fd, SHUT_WR);
    for (;;) {
        if (stop.stop_requested())
            return stopped(Cancelled);
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return stopped(TimedOut);
        if (eof) {
            int status = 0;
            const auto done = waitpid(child.pid, &status, WNOHANG);
            if (done == child.pid) {
                child.pid = -1;
                result.tookAll = input.empty() && !writeBroken;
                if (!WIFEXITED(status))
                    return stopped(Broken);
                result.status = WEXITSTATUS(status);
                return stopped(Exited);
            }
            if (done < 0 && errno != EINTR)
                return stopped(Broken);
        }
        const bool wantWrite = !eof && !writeBroken && !input.empty();
        pollfd event{eof ? -1 : fd, static_cast<short>(POLLIN | (wantWrite ? POLLOUT : 0)), 0};
        const int ready =
            poll(&event, 1, static_cast<int>(std::min<decltype(left)>(left, eof ? 2 : 40)));
        if (ready < 0 && errno != EINTR)
            return stopped(Broken);
        if (ready <= 0)
            continue;
        if (event.revents & (POLLIN | POLLHUP | POLLERR)) {
            const auto count = recv(fd, buffer.data(), buffer.size(), 0);
            if (count > 0) {
                if (result.output.size() + static_cast<std::size_t>(count) > limit)
                    return stopped(TooLarge);
                result.output.append(buffer.data(), static_cast<std::size_t>(count));
            } else if (count == 0 || errno == ECONNRESET)
                eof = true;
            else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                return stopped(Broken);
        }
        if (wantWrite && (event.revents & POLLOUT)) {
            int flags = 0;
#ifdef MSG_NOSIGNAL
            flags = MSG_NOSIGNAL;
#endif
            const auto sent =
                ::send(fd, input.data(), std::min(input.size(), buffer.size()), flags);
            if (sent > 0)
                input.remove_prefix(static_cast<std::size_t>(sent));
            else if (sent < 0 && (errno == EPIPE || errno == ECONNRESET)) {
                writeBroken = true;
                shutdown(fd, SHUT_WR);
            } else if (sent < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                return stopped(Broken);
            if (input.empty())
                shutdown(fd, SHUT_WR);
        }
    }
}

// Closed in child processes, never blocks and never raises SIGPIPE.
bool quiet(int fd) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) || fcntl(fd, F_SETFL, O_NONBLOCK))
        return false;
#ifdef SO_NOSIGPIPE
    const int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)))
        return false;
#endif
    return true;
}
} // namespace

void prepareStreams() {}

fs::path home() {
    auto path = fromEnvironment("HOME");
    return path.is_absolute() ? path : fs::path{};
}

fs::path configBase() {
    return base("XDG_CONFIG_HOME", ".config");
}

fs::path dataBase() {
    return base("XDG_DATA_HOME", ".local/share");
}

fs::path earlierBase() {
#ifdef __APPLE__
    if (const auto user = home(); !user.empty())
        return user / "Library/Application Support";
#endif
    return {};
}

// A static OpenSSL only knows the paths of the machine that built it.
std::string certificateFile() {
#ifndef __APPLE__
    std::error_code error;
    if (auto chosen = fromEnvironment("SSL_CERT_FILE"); fs::is_regular_file(chosen, error))
        return chosen.string();
    for (const auto* file :
         {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
          "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem", "/etc/pki/tls/cert.pem"})
        if (fs::is_regular_file(file, error))
            return file;
#endif
    return {};
}

bool writable(const fs::path& directory) {
    return access(directory.c_str(), W_OK) == 0;
}

bool runnable(const fs::path& program) {
    return access(program.c_str(), X_OK) == 0;
}

bool isLink(const fs::path& path) {
    auto native = path.native();
    while (native.size() > 1 && native.back() == '/')
        native.pop_back();
    if (native.empty())
        return false;
    std::error_code ec;
    const auto st = fs::symlink_status(fs::path(native), ec);
    return ec ? (ec != std::errc::no_such_file_or_directory) : fs::is_symlink(st);
}

bool hasSymlinkAncestor(const fs::path& path) {
    fs::path cur;
    for (const auto& part : path.parent_path()) {
        if (part == "..")
            return true;
        cur /= part;
        if (cur.empty())
            continue;
        std::error_code ec;
        const auto st = fs::symlink_status(cur, ec);
        if (ec) {
            if (ec == std::errc::no_such_file_or_directory)
                continue;
            return true;
        }
        if (fs::is_symlink(st)) {
#ifdef __APPLE__
            if (cur == "/tmp" || cur == "/var" || cur == "/etc") {
                struct stat info{};
                if (lstat(cur.c_str(), &info) == 0 && S_ISLNK(info.st_mode) && info.st_uid == 0)
                    continue;
            }
#endif
            return true;
        }
    }
    return false;
}

bool appendPrivateFile(const fs::path& path, std::string_view data) {
    const auto& raw = path.native();
    if (raw.empty() || raw.back() == '/')
        return false;
    if (hasSymlinkAncestor(path) || isLink(path))
        return false;
    std::error_code ec;
    const auto stBefore = fs::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return false;
    if (!ec && !fs::is_regular_file(stBefore))
        return false;
    const Descriptor file(::open(
        path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600));
    if (file.fd < 0)
        return false;
    struct stat info{};
    if (fstat(file.fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_uid != geteuid() || (info.st_mode & 0077) != 0)
        return false;
    while (!data.empty()) {
        const auto count =
            ::write(file.fd, data.data(), std::min<std::size_t>(data.size(), 1 << 20));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        data.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

std::optional<FileStamp> fileStamp(const fs::path& file) {
    struct stat info{};
    if (lstat(file.c_str(), &info) != 0)
        return std::nullopt;
#ifdef __APPLE__
    const auto &modified = info.st_mtimespec, &changed = info.st_ctimespec;
#else
    const auto &modified = info.st_mtim, &changed = info.st_ctim;
#endif
    const auto time = [](const timespec& value) {
        return std::chrono::seconds(value.tv_sec) + std::chrono::nanoseconds(value.tv_nsec);
    };
    return FileStamp{static_cast<std::uint64_t>(info.st_dev), info.st_ino,
                     static_cast<std::uint64_t>(info.st_size), time(modified), time(changed)};
}

bool syncDirectory(const fs::path& directory) {
    const Descriptor opened(openDirectory(directory));
    return opened.fd >= 0 && fsync(opened.fd) == 0;
}

DirectoryLock::DirectoryLock(const fs::path& directory) : handle_(openDirectory(directory)) {}

DirectoryLock::~DirectoryLock() {
    if (handle_ >= 0)
        close(static_cast<int>(handle_));
}

DirectoryLock::State DirectoryLock::acquire() {
    if (handle_ < 0)
        return State::Failed;
    if (flock(static_cast<int>(handle_), LOCK_EX | LOCK_NB) == 0)
        return State::Held;
    return errno == EWOULDBLOCK || errno == EINTR ? State::Busy : State::Failed;
}

StagedFile::StagedFile(const fs::path& directory, std::string_view prefix, std::string_view data,
                       const fs::path& permissionsOf) {
    auto name = (directory / (std::string(prefix) + "XXXXXX")).string();
    const Descriptor file(mkstemp(name.data()));
    if (file.fd < 0)
        return;
    path_ = std::move(name);
    while (!data.empty()) {
        const auto count = write(file.fd, data.data(), std::min<std::size_t>(data.size(), 1 << 20));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return;
        data.remove_prefix(static_cast<std::size_t>(count));
    }
    struct stat info{};
    const mode_t mode = !permissionsOf.empty() && stat(permissionsOf.c_str(), &info) == 0 &&
                                S_ISREG(info.st_mode)
                            ? info.st_mode & 0666
                            : 0600;
    ready_ = fchmod(file.fd, mode) == 0 && fsync(file.fd) == 0;
}

StagedFile::~StagedFile() {
    if (!path_.empty())
        unlink(path_.c_str());
}

bool StagedFile::replace(const fs::path& target) {
    if (!ready_ || std::rename(path_.c_str(), target.c_str()) != 0)
        return false;
    path_.clear();
    ready_ = false;
    return true;
}

StagedFile::Created StagedFile::create(const fs::path& target) {
    if (ready_ && link(path_.c_str(), target.c_str()) == 0)
        return Created::Yes;
    return ready_ && errno == EEXIST ? Created::Exists : Created::No;
}

std::optional<Program> Program::start(std::vector<std::string> words) {
    if (words.empty() || words.front().empty())
        return std::nullopt;
    // Emulated Linux does not report that a missing program did not start.
    if (words.front().contains('/') && !runnable(words.front()))
        return std::nullopt;
    auto arguments = pointers(words);
    auto variables = userEnvironment();
    Spawn spawn(POSIX_SPAWN_SETSID);
    if (!spawn.ok)
        return std::nullopt;
    // A caller that reads our output must not wait for this program to end.
    for (int fd = 0; fd < 3; ++fd)
        if (posix_spawn_file_actions_addopen(&spawn.actions, fd, "/dev/null", O_RDWR, 0))
            return std::nullopt;
#if defined(__GLIBC__) && defined(__USE_GNU)
#if __GLIBC_PREREQ(2, 34)
    if (posix_spawn_file_actions_addclosefrom_np(&spawn.actions, 3))
        return std::nullopt;
#endif
#endif
    pid_t pid = -1;
    if (posix_spawnp(&pid, arguments[0], &spawn.actions, &spawn.attributes, arguments.data(),
                     variables.data()))
        return std::nullopt;
    return Program(pid);
}

Program::Program(Program&& other) noexcept : handle_(std::exchange(other.handle_, -1)) {}
Program::~Program() = default;

std::optional<int> Program::ended() {
    if (handle_ <= 0)
        return std::nullopt;
    int status = 0;
    if (waitpid(static_cast<pid_t>(handle_), &status, WNOHANG) != static_cast<pid_t>(handle_))
        return std::nullopt;
    handle_ = -1;
    return status;
}

void Program::terminate() {
    if (handle_ <= 0)
        return;
    kill(static_cast<pid_t>(handle_), SIGTERM);
}

std::vector<std::string> linkOpener() {
#ifdef __APPLE__
    return {"/usr/bin/open"};
#else
    return {"xdg-open"};
#endif
}

std::vector<fs::path> chromePrograms() {
    std::vector<fs::path> places;
#ifdef __APPLE__
    for (const auto& root : {fs::path("/"), home()})
        for (const auto* name : {"Google Chrome", "Chromium"})
            if (!root.empty())
                places.push_back(root / "Applications" / (std::string(name) + ".app") /
                                 "Contents/MacOS" / name);
#endif
    const auto* path = std::getenv("PATH");
    for (const auto* name :
         {"google-chrome-stable", "google-chrome", "chromium", "chromium-browser"})
        for (const auto directory : std::views::split(std::string_view(path ? path : ""), ':'))
            if (!directory.empty() && directory.front() == '/')
                places.push_back(fs::path(std::string_view(directory)) / name);
    return places;
}

std::vector<fs::path> ownChromeProfiles() {
    std::vector<fs::path> profiles;
    if (const auto user = home(); !user.empty())
        for (const auto* own :
             {"Library/Application Support/Google/Chrome", "Library/Application Support/Chromium",
              ".config/google-chrome", ".config/chromium"})
            profiles.push_back(user / own);
    return profiles;
}

// Chrome's lock is a link to HOST-PID.
std::optional<ProcessId> profileHolder(const fs::path& profile) {
    std::error_code error;
    const auto target = fs::read_symlink(profile / "SingletonLock", error).string();
    const auto dash = target.rfind('-');
    pid_t pid = 0;
    if (error || dash == target.npos ||
        std::from_chars(target.data() + dash + 1, target.data() + target.size(), pid).ec !=
            std::errc{} ||
        pid <= 0 || (kill(pid, 0) != 0 && errno == ESRCH))
        return std::nullopt;
    return pid;
}

fs::path findProgram(const std::string& name) {
    const auto* path = std::getenv("PATH");
    for (const auto part : std::views::split(std::string_view(path ? path : ""), ':'))
        if (const fs::path directory{std::string_view(part)}; directory.is_absolute()) {
            std::error_code error;
            if (const auto file = directory / name;
                fs::is_regular_file(file, error) && runnable(file))
                return file;
        }
    return {};
}

Worker runWorker(const std::string& program, const std::vector<std::string>& arguments,
                 std::string_view input, std::size_t limit, const std::stop_token& stop,
                 Clock::time_point deadline, Environment environment) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
        return {};
    const Descriptor parent(pair[0]);
    Child child;
    {
        const Descriptor worker(pair[1]);
        if (parent.fd <= 2 || worker.fd <= 2 || fcntl(worker.fd, F_SETFD, FD_CLOEXEC) ||
            !quiet(parent.fd))
            return {};
        std::vector<std::string> words{program.empty() ? "paperbridge"
                                                       : fs::path(program).filename().string()};
        words.insert(words.end(), arguments.begin(), arguments.end());
        if ((!program.empty() && !runnable(program)) ||
            !child.start(worker.fd, program.empty() ? ownPath() : program, std::move(words),
                         environment)) {
            child.pid = -1;
            Worker result;
            result.end = Worker::End::NotStarted;
            return result;
        }
    }
    return exchange(parent.fd, child, input, limit, stop, deadline);
}

Socket::~Socket() {
    if (handle_ >= 0)
        close(static_cast<int>(handle_));
}

bool Socket::open(const std::string& host, unsigned port) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    hints.ai_socktype = SOCK_STREAM;
    if (handle_ >= 0 || getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) != 0)
        return false;
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owned(list, freeaddrinfo);
    int type = SOCK_STREAM;
#ifdef SOCK_CLOEXEC
    type |= SOCK_CLOEXEC;
#endif
    Descriptor fd(socket(list->ai_family, type, 0));
    if (fd.fd < 0 || !quiet(fd.fd) ||
        (connect(fd.fd, list->ai_addr, list->ai_addrlen) != 0 && errno != EINPROGRESS))
        return false;
    handle_ = std::exchange(fd.fd, -1);
    return true;
}

bool Socket::connected() const {
    int error = 0;
    socklen_t size = sizeof(error);
    return getsockopt(static_cast<int>(handle_), SOL_SOCKET, SO_ERROR, &error, &size) == 0 &&
           error == 0;
}

Socket::Wait Socket::wait(Event event, std::chrono::milliseconds limit) const {
    pollfd entry{static_cast<int>(handle_),
                 static_cast<short>(event == Event::Read ? POLLIN : POLLOUT), 0};
    const auto clamped = std::clamp<long long>(limit.count(), 0, std::numeric_limits<int>::max());
    const auto count = poll(&entry, 1, static_cast<int>(clamped));
    return count > 0 ? Wait::Ready : count == 0 || errno == EINTR ? Wait::Quiet : Wait::Broken;
}

std::optional<std::size_t> Socket::send(std::string_view data) const {
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    const auto count = ::send(static_cast<int>(handle_), data.data(), data.size(), flags);
    if (count >= 0)
        return static_cast<std::size_t>(count);
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? std::optional<std::size_t>(0)
                                                                     : std::nullopt;
}

std::optional<std::size_t> Socket::receive(std::span<char> buffer) const {
    const auto count = recv(static_cast<int>(handle_), buffer.data(), buffer.size(), 0);
    if (count > 0)
        return static_cast<std::size_t>(count);
    return count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
               ? std::optional<std::size_t>(0)
               : std::nullopt;
}

bool terminal(int stream) {
    return isatty(stream) != 0;
}

fs::path ownProgram() {
    return ownPath();
}

std::optional<bool> replaceOwnProgram(const char* command) {
    return std::system((std::string(command) + " 1>&2").c_str()) == 0;
}

// Ctrl-C arrives as a character here, so the terminal always gets its settings back.
std::optional<std::string> askHidden(std::string_view prompt) {
    termios before{};
    if (tcgetattr(STDIN_FILENO, &before) != 0)
        return std::nullopt;
    auto silent = before;
    silent.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | ISIG);
    // Before the prompt: a key pasted at once must be neither shown nor lost.
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
    std::cerr << prompt;
    std::optional<std::string> line{""};
    for (char c = 0; line;) {
        const auto count = read(STDIN_FILENO, &c, 1);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0 || c == 3 || c == 4)
            line.reset();
        else if (c == '\n' || c == '\r')
            break;
        else if (c != 8 && c != 127)
            *line += c;
        else if (!line->empty())
            line->pop_back();
    }
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &before);
    std::cerr << '\n';
    return line;
}

namespace {
std::atomic<std::atomic<bool>*> interrupted = nullptr;
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<std::atomic<bool>*>::is_always_lock_free);
} // namespace

void catchInterrupt(std::atomic<bool>& flag) {
    interrupted = &flag;
    struct sigaction action{};
    // Not SA_RESETHAND: under emulation the first one then ends a program that waits in poll.
    action.sa_handler = [](int number) {
        if (interrupted.load()->exchange(true)) {
            std::signal(number, SIG_DFL);
            raise(number);
        }
    };
    for (const int signal : {SIGINT, SIGTERM, SIGHUP})
        sigaction(signal, &action, nullptr);
    std::signal(SIGPIPE, SIG_IGN); // The writer sees the failed write instead.
}

} // namespace paperbridge::platform
