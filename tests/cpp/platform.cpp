// The platform layer on its own. The program starts itself as the other process.
#include <paperbridge/app/platform.hpp>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
namespace platform = paperbridge::platform;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using End = platform::Worker::End;

namespace {
std::string self;

struct Folder {
    fs::path path =
        fs::temp_directory_path() / ("paperbridge-test-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directory(path); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
    ~Folder() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

// False in Linux containers for another processor.
bool startsAreReported() {
#ifdef _WIN32
    return true;
#else
    pid_t pid = -1;
    char name[] = "/nonexistent";
    char* const words[] = {name, nullptr};
    if (posix_spawn(&pid, name, nullptr, nullptr, words, words + 1) != 0)
        return true;
    waitpid(pid, nullptr, 0);
    return false;
#endif
}

std::string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

void write(const fs::path& file, std::string_view text) {
    std::ofstream(file, std::ios::binary) << text;
}

bool until(auto done, Clock::duration limit = 10s) {
    for (const auto end = Clock::now() + limit; Clock::now() < end;
         std::this_thread::sleep_for(5ms))
        if (done())
            return true;
    return done();
}

platform::Worker work(std::vector<std::string> words, std::string_view input = {},
                      std::size_t limit = 1 << 20, Clock::duration time = 20s,
                      const std::stop_token& stop = {}) {
    words.insert(words.begin(), "--child");
    return platform::runWorker(self, words, input, limit, stop, Clock::now() + time);
}

// Adds to a file until it ends, so that others can see whether it still runs.
[[noreturn]] void beat(const fs::path& file) {
    for (;;) {
        std::ofstream(file, std::ios::app) << '.';
        std::this_thread::sleep_for(10ms);
    }
}

int child(const std::vector<std::string>& words) {
    const auto& what = words.at(0);
    if (what == "echo")
        std::cout << std::cin.rdbuf();
    else if (what == "deaf")
        std::cout << "not reading";
    else if (what == "exit")
        return std::stoi(words.at(1));
    else if (what == "flood")
        for (;;)
            std::cout << std::string(4096, 'x');
    else if (what == "sleep")
        std::this_thread::sleep_for(60s);
    else if (what == "crash")
        std::abort();
#ifndef _WIN32
    else if (what == "interrupt") {
        static std::atomic<bool> caught = false;
        platform::catchInterrupt(caught);
        for (int left = std::stoi(words.at(1)); left > 0; --left)
            kill(getpid(), SIGINT);
        poll(nullptr, 0, 100);
        return caught ? 7 : 8;
    }
#endif
    else if (what == "words") {
        for (const auto& word : words)
            std::cout << word << '\n';
    } else if (what == "keys")
        std::cout << (std::getenv("PAPERBRIDGE_API_KEY") ? "leaked" : "none");
    else if (what == "beat")
        beat(words.at(1));
    else if (what == "nest") {
        // A worker that starts another process and then hangs.
        const auto nested = platform::Program::start({self, "--child", "beat", words.at(1)});
        std::this_thread::sleep_for(60s);
    } else if (what == "save") {
        std::ofstream(words.at(1), std::ios::binary)
            << (std::getenv("PAPERBRIDGE_API_KEY") ? "leaked" : "none") << '|' << words.at(2);
    } else if (what == "lock") {
        platform::DirectoryLock lock(words.at(1));
        if (lock.acquire() != platform::DirectoryLock::State::Held)
            return 2;
        beat(words.at(2));
    }
    return 0;
}
} // namespace

TEST_CASE("a worker gets the whole input and gives the whole output") {
    std::string text(3 << 20, '\0');
    for (std::size_t i = 0; i < text.size(); ++i)
        text[i] = static_cast<char>(i * 31 + i / 257);
    const auto result = work({"echo"}, text, text.size());
    REQUIRE(result.end == End::Exited);
    CHECK(result.status == 0);
    CHECK(result.tookAll);
    CHECK(result.output == text);
    CHECK(work({"echo"}, text, text.size() - 1).end == End::TooLarge);
}

TEST_CASE("a worker that fails is told apart") {
    CHECK(work({"exit", "3"}).status == 3);
    const auto crashed = work({"crash"});
    CHECK((crashed.end == End::Broken || (crashed.end == End::Exited && crashed.status != 0)));
    const auto deaf = work({"deaf"}, std::string(4 << 20, 'x'));
    CHECK_FALSE((deaf.end == End::Exited && deaf.tookAll));
    CHECK(platform::runWorker("/nonexistent/program", {}, "", 10, {}, Clock::now() + 5s).end ==
          End::NotStarted);
}

#ifndef _WIN32
TEST_CASE("the second interrupt ends the program") {
    CHECK(work({"interrupt", "0"}).status == 8);
    CHECK(work({"interrupt", "1"}).status == 7);
    CHECK(work({"interrupt", "2"}).end == End::Broken);
}
#endif

TEST_CASE("a worker stops in time") {
    const auto start = Clock::now();
    CHECK(work({"flood"}).end == End::TooLarge);
    CHECK(work({"sleep"}, "x", 10, 300ms).end == End::TimedOut);
    std::stop_source stop;
    const std::jthread later([&] {
        std::this_thread::sleep_for(200ms);
        stop.request_stop();
    });
    CHECK(work({"sleep"}, std::string(1 << 20, 'x'), 10, 20s, stop.get_token()).end ==
          End::Cancelled);
    CHECK(Clock::now() - start < 10s);
}

TEST_CASE("a worker gets its words and no keys") {
    const std::vector<std::string> hard{"words",  "",     "two words", "a\"b",
                                        "back\\", "\\\"", "%PATH%",    "caf\u00e9 \u6cb3"};
    std::string expected;
    for (const auto& word : hard)
        expected += word + '\n';
    CHECK(work(hard).output == expected);
    CHECK(work({"keys"}).output == "none");
}

#ifdef _WIN32
// Elsewhere a process can leave the group of its worker. A job has no way out.
TEST_CASE("nothing outlives a worker") {
    const Folder folder;
    const auto pulse = folder.path / "pulse";
    const std::jthread worker(
        [&] { CHECK(work({"nest", pulse.string()}, "", 10, 3s).end == End::TimedOut); });
    REQUIRE(until([&] { return fs::exists(pulse); }));
    std::this_thread::sleep_for(3500ms);
    const auto size = fs::file_size(pulse);
    std::this_thread::sleep_for(300ms);
    CHECK(fs::file_size(pulse) == size);
}
#endif

TEST_CASE("a lock keeps others out until its holder ends") {
    using State = platform::DirectoryLock::State;
    const Folder folder;
    {
        platform::DirectoryLock first(folder.path), second(folder.path);
        CHECK(first.acquire() == State::Held);
        CHECK(second.acquire() == State::Busy);
    }
    const auto pulse = (folder.path / "pulse").string();
    auto other = platform::Program::start({self, "--child", "lock", folder.path.string(), pulse});
    REQUIRE(other);
    REQUIRE(until([&] { return fs::exists(pulse); }));
    platform::DirectoryLock mine(folder.path);
    CHECK(mine.acquire() == State::Busy);
    other->terminate();
    CHECK(until([&] { return mine.acquire() == State::Held; }));
    platform::DirectoryLock none(folder.path / "missing");
    CHECK(none.acquire() == State::Failed);
}

TEST_CASE("a staged file appears whole or not at all") {
    using Created = platform::StagedFile::Created;
    const Folder folder;
    const auto target = folder.path / "caf\u00e9.txt";
    const auto count = [&] {
        return std::distance(fs::directory_iterator(folder.path), fs::directory_iterator{});
    };
    {
        const platform::StagedFile unused(folder.path, "x-", "gone");
    }
    CHECK(count() == 0);
    CHECK(platform::StagedFile(folder.path, "x-", "one").create(target) == Created::Yes);
    CHECK(platform::StagedFile(folder.path, "x-", "two").create(target) == Created::Exists);
    CHECK(read(target) == "one");
    CHECK(platform::StagedFile(folder.path, "x-", "three").replace(target));
    CHECK(read(target) == "three");
    CHECK(platform::StagedFile(folder.path, "x-", "", target).replace(target));
    CHECK(fs::file_size(target) == 0);
    CHECK(count() == 1);
    CHECK_FALSE(platform::StagedFile(folder.path / "missing", "x-", "one").ready());
    CHECK(platform::StagedFile(folder.path, "x-", "one").create(folder.path / "no/file") ==
          Created::No);
    CHECK(platform::syncDirectory(folder.path));
    CHECK_FALSE(platform::syncDirectory(folder.path / "missing"));
}

TEST_CASE("a file can be replaced while it is read") {
    const Folder folder;
    const auto target = folder.path / "manifest";
    write(target, "0");
    const std::jthread reader([&](const std::stop_token& stop) {
        while (!stop.stop_requested())
            static_cast<void>(read(target));
    });
    for (int i = 1; i <= 50; ++i)
        CHECK(platform::StagedFile(folder.path, "x-", std::to_string(i), target).replace(target));
    CHECK(read(target) == "50");
}

TEST_CASE("a stamp changes with its file") {
    const Folder folder;
    const auto file = folder.path / "a";
    CHECK_FALSE(platform::fileStamp(file));
    write(file, "one");
    const auto first = platform::fileStamp(file);
    REQUIRE(first);
    CHECK(first->size == 3);
    CHECK(platform::fileStamp(file) == first);
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    CHECK(now - first->modified < 1min);
    CHECK(first->modified - now < 1min);
    CHECK(platform::StagedFile(folder.path, "x-", "two").replace(file));
    CHECK(platform::fileStamp(file) != first);
}

TEST_CASE("a started program is on its own") {
    const Folder folder;
    const auto file = folder.path / "saved";
    auto program = platform::Program::start(
        {self, "--child", "save", file.string(), "https://example.org/?a=1&b=\"2\" %PATH%"});
    REQUIRE(program);
    std::optional<int> status;
    CHECK(until([&] { return (status = program->ended()).has_value(); }));
    CHECK(status == 0);
    CHECK(read(file) == "none|https://example.org/?a=1&b=\"2\" %PATH%");
    CHECK_FALSE(platform::Program::start({"/nonexistent/program"}));
    if (startsAreReported())
        CHECK_FALSE(platform::Program::start({"paperbridge-no-such-program"}));
    else
        WARN("this system does not report that a program is missing");
    const auto script = folder.path / "open.bat";
    write(script, "echo > ran\r\n");
#ifdef _WIN32
    CHECK_FALSE(platform::Program::start({script.string(), "x"}));
#endif
}

#ifdef _WIN32
TEST_CASE("Chrome is found by the window of its profile") {
    const Folder folder;
    CHECK_FALSE(platform::profileHolder(folder.path));
    WNDCLASSW kind{};
    kind.lpfnWndProc = DefWindowProcW;
    kind.lpszClassName = L"Chrome_MessageWindow";
    REQUIRE(RegisterClassW(&kind));
    auto* const window = CreateWindowExW(0, kind.lpszClassName, folder.path.c_str(), 0, 0, 0, 0, 0,
                                         HWND_MESSAGE, nullptr, nullptr, nullptr);
    REQUIRE(window);
    CHECK(platform::profileHolder(folder.path) == GetCurrentProcessId());
    CHECK_FALSE(platform::profileHolder(folder.path / "other"));
    DestroyWindow(window);
}
#endif

TEST_CASE("folders come from the environment") {
    const Folder folder;
#ifdef _WIN32
    const auto set = [](const char* name, const std::string& value) {
        _putenv_s(name, value.c_str());
    };
    set("USERPROFILE", folder.path.string());
    set("APPDATA", (folder.path / "Roaming").string());
    CHECK(platform::configBase() == folder.path / "Roaming");
    CHECK(platform::dataBase() == folder.path / "Roaming");
    set("APPDATA", "");
    CHECK(platform::dataBase() == folder.path / "AppData/Roaming");
#else
    const auto set = [](const char* name, const std::string& value) {
        setenv(name, value.c_str(), 1);
    };
    set("HOME", folder.path.string());
    set("XDG_CONFIG_HOME", "");
    CHECK(platform::configBase() == folder.path / ".config");
#endif
    CHECK(platform::home() == folder.path);
    set("XDG_CONFIG_HOME", (folder.path / "x").string());
    CHECK(platform::configBase() == folder.path / "x");
    set("XDG_CONFIG_HOME", "relative");
    CHECK(platform::configBase() != "relative");
}

TEST_CASE("a socket reports a refused connection") {
    platform::Socket socket;
    // Port 1 is reserved and unused.
    if (socket.open("127.0.0.1", 1)) {
        using enum platform::Socket::Wait;
        auto state = Quiet;
        CHECK(until(
            [&] { return (state = socket.wait(platform::Socket::Event::Write, 40ms)) != Quiet; }));
        CHECK_FALSE((state == Ready && socket.connected()));
    }
}

TEST_CASE("link checks fail closed and private append rejects symlinks") {
    const Folder folder;
    const auto base = fs::canonical(folder.path);
    const auto regular = base / "regular.txt";
    write(regular, "hello");

    CHECK_FALSE(platform::isLink(regular));
    CHECK_FALSE(platform::isLink(base / "missing.txt"));
    CHECK_FALSE(platform::hasSymlinkAncestor(base / "plain.jsonl"));
    CHECK(platform::hasSymlinkAncestor(base / "missing" / ".." / "plain.jsonl"));

    const auto priv = base / "private.jsonl";
    CHECK(platform::appendPrivateFile(priv, "{\"a\":1}\n"));
    CHECK(platform::appendPrivateFile(priv, "{\"b\":2}\n"));
    CHECK(read(priv) == "{\"a\":1}\n{\"b\":2}\n");

    const auto targetDir = base / "target-dir";
    fs::create_directory(targetDir);
    CHECK_FALSE(platform::appendPrivateFile(targetDir, "bad\n"));
    CHECK_FALSE(platform::appendPrivateFile(fs::path(priv.string() + "/"), "bad\n"));

#ifndef _WIN32
    // Mode of newly created private file must be 0600.
    struct stat st{};
    REQUIRE(stat(priv.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    // ENOTDIR path (regular_file/child) must fail closed without throwing.
    CHECK(platform::isLink(regular / "child"));
    CHECK(platform::hasSymlinkAncestor(regular / "child" / "leaf.jsonl"));

    const auto symDir = base / "sym-dir";
    fs::create_directory_symlink(targetDir, symDir);

    CHECK(platform::isLink(symDir));
    CHECK(platform::isLink(fs::path(symDir.string() + "/")));
    CHECK(platform::hasSymlinkAncestor(symDir / "nested.jsonl"));
    CHECK(platform::hasSymlinkAncestor(symDir / "sub" / "nested.jsonl"));
    CHECK(platform::hasSymlinkAncestor(base / "missing" / ".." / "sym-dir" / "nested.jsonl"));

    const auto symLeaf = base / "sym-leaf.jsonl";
    fs::create_symlink(regular, symLeaf);
    CHECK(platform::isLink(symLeaf));
    CHECK_FALSE(platform::hasSymlinkAncestor(symLeaf));

    CHECK_FALSE(platform::appendPrivateFile(symLeaf, "bad\n"));
    CHECK(read(regular) == "hello");
    CHECK_FALSE(platform::appendPrivateFile(symDir / "blocked.jsonl", "bad\n"));
    CHECK_FALSE(fs::exists(targetDir / "blocked.jsonl"));

    // Existing group/world-readable file (0644) must be rejected.
    const auto permissive = base / "permissive.jsonl";
    write(permissive, "orig\n");
    REQUIRE(chmod(permissive.c_str(), 0644) == 0);
    CHECK_FALSE(platform::appendPrivateFile(permissive, "bad\n"));
    CHECK(read(permissive) == "orig\n");

    // Hardlink (st_nlink > 1) must be rejected.
    const auto linked = base / "priv-hardlink.jsonl";
    fs::create_hard_link(priv, linked);
    CHECK_FALSE(platform::appendPrivateFile(priv, "bad\n"));
    CHECK(read(priv) == "{\"a\":1}\n{\"b\":2}\n");

    // FIFO must be rejected without blocking.
    const auto fifo = base / "audit.fifo";
    REQUIRE(mkfifo(fifo.c_str(), 0600) == 0);
    CHECK_FALSE(platform::appendPrivateFile(fifo, "bad\n"));
#endif
}

int main(int argc, char** argv) {
    platform::prepareStreams();
    self = fs::absolute(argv[0]).string();
#ifdef _WIN32
    if (!self.ends_with(".exe"))
        self += ".exe";
#endif
    if (argc > 2 && std::string_view(argv[1]) == "--child")
        return child({argv + 2, argv + argc});
#ifdef _WIN32
    _putenv_s("PAPERBRIDGE_API_KEY", "secret");
#else
    setenv("PAPERBRIDGE_API_KEY", "secret", 1);
#endif
    return Catch::Session().run(argc, argv);
}
