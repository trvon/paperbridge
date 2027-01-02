#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// Everything that differs between systems. src/platform has one file per system.
namespace paperbridge::platform {

// Standard streams carry the same bytes on every system. Call this first in main.
void prepareStreams();
[[nodiscard]] std::filesystem::path home();
// Where programs keep settings and data. XDG_CONFIG_HOME and XDG_DATA_HOME come first. Empty if
// there is no home.
[[nodiscard]] std::filesystem::path configBase();
[[nodiscard]] std::filesystem::path dataBase();
// Where version 2 kept both, if that is another place.
[[nodiscard]] std::filesystem::path earlierBase();

// Certificates that HTTPS trusts. Empty where the system's library knows them.
[[nodiscard]] std::string certificateFile();

[[nodiscard]] bool writable(const std::filesystem::path& directory);
[[nodiscard]] bool runnable(const std::filesystem::path& program);

// A name that leads to another place. Windows has more kinds of these than links.
[[nodiscard]] bool isLink(const std::filesystem::path& path);
// True if any existing ancestor component of path is a link or cannot be inspected.
[[nodiscard]] bool hasSymlinkAncestor(const std::filesystem::path& path);
// Appends data to a private (owner-only on POSIX) regular file without following links.
[[nodiscard]] bool appendPrivateFile(const std::filesystem::path& path, std::string_view data);

// Tells whether a file is still the one that was read. Every writer renames a new file into place
// or changes the times.
struct FileStamp {
    std::uint64_t device = 0, node = 0, size = 0;
    std::chrono::nanoseconds modified{}, changed{}; // Since 1970.
    bool operator==(const FileStamp&) const = default;
};
[[nodiscard]] std::optional<FileStamp> fileStamp(const std::filesystem::path& file);

// Writes the names in a directory to disk.
[[nodiscard]] bool syncDirectory(const std::filesystem::path& directory);

// Keeps other processes out of a directory. The system drops the lock when its holder ends, also
// after a crash.
class DirectoryLock {
public:
    enum class State { Held, Busy, Failed };
    explicit DirectoryLock(const std::filesystem::path& directory);
    DirectoryLock(const DirectoryLock&) = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;
    ~DirectoryLock();
    [[nodiscard]] State acquire(); // Does not wait.

private:
    std::intptr_t handle_ = -1;
};

// A complete new file on disk that has no final name yet. It is removed unless it gets one.
class StagedFile {
public:
    enum class Created { Yes, Exists, No };
    // Only the owner may read it, unless it gets the permissions of another file.
    StagedFile(const std::filesystem::path& directory, std::string_view prefix,
               std::string_view data, const std::filesystem::path& permissionsOf = {});
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    [[nodiscard]] bool replace(const std::filesystem::path& target);
    [[nodiscard]] Created create(const std::filesystem::path& target); // Never replaces.

private:
    std::filesystem::path path_;
    bool ready_ = false;
};

using ProcessId = std::int64_t;

// A program that outlives this one and shares nothing with it. It does not get Paperbridge's keys.
class Program {
public:
    [[nodiscard]] static std::optional<Program> start(std::vector<std::string> words);
    Program(Program&& other) noexcept;
    Program& operator=(Program&&) = delete;
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;
    ~Program();
    [[nodiscard]] std::optional<int> ended(); // Its exit status. Does not wait.
    void terminate();

private:
    explicit Program(std::intptr_t handle) : handle_(handle) {}
    std::intptr_t handle_;
};
// The program that opens a link in the user's browser. The link is its last argument.
[[nodiscard]] std::vector<std::string> linkOpener();
// Where Chrome may be, best first, and the profiles that the user browses with.
[[nodiscard]] std::vector<std::filesystem::path> chromePrograms();
[[nodiscard]] std::vector<std::filesystem::path> ownChromeProfiles();
// The Chrome process that uses a profile.
[[nodiscard]] std::optional<ProcessId> profileHolder(const std::filesystem::path& profile);

// Where a program is that has no directory in its name. Empty if PATH does not have it.
[[nodiscard]] std::filesystem::path findProgram(const std::string& name);

// Runs a program that gets the input on stdin, and returns what it writes. The program has no
// other files and cannot outlive this call.
struct Worker {
    enum class End { Exited, NotStarted, Broken, TooLarge, Cancelled, TimedOut };
    End end = End::Broken;
    int status = -1;
    bool tookAll = false; // It read the whole input.
    std::string output;
};
// What a worker sees of the environment: nothing, or all but Paperbridge's keys.
enum class Environment { None, User };
// An empty program is this one.
[[nodiscard]] Worker runWorker(const std::string& program,
                               const std::vector<std::string>& arguments, std::string_view input,
                               std::size_t limit, const std::stop_token& stop,
                               std::chrono::steady_clock::time_point deadline,
                               Environment environment = Environment::None);

// A connection to a numeric address on this machine. It never blocks.
class Socket {
public:
    enum class Event { Read, Write };
    enum class Wait { Ready, Quiet, Broken };
    Socket() = default;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket();
    [[nodiscard]] bool open(const std::string& host, unsigned port);
    [[nodiscard]] bool connected() const; // Once it is ready to write.
    [[nodiscard]] Wait wait(Event event, std::chrono::milliseconds limit) const;
    // Bytes moved, 0 to wait first, nothing if the connection ended.
    [[nodiscard]] std::optional<std::size_t> send(std::string_view data) const;
    [[nodiscard]] std::optional<std::size_t> receive(std::span<char> buffer) const;

private:
    std::intptr_t handle_ = -1;
};

[[nodiscard]] bool terminal(int stream); // 0 stdin, 1 stdout, 2 stderr.
[[nodiscard]] std::filesystem::path ownProgram();
// Runs a fixed command line that replaces this program, with its output on stderr. Returns whether
// it succeeded, or nothing on Windows, which cannot replace a program that runs.
[[nodiscard]] std::optional<bool> replaceOwnProgram(const char* command);
// Reads one line from the terminal without showing it. Nothing if it is cancelled.
[[nodiscard]] std::optional<std::string> askHidden(std::string_view prompt);
// The first Ctrl-C sets the flag. The second one ends the program at once.
void catchInterrupt(std::atomic<bool>& flag);

} // namespace paperbridge::platform
