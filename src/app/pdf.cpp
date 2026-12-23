#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <paperbridge/app/open.hpp>
#include <paperbridge/app/pdf.hpp>
#include <paperbridge/app/policy.hpp>
#include <sys/socket.h>
#include <sys/wait.h>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
constexpr Failure unavailable{
    "pdf_extractor_unavailable",
    "The PDF reader did not start. Check pdftotext in config.toml, or remove it to use the "
    "built-in reader."};
constexpr Failure encrypted{"pdf_extraction_failed",
                            "The PDF is encrypted and needs a password. Store a copy without one."};
constexpr Failure failed{"pdf_extraction_failed",
                         "No readable PDF text. Check the document or supply indexed text."};
constexpr Failure oversized{"pdf_too_large",
                            "Use a PDF up to 64 MiB with at most 4 MiB of extracted text."};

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

struct Socket {
    int fd;
    explicit Socket(int value) : fd(value) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { close(fd); }
};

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
    bool start(int fd, const std::string& pdftotext) {
        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions))
            return false;
        posix_spawnattr_t attrs;
        if (posix_spawnattr_init(&attrs)) {
            posix_spawn_file_actions_destroy(&actions);
            return false;
        }
        short flags = POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
        // Page breaks stay in the text as form feeds. Quotes use them for page numbers.
        char name[] = "pdftotext", enc[] = "-enc", utf[] = "UTF-8", dash[] = "-";
        char own[] = "paperbridge";
        std::string mode = kPdfText;
        char* external[] = {name, enc, utf, dash, dash, nullptr};
        char* builtIn[] = {own, mode.data(), nullptr};
        const auto binary = pdftotext.empty() ? ownPath() : pdftotext;
        char** argv = pdftotext.empty() ? builtIn : external;
        char locale[] = "LC_ALL=C", path[] = "PATH=/usr/bin:/bin";
        char* env[] = {locale, path, nullptr};
        pid_t child = -1;
        const bool ok =
            !posix_spawnattr_setflags(&attrs, flags) && !posix_spawnattr_setpgroup(&attrs, 0) &&
            !posix_spawn_file_actions_adddup2(&actions, fd, STDIN_FILENO) &&
            !posix_spawn_file_actions_adddup2(&actions, fd, STDOUT_FILENO) &&
            !posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) &&
#if defined(__GLIBC__) && defined(__USE_GNU)
            !posix_spawn_file_actions_addclosefrom_np(&actions, 3) &&
#endif
            !posix_spawn(&child, binary.c_str(), &actions, &attrs, argv, env);
        posix_spawnattr_destroy(&attrs);
        posix_spawn_file_actions_destroy(&actions);
        if (ok)
            pid = child;
        return ok;
    }
};

Outcome<std::string> exchangePdf(int fd, Child& child, std::string_view input, std::stop_token stop,
                                 Clock::time_point deadline) {
    std::string output;
    std::array<char, 32768> buffer;
    // A single full-duplex socket avoids blocking on either a full input or output pipe.
    bool eof = false;
    for (;;) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return std::unexpected(kTimeout);
        if (eof) {
            int status = 0;
            auto done = waitpid(child.pid, &status, WNOHANG);
            if (done == child.pid) {
                child.pid = -1;
                if (WIFEXITED(status) && WEXITSTATUS(status) == kPdfEncrypted)
                    return std::unexpected(encrypted);
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                    return std::unexpected(failed);
                output.resize(output.find_last_not_of(" \t\n\r\f") + 1);
                if (output.empty() || !input.empty())
                    return std::unexpected(failed);
                return output;
            }
            if (done < 0 && errno != EINTR)
                return std::unexpected(failed);
        }
        pollfd event{eof ? -1 : fd, static_cast<short>(POLLIN | (input.empty() ? 0 : POLLOUT)), 0};
        const int ready =
            poll(&event, 1, static_cast<int>(std::min<decltype(left)>(left, eof ? 2 : 40)));
        if (ready < 0 && errno != EINTR)
            return std::unexpected(failed);
        if (ready <= 0)
            continue;
        if (event.revents & (POLLIN | POLLHUP | POLLERR)) {
            auto n = recv(fd, buffer.data(), buffer.size(), 0);
            if (n > 0) {
                if (output.size() + n > 4 * 1024 * 1024)
                    return std::unexpected(oversized);
                output.append(buffer.data(), n);
            } else if (n == 0 || errno == ECONNRESET)
                eof = true;
            else if (errno != EINTR && errno != EAGAIN)
                return std::unexpected(failed);
        }
        if (!eof && !input.empty() && (event.revents & POLLOUT)) {
            int flags = 0;
#ifdef MSG_NOSIGNAL
            flags = MSG_NOSIGNAL;
#endif
            auto sent = send(fd, input.data(), std::min(input.size(), buffer.size()), flags);
            if (sent > 0)
                input.remove_prefix(sent);
            else if (sent < 0 && errno != EINTR && errno != EAGAIN)
                return std::unexpected(failed);
            if (input.empty())
                shutdown(fd, SHUT_WR);
        }
    }
}
} // namespace

Outcome<std::string> extractPdf(std::string_view bytes, std::stop_token stop,
                                Clock::time_point deadline) {
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (Clock::now() >= deadline)
        return std::unexpected(kTimeout);
    if (bytes.size() > 64 * 1024 * 1024)
        return std::unexpected(oversized);
    if (!bytes.starts_with("%PDF-"))
        return std::unexpected(failed);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
        return std::unexpected(failed);
    Socket parent(pair[0]);
    Child child;
    {
        Socket worker(pair[1]);
        if (parent.fd <= 2 || worker.fd <= 2 || fcntl(parent.fd, F_SETFD, FD_CLOEXEC) ||
            fcntl(worker.fd, F_SETFD, FD_CLOEXEC) || fcntl(parent.fd, F_SETFL, O_NONBLOCK))
            return std::unexpected(failed);
#ifdef SO_NOSIGPIPE
        int one = 1;
        if (setsockopt(parent.fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)))
            return std::unexpected(failed);
#endif
        if (!child.start(worker.fd, pdfExtractor()))
            return std::unexpected(unavailable);
    }
    auto output = exchangePdf(parent.fd, child, bytes, stop, deadline);
    if (!output)
        return output;
    // Validate the complete output even for requests that only read headings.
    auto checked = readPage(*output, 0, 1, stop);
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (Clock::now() >= deadline)
        return std::unexpected(kTimeout);
    if (!checked || output->contains('\0'))
        return std::unexpected(failed);
    return output;
}
} // namespace paperbridge
