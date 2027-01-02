#include <paperbridge/app/platform.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cwctype>
#include <iostream>
#include <memory>
#include <random>
#include <ranges>
#include <thread>
#include <utility>

#include <winsock2.h>
#include <ws2tcpip.h>
// These need the ones above.
#include <windows.h>
// And these need windows.h.
#include <fcntl.h>
#include <io.h>
#include <sddl.h>

// The manifest makes UTF-8 the code page of the process. So getenv, argv and path::string() use
// UTF-8 here too.
namespace paperbridge::platform {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Closer {
    using pointer = HANDLE;
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<HANDLE, Closer>;

Handle owned(HANDLE handle) {
    return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

struct LocalCloser {
    void operator()(void* memory) const { LocalFree(memory); }
};

HANDLE raw(std::intptr_t value) {
    return reinterpret_cast<HANDLE>(value); // NOLINT: Windows handles are pointers.
}

std::intptr_t number(HANDLE handle) {
    return reinterpret_cast<std::intptr_t>(handle); // NOLINT
}

fs::path fromEnvironment(const char* name) {
    const auto* value = std::getenv(name);
    return value ? fs::path(value) : fs::path{};
}

fs::path base(const char* variable) {
    if (auto chosen = fromEnvironment(variable); chosen.is_absolute())
        return chosen;
    if (auto roaming = fromEnvironment("APPDATA"); roaming.is_absolute())
        return roaming;
    const auto user = home();
    return user.empty() ? fs::path{} : user / "AppData/Roaming";
}

fs::path systemDirectory() {
    std::wstring path(MAX_PATH, L'\0');
    path.resize(GetSystemDirectoryW(path.data(), MAX_PATH));
    return path;
}

fs::path ownPath() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

std::wstring wide(std::string_view text) {
    return fs::path(text).native();
}

// One word of a command line, as the C runtime reads it back.
void quote(std::wstring& line, const std::wstring& word) {
    if (!line.empty())
        line += L' ';
    line += L'"';
    std::size_t slashes = 0;
    for (const wchar_t c : word) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        line.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        line += c;
    }
    line.append(2 * slashes, L'\\');
    line += L'"';
}

// The full path of a program. A bare name is looked up in PATH, never in the current directory.
// Batch files are refused: cmd.exe would read the arguments as commands.
std::optional<fs::path> locate(const std::string& word) {
    std::vector<fs::path> places;
    if (const fs::path given(word); given.has_parent_path())
        places = {given, fs::path(word + ".exe")};
    else if (const auto* path = std::getenv("PATH"))
        for (const auto part : std::views::split(std::string_view(path), ';'))
            if (const fs::path directory{std::string_view(part)}; directory.is_absolute())
                for (const auto* suffix : {"", ".exe"})
                    places.push_back(directory / (word + suffix));
    for (const auto& place : places) {
        auto kind = place.extension().native();
        std::ranges::transform(kind, kind.begin(), std::towlower);
        if (runnable(place) && kind != L".bat" && kind != L".cmd")
            return fs::absolute(place);
    }
    return std::nullopt;
}

// Everything but Paperbridge's keys.
std::wstring environment() {
    std::wstring block;
    const std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> all(GetEnvironmentStringsW(),
                                                                           FreeEnvironmentStringsW);
    constexpr std::wstring_view own = L"PAPERBRIDGE_";
    for (const auto* entry = all.get(); entry && *entry;) {
        const std::wstring_view line(entry);
        if (!std::ranges::equal(line.substr(0, own.size()), own,
                                [](wchar_t a, wchar_t b) { return std::towupper(a) == b; }))
            block.append(line).push_back(L'\0');
        entry += line.size() + 1;
    }
    block += L'\0';
    return block;
}

// Access for this user, the system and administrators only.
std::unique_ptr<void, LocalCloser> privateAccess() {
    HANDLE opened = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &opened))
        return {};
    const Handle token(opened);
    alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> user;
    DWORD size = 0;
    LPWSTR text = nullptr;
    if (!GetTokenInformation(token.get(), TokenUser, user.data(), user.size(), &size) ||
        !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &text))
        return {};
    const std::unique_ptr<wchar_t, LocalCloser> sid(text);
    const auto rules = L"D:P(A;;FA;;;" + std::wstring(sid.get()) + L")(A;;FA;;;SY)(A;;FA;;;BA)";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1,
                                                         &descriptor, nullptr);
    return std::unique_ptr<void, LocalCloser>(descriptor);
}

std::vector<std::byte> accessOf(const fs::path& file) {
    DWORD size = 0;
    GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &size);
    std::vector<std::byte> descriptor(size);
    if (size == 0 ||
        !GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, descriptor.data(), size, &size))
        return {};
    return descriptor;
}

// Gives a file its final name. Another program, such as a reader or a virus scanner, can keep
// Windows from doing that for a moment.
DWORD rename(const fs::path& from, const fs::path& to, DWORD flags) {
    for (int tries = 0;; ++tries) {
        if (MoveFileExW(from.c_str(), to.c_str(), flags | MOVEFILE_WRITE_THROUGH))
            return ERROR_SUCCESS;
        const auto error = GetLastError();
        if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) || tries == 200)
            return error;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// A pipe whose far end only the worker gets.
bool makePipe(Handle& ours, Handle& theirs, bool weWrite) {
    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inherited, 65536))
        return false;
    ours.reset(weWrite ? write : read);
    theirs.reset(weWrite ? read : write);
    return SetHandleInformation(ours.get(), HANDLE_FLAG_INHERIT, 0) != 0;
}

struct Attributes {
    std::vector<std::byte> memory;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;

    // The worker inherits these handles and no others.
    explicit Attributes(std::span<HANDLE> handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        memory.resize(size);
        auto* made = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        if (!InitializeProcThreadAttributeList(made, 1, 0, &size))
            return;
        list = made;
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       handles.size_bytes(), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            list = nullptr;
        }
    }
    Attributes(const Attributes&) = delete;
    Attributes& operator=(const Attributes&) = delete;
    ~Attributes() {
        if (list)
            DeleteProcThreadAttributeList(list);
    }
};

SOCKET socketOf(std::intptr_t handle) {
    return static_cast<SOCKET>(handle);
}

std::optional<std::size_t> moved(int count) {
    if (count >= 0)
        return static_cast<std::size_t>(count);
    return WSAGetLastError() == WSAEWOULDBLOCK ? std::optional<std::size_t>(0) : std::nullopt;
}
} // namespace

void prepareStreams() {
    for (const int fd : {0, 1, 2})
        _setmode(fd, _O_BINARY);
    static const UINT before = GetConsoleOutputCP();
    if (before != 0 && before != CP_UTF8 && SetConsoleOutputCP(CP_UTF8))
        std::atexit([] { SetConsoleOutputCP(before); });
}

fs::path home() {
    auto path = fromEnvironment("USERPROFILE");
    return path.is_absolute() ? path : fs::path{};
}

fs::path configBase() {
    return base("XDG_CONFIG_HOME");
}

fs::path dataBase() {
    return base("XDG_DATA_HOME");
}

fs::path earlierBase() {
    return {};
}

std::string certificateFile() {
    return {}; // Windows has its own store.
}

bool writable(const fs::path& directory) {
    std::random_device random;
    const auto name = directory / (".paperbridge-" + std::to_string(random()));
    return owned(CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr)) !=
           nullptr;
}

bool runnable(const fs::path& program) {
    std::error_code error;
    return fs::is_regular_file(program, error);
}

// Anyone can make a junction, which std::filesystem does not count as a link.
bool isLink(const fs::path& path) {
    auto native = path.native();
    const auto rootLen = path.root_path().native().size();
    while (native.size() > rootLen && (native.back() == L'/' || native.back() == L'\\'))
        native.pop_back();
    if (native.empty())
        return false;
    const fs::path clean(native);
    std::error_code ec;
    const auto st = fs::symlink_status(clean, ec);
    if (ec)
        return ec != std::errc::no_such_file_or_directory;
    if (fs::is_symlink(st))
        return true;
    const DWORD attrs = GetFileAttributesW(clean.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
    }
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool hasSymlinkAncestor(const fs::path& path) {
    fs::path cur;
    for (const auto& part : path.parent_path()) {
        if (part == L"..")
            return true;
        cur /= part;
        if (cur.empty() || cur == cur.root_name() || cur == cur.root_path())
            continue;
        std::error_code ec;
        const auto st = fs::symlink_status(cur, ec);
        if (ec) {
            if (ec == std::errc::no_such_file_or_directory)
                continue;
            return true;
        }
        if (fs::is_symlink(st) || isLink(cur))
            return true;
    }
    return false;
}

bool appendPrivateFile(const fs::path& path, std::string_view data) {
    const auto& native = path.native();
    if (native.empty() || native.back() == L'/' || native.back() == L'\\')
        return false;
    if (hasSymlinkAncestor(path) || isLink(path))
        return false;
    std::error_code ec;
    const auto stBefore = fs::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return false;
    if (!ec && !fs::is_regular_file(stBefore))
        return false;
    const auto standard = privateAccess();
    SECURITY_ATTRIBUTES access{sizeof(SECURITY_ATTRIBUTES), standard.get(), FALSE};
    if (!access.lpSecurityDescriptor)
        return false;
    const auto file = owned(CreateFileW(
        path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, &access,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK)
        return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        info.nNumberOfLinks != 1)
        return false;
    while (!data.empty()) {
        DWORD count = 0;
        if (!WriteFile(file.get(), data.data(),
                       static_cast<DWORD>(std::min<std::size_t>(data.size(), 1 << 20)), &count,
                       nullptr) ||
            count == 0)
            return false;
        data.remove_prefix(count);
    }
    return true;
}

std::optional<FileStamp> fileStamp(const fs::path& file) {
    const auto handle = owned(
        CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO times{};
    if (!handle || !GetFileInformationByHandle(handle.get(), &info) ||
        !GetFileInformationByHandleEx(handle.get(), FileBasicInfo, &times, sizeof(times)))
        return std::nullopt;
    const auto join = [](DWORD high, DWORD low) {
        return static_cast<std::uint64_t>(high) << 32 | low;
    };
    // Windows counts 100 ns steps from 1601. Clamp before subtracting/multiplying to avoid signed
    // int64_t overflow on zero/out-of-range timestamps.
    const auto time = [](const LARGE_INTEGER& value) {
        constexpr std::int64_t kEpochTicks = 116444736000000000LL;
        constexpr std::int64_t kMaxTicks = std::numeric_limits<std::int64_t>::max() / 100;
        constexpr std::int64_t kMinTicks = std::numeric_limits<std::int64_t>::min() / 100;
        const std::int64_t clamped =
            std::clamp(static_cast<std::int64_t>(value.QuadPart), kEpochTicks + kMinTicks,
                       std::numeric_limits<std::int64_t>::max());
        const std::int64_t delta = std::min(clamped - kEpochTicks, kMaxTicks);
        return std::chrono::nanoseconds(delta * 100);
    };
    return FileStamp{info.dwVolumeSerialNumber, join(info.nFileIndexHigh, info.nFileIndexLow),
                     join(info.nFileSizeHigh, info.nFileSizeLow), time(times.LastWriteTime),
                     time(times.ChangeTime)};
}

// NTFS keeps names in its journal, and rename() writes through. Nothing else can be asked for.
bool syncDirectory(const fs::path& directory) {
    std::error_code error;
    return fs::is_directory(directory, error);
}

// Windows cannot lock a directory, so this locks a file in it. The file stays: only the lock on
// it counts, and Windows drops that when the process ends.
DirectoryLock::DirectoryLock(const fs::path& directory)
    : handle_(number(CreateFileW((directory / ".paperbridge.lock").c_str(),
                                 GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr))) {}

DirectoryLock::~DirectoryLock() {
    if (raw(handle_) != INVALID_HANDLE_VALUE)
        CloseHandle(raw(handle_));
}

DirectoryLock::State DirectoryLock::acquire() {
    if (raw(handle_) == INVALID_HANDLE_VALUE)
        return State::Failed;
    OVERLAPPED whole{};
    if (LockFileEx(raw(handle_), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                   &whole))
        return State::Held;
    const auto error = GetLastError();
    return error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING ? State::Busy : State::Failed;
}

StagedFile::StagedFile(const fs::path& directory, std::string_view prefix, std::string_view data,
                       const fs::path& permissionsOf) {
    const auto standard = privateAccess();
    auto kept = permissionsOf.empty() ? std::vector<std::byte>{} : accessOf(permissionsOf);
    SECURITY_ATTRIBUTES access{sizeof(SECURITY_ATTRIBUTES),
                               kept.empty() ? standard.get() : kept.data(), FALSE};
    if (!access.lpSecurityDescriptor)
        return;
    std::random_device random;
    Handle file;
    for (int tries = 0; !file && tries < 100; ++tries) {
        auto name = directory / (std::string(prefix) + std::to_string(random()));
        file = owned(CreateFileW(name.c_str(), GENERIC_WRITE, 0, &access, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file)
            path_ = std::move(name);
        else if (GetLastError() != ERROR_FILE_EXISTS)
            return;
    }
    while (file && !data.empty()) {
        DWORD count = 0;
        if (!WriteFile(file.get(), data.data(),
                       static_cast<DWORD>(std::min<std::size_t>(data.size(), 1 << 20)), &count,
                       nullptr) ||
            count == 0)
            return;
        data.remove_prefix(count);
    }
    ready_ = file && FlushFileBuffers(file.get());
}

StagedFile::~StagedFile() {
    if (!path_.empty())
        DeleteFileW(path_.c_str());
}

bool StagedFile::replace(const fs::path& target) {
    if (!ready_ || rename(path_, target, MOVEFILE_REPLACE_EXISTING) != ERROR_SUCCESS)
        return false;
    path_.clear();
    ready_ = false;
    return true;
}

StagedFile::Created StagedFile::create(const fs::path& target) {
    if (!ready_)
        return Created::No;
    const auto error = rename(path_, target, 0);
    if (error != ERROR_SUCCESS)
        return error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ? Created::Exists
                                                                           : Created::No;
    path_.clear();
    ready_ = false;
    return Created::Yes;
}

std::optional<Program> Program::start(std::vector<std::string> words) {
    const auto program = locate(words.front());
    if (!program)
        return std::nullopt;
    std::wstring line;
    for (const auto& word : words)
        quote(line, wide(word));
    auto variables = environment();
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    // No handles are inherited, so a caller that reads our output does not wait for this program.
    const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT;
    const auto create = [&](DWORD more) {
        return CreateProcessW(program->c_str(), line.data(), nullptr, nullptr, FALSE, flags | more,
                              variables.data(), nullptr, &startup, &process);
    };
    // The caller's job object may end everything in it, or may forbid leaving it.
    if (!create(CREATE_BREAKAWAY_FROM_JOB) && !create(0))
        return std::nullopt;
    CloseHandle(process.hThread);
    return Program(number(process.hProcess));
}

Program::Program(Program&& other) noexcept : handle_(std::exchange(other.handle_, 0)) {}

Program::~Program() {
    if (handle_ != 0)
        CloseHandle(raw(handle_));
}

std::optional<int> Program::ended() {
    DWORD status = 0;
    if (WaitForSingleObject(raw(handle_), 0) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(raw(handle_), &status))
        return std::nullopt;
    return static_cast<int>(status);
}

void Program::terminate() {
    TerminateProcess(raw(handle_), 1);
}

std::vector<std::string> linkOpener() {
    return {(systemDirectory() / "rundll32.exe").string(), "url.dll,FileProtocolHandler"};
}

std::vector<fs::path> chromePrograms() {
    std::vector<fs::path> places;
    for (const auto* name :
         {"Google/Chrome/Application/chrome.exe", "Chromium/Application/chrome.exe"})
        for (const auto* variable : {"ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"})
            if (const auto root = fromEnvironment(variable); root.is_absolute())
                places.push_back((root / name).make_preferred());
    return places;
}

std::vector<fs::path> ownChromeProfiles() {
    const auto root = fromEnvironment("LOCALAPPDATA");
    if (!root.is_absolute())
        return {};
    return {root / "Google/Chrome/User Data", root / "Chromium/User Data"};
}

// Chrome names a hidden window after its profile.
std::optional<ProcessId> profileHolder(const fs::path& profile) {
    const auto* window =
        FindWindowExW(HWND_MESSAGE, nullptr, L"Chrome_MessageWindow", profile.c_str());
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(const_cast<HWND>(window), &pid) || pid == 0)
        return std::nullopt;
    return pid;
}

fs::path findProgram(const std::string& name) {
    return locate(name).value_or(fs::path{});
}

Worker runWorker(const std::string& program, const std::vector<std::string>& arguments,
                 std::string_view input, std::size_t limit, const std::stop_token& stop,
                 Clock::time_point deadline, Environment seen) {
    using enum Worker::End;
    Worker result;
    const auto ended = [&](Worker::End end) {
        result.end = end;
        return std::move(result);
    };
    const auto binary = program.empty() ? std::optional(ownPath()) : locate(program);
    if (!binary)
        return ended(NotStarted);
    Handle source, theirInput, sink, theirOutput;
    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const auto nothing =
        owned(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited,
                          OPEN_EXISTING, 0, nullptr));
    // The worker, and everything it starts, ends when this handle closes.
    const auto job = owned(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (!makePipe(source, theirInput, true) || !makePipe(sink, theirOutput, false) || !nothing ||
        !job ||
        !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits)))
        return ended(Broken);
    std::array handles{theirInput.get(), theirOutput.get(), nothing.get()};
    const Attributes attributes(handles);
    if (!attributes.list)
        return ended(Broken);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = theirInput.get();
    startup.StartupInfo.hStdOutput = theirOutput.get();
    startup.StartupInfo.hStdError = nothing.get();
    startup.lpAttributeList = attributes.list;
    std::wstring line;
    quote(line, binary->native());
    for (const auto& word : arguments)
        quote(line, wide(word));
    const auto system = systemDirectory();
    auto variables = L"LC_ALL=C" + std::wstring(1, L'\0') + L"PATH=" + system.native() +
                     std::wstring(1, L'\0') + L"SystemRoot=" + system.parent_path().native() +
                     std::wstring(2, L'\0');
    if (seen == Environment::User)
        variables = environment();
    PROCESS_INFORMATION started{};
    if (!CreateProcessW(binary->c_str(), line.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                            EXTENDED_STARTUPINFO_PRESENT,
                        variables.data(), nullptr, &startup.StartupInfo, &started))
        return ended(NotStarted);
    const Handle process(started.hProcess), thread(started.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        TerminateProcess(process.get(), 1);
        return ended(Broken);
    }
    theirInput.reset();
    theirOutput.reset();
    ResumeThread(thread.get());

    // Each pipe has its own thread, so neither a full input nor a full output can block. Ending
    // the job breaks both pipes, which ends both threads.
    enum class Read : int { More, Done, TooMuch };
    std::atomic<Read> read = Read::More;
    std::atomic<bool> tookAll = false;
    std::jthread writer([&, input]() mutable {
        while (!input.empty()) {
            DWORD count = 0;
            if (!WriteFile(source.get(), input.data(),
                           static_cast<DWORD>(std::min<std::size_t>(input.size(), 65536)), &count,
                           nullptr))
                break;
            input.remove_prefix(count);
        }
        tookAll = input.empty();
        source.reset();
    });
    std::string output;
    std::jthread reader([&] {
        std::array<char, 32768> buffer;
        DWORD count = 0;
        while (ReadFile(sink.get(), buffer.data(), buffer.size(), &count, nullptr) && count > 0) {
            if (output.size() + count > limit) {
                read = Read::TooMuch;
                return;
            }
            output.append(buffer.data(), count);
        }
        read = Read::Done;
    });
    const auto finish = [&](Worker::End end) {
        TerminateJobObject(job.get(), 1);
        writer.join();
        reader.join();
        return ended(end);
    };
    for (;;) {
        if (stop.stop_requested())
            return finish(Cancelled);
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return finish(TimedOut);
        if (read == Read::TooMuch)
            return finish(TooLarge);
        const auto pause = static_cast<DWORD>(std::min<decltype(left)>(left, 5));
        if (WaitForSingleObject(process.get(), pause) != WAIT_OBJECT_0)
            continue;
        if (read != Read::Done) {
            Sleep(1);
            continue;
        }
        DWORD status = 0;
        if (!GetExitCodeProcess(process.get(), &status))
            return finish(Broken);
        writer.join();
        reader.join();
        result.status = static_cast<int>(status);
        result.tookAll = tookAll;
        result.output = std::move(output);
        return ended(Exited);
    }
}

Socket::~Socket() {
    if (handle_ != -1)
        closesocket(socketOf(handle_));
}

bool Socket::open(const std::string& host, unsigned port) {
    static const bool started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    addrinfo hints{}, *list = nullptr;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    hints.ai_socktype = SOCK_STREAM;
    if (!started || handle_ != -1 ||
        getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) != 0)
        return false;
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> found(list, freeaddrinfo);
    const auto made = WSASocketW(list->ai_family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                 WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (made == INVALID_SOCKET)
        return false;
    u_long yes = 1;
    if (ioctlsocket(made, static_cast<long>(FIONBIO), &yes) != 0 ||
        (connect(made, list->ai_addr, static_cast<int>(list->ai_addrlen)) != 0 &&
         WSAGetLastError() != WSAEWOULDBLOCK)) {
        closesocket(made);
        return false;
    }
    handle_ = static_cast<std::intptr_t>(made);
    return true;
}

bool Socket::connected() const {
    int error = 0;
    int size = sizeof(error);
    return getsockopt(socketOf(handle_), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error),
                      &size) == 0 &&
           error == 0;
}

// WSAPoll does not report a refused connection on older versions of Windows. select does.
Socket::Wait Socket::wait(Event event, std::chrono::milliseconds limit) const {
    fd_set ready{}, failed{};
    ready.fd_count = failed.fd_count = 1;
    ready.fd_array[0] = failed.fd_array[0] = socketOf(handle_);
    const auto clamped = std::clamp<long long>(limit.count(), 0, std::numeric_limits<int>::max());
    const timeval pause{static_cast<long>(clamped / 1000),
                        static_cast<long>(clamped % 1000 * 1000)};
    const auto count = select(0, event == Event::Read ? &ready : nullptr,
                              event == Event::Write ? &ready : nullptr, &failed, &pause);
    return count > 0 ? Wait::Ready : count == 0 ? Wait::Quiet : Wait::Broken;
}

std::optional<std::size_t> Socket::send(std::string_view data) const {
    return moved(::send(socketOf(handle_), data.data(),
                        static_cast<int>(std::min<std::size_t>(data.size(), 1 << 20)), 0));
}

std::optional<std::size_t> Socket::receive(std::span<char> buffer) const {
    const auto count = recv(socketOf(handle_), buffer.data(), static_cast<int>(buffer.size()), 0);
    return count == 0 ? std::nullopt : moved(count);
}

bool terminal(int stream) {
    DWORD mode = 0;
    const DWORD name = stream == 0   ? STD_INPUT_HANDLE
                       : stream == 1 ? STD_OUTPUT_HANDLE
                                     : STD_ERROR_HANDLE;
    return GetConsoleMode(GetStdHandle(name), &mode) != 0;
}

fs::path ownProgram() {
    return ownPath();
}

std::optional<bool> replaceOwnProgram(const char*) {
    return std::nullopt;
}

// Ctrl-C arrives as a character here, so the console always gets its settings back.
std::optional<std::string> askHidden(std::string_view prompt) {
    auto* const console = GetStdHandle(STD_INPUT_HANDLE);
    DWORD before = 0;
    if (!GetConsoleMode(console, &before))
        return std::nullopt;
    SetConsoleMode(console, before & ~static_cast<DWORD>(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT |
                                                         ENABLE_PROCESSED_INPUT));
    FlushConsoleInputBuffer(console);
    std::cerr << prompt;
    std::optional<std::wstring> line{L""};
    for (wchar_t c = 0; line;) {
        DWORD count = 0;
        if (!ReadConsoleW(console, &c, 1, &count, nullptr) || count == 0 || c == 3 || c == 4)
            line.reset();
        else if (c == L'\n' || c == L'\r')
            break;
        else if (c != 8 && c != 127)
            *line += c;
        else if (!line->empty())
            line->pop_back();
    }
    SetConsoleMode(console, before);
    std::cerr << '\n';
    return line ? std::optional(fs::path(*line).string()) : std::nullopt;
}

namespace {
std::atomic<std::atomic<bool>*> interrupted = nullptr;
}

void catchInterrupt(std::atomic<bool>& flag) {
    interrupted = &flag;
    SetConsoleCtrlHandler(
        [](DWORD event) -> BOOL {
            if (interrupted.load()->exchange(true))
                return FALSE; // The second one ends the program.
            // Windows ends the program when this returns, unless it was a key.
            if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
                Sleep(4500);
            return TRUE;
        },
        TRUE);
}

} // namespace paperbridge::platform
