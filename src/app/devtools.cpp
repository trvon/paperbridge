#include "devtools.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <netdb.h>
#include <poll.h>
#include <random>
#include <unistd.h>
#include <utility>
#include <curl/curl.h>
#include <sys/socket.h>

namespace paperbridge {
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
constexpr std::size_t maxMessage = 32 * 1024 * 1024;
constexpr Failure unreachable{"browser_unavailable", "No Chrome DevTools endpoint answered."};
constexpr Failure broken{"browser_protocol",
                         "The browser closed or broke the DevTools connection."};
constexpr Failure refused{"browser_command", "The browser refused a DevTools command."};
constexpr Failure notLoopback{
    "invalid_input", "--cdp-url must be a loopback http:// or ws:// address such as "
                     "http://127.0.0.1:9222; Paperbridge does not attach to a remote browser"};

std::string part(CURLU* url, CURLUPart key) {
    char* raw = nullptr;
    if (curl_url_get(url, key, &raw, 0) != CURLUE_OK)
        return {};
    std::unique_ptr<char, decltype(&curl_free)> owned(raw, curl_free);
    return raw;
}

size_t collect(char* data, size_t size, size_t count, void* context) noexcept {
    auto& body = *static_cast<std::string*>(context);
    if (size != 1 || body.size() + count > 65536)
        return 0;
    try {
        body.append(data, count);
        return count;
    } catch (...) {
        return 0;
    }
}

// Asks an http:// endpoint for its websocket. The answer must stay on this machine too.
Outcome<BrowserAddress> discover(const BrowserAddress& address, std::stop_token stop,
                                 Clock::time_point deadline) {
    std::string body;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(curl_easy_init(), curl_easy_cleanup);
    const auto host = address.host.contains(':') ? "[" + address.host + "]" : address.host;
    const auto url = "http://" + host + ":" + std::to_string(address.port) + "/json/version";
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (left <= 0)
        return std::unexpected(kTimeout);
    auto* handle = client.get();
    if (!handle || curl_easy_setopt(handle, CURLOPT_URL, url.c_str()) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_PROXY, "") != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, std::min<long>(left, 5000)) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, collect) != CURLE_OK ||
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body) != CURLE_OK)
        return std::unexpected(unreachable);
    long status = 0;
    const auto sent = curl_easy_perform(handle);
    if (stop.stop_requested())
        return std::unexpected(kCancelled);
    if (sent != CURLE_OK ||
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status != 200)
        return std::unexpected(unreachable);
    const auto version = Json::parse(body, nullptr, false);
    if (!version.is_object() || !version.contains("webSocketDebuggerUrl") ||
        !version.at("webSocketDebuggerUrl").is_string())
        return std::unexpected(unreachable);
    auto found = browserAddress(version.at("webSocketDebuggerUrl").get<std::string>());
    if (!found || found->socketPath.empty())
        return std::unexpected(unreachable);
    return found;
}
} // namespace

Outcome<BrowserAddress> browserAddress(const std::string& text) {
    if (!text.contains("://"))
        return std::unexpected(
            Failure{"invalid_input", "--cdp-url is not a valid URL: relative URL without a base"});
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url ||
        curl_url_set(url.get(), CURLUPART_URL, text.c_str(), CURLU_NON_SUPPORT_SCHEME) != CURLUE_OK)
        return std::unexpected(notLoopback);
    if (!part(url.get(), CURLUPART_USER).empty() || !part(url.get(), CURLUPART_PASSWORD).empty())
        return std::unexpected(Failure{"invalid_input", "--cdp-url must not contain credentials"});
    const auto scheme = part(url.get(), CURLUPART_SCHEME);
    if (scheme != "http" && scheme != "ws")
        return std::unexpected(notLoopback);
    BrowserAddress result;
    const auto host = part(url.get(), CURLUPART_HOST);
    // A name is never looked up, so it cannot lead to another machine.
    if (host == "localhost")
        result.host = "127.0.0.1";
    else if (host == "[::1]")
        result.host = "::1";
    else {
        std::array<unsigned char, 4> bytes{};
        const auto* at = host.data();
        const auto* end = at + host.size();
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            auto [next, error] = std::from_chars(at, end, bytes[i]);
            if (error != std::errc{} || (i < 3 ? next == end || *next != '.' : next != end))
                return std::unexpected(notLoopback);
            at = next + (i < 3);
        }
        if (bytes[0] != 127)
            return std::unexpected(notLoopback);
        result.host = host;
    }
    const auto port = part(url.get(), CURLUPART_PORT);
    result.port = 80;
    if (!port.empty())
        std::from_chars(port.data(), port.data() + port.size(), result.port);
    if (scheme == "ws") {
        result.socketPath = part(url.get(), CURLUPART_PATH);
        const auto& path = result.socketPath;
        if (path.empty() || !std::ranges::all_of(path, [](char c) { return c > ' ' && c < 127; }))
            return std::unexpected(notLoopback);
    }
    return result;
}

DevTools::~DevTools() {
    if (fd_ >= 0)
        close(fd_);
}

Outcome<void> DevTools::ready(short event, std::stop_token stop, Time deadline) const {
    for (;;) {
        if (stop.stop_requested())
            return std::unexpected(kCancelled);
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return std::unexpected(kTimeout);
        pollfd wait{fd_, event, 0};
        const auto count = poll(&wait, 1, static_cast<int>(std::min<decltype(left)>(left, 40)));
        if (count > 0)
            return {};
        if (count < 0 && errno != EINTR)
            return std::unexpected(broken);
    }
}

Outcome<void> DevTools::send(std::string_view data, std::stop_token stop, Time deadline) {
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (!data.empty()) {
        const auto count = ::send(fd_, data.data(), data.size(), flags);
        if (count > 0)
            data.remove_prefix(static_cast<std::size_t>(count));
        else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (auto wait = ready(POLLOUT, stop, deadline); !wait)
                return wait;
        } else if (errno != EINTR)
            return std::unexpected(broken);
    }
    return {};
}

// Reads until at least size bytes are buffered.
Outcome<void> DevTools::fill(std::size_t size, std::stop_token stop, Time deadline) {
    std::array<char, 65536> buffer;
    while (input_.size() < size) {
        const auto count = recv(fd_, buffer.data(), buffer.size(), 0);
        if (count > 0)
            input_.append(buffer.data(), static_cast<std::size_t>(count));
        else if (count == 0)
            return std::unexpected(broken);
        else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (auto wait = ready(POLLIN, stop, deadline); !wait)
                return wait;
        } else if (errno != EINTR)
            return std::unexpected(broken);
    }
    return {};
}

Outcome<void> DevTools::connect(BrowserAddress address, std::stop_token stop, Time deadline) {
    if (address.socketPath.empty()) {
        auto found = discover(address, stop, deadline);
        if (!found)
            return std::unexpected(found.error());
        address = std::move(*found);
    }
    addrinfo hints{}, *list = nullptr;
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
    hints.ai_socktype = SOCK_STREAM;
    const auto port = std::to_string(address.port);
    if (getaddrinfo(address.host.c_str(), port.c_str(), &hints, &list) != 0)
        return std::unexpected(unreachable);
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owned(list, freeaddrinfo);
    fd_ = socket(list->ai_family, SOCK_STREAM, 0);
    if (fd_ < 0 || fcntl(fd_, F_SETFD, FD_CLOEXEC) || fcntl(fd_, F_SETFL, O_NONBLOCK))
        return std::unexpected(unreachable);
#ifdef SO_NOSIGPIPE
    const int one = 1;
    if (setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)))
        return std::unexpected(unreachable);
#endif
    if (::connect(fd_, list->ai_addr, list->ai_addrlen) != 0) {
        if (errno != EINPROGRESS)
            return std::unexpected(unreachable);
        if (auto wait = ready(POLLOUT, stop, deadline); !wait)
            return wait;
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &size) || error)
            return std::unexpected(unreachable);
    }
    // No Origin header: Chrome refuses pages, and a page always sends one. The key only guards
    // against caches between the two ends, and there are none on loopback.
    const auto host = address.host.contains(':') ? "[" + address.host + "]" : address.host;
    const auto request = "GET " + address.socketPath + " HTTP/1.1\r\nHost: " + host + ":" + port +
                         "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         "Sec-WebSocket-Version: 13\r\n"
                         "Sec-WebSocket-Key: cGFwZXJicmlkZ2UtY3BwIQ==\r\n\r\n";
    if (auto sent = send(request, stop, deadline); !sent)
        return sent;
    std::size_t end;
    while ((end = input_.find("\r\n\r\n")) == input_.npos) {
        if (input_.size() > 16384)
            return std::unexpected(unreachable);
        if (auto more = fill(input_.size() + 1, stop, deadline); !more)
            return more;
    }
    if (!input_.starts_with("HTTP/1.1 101 "))
        return std::unexpected(unreachable);
    input_.erase(0, end + 4);
    return {};
}

Outcome<void> DevTools::frame(int opcode, std::string_view data, std::stop_token stop,
                              Time deadline) {
    std::string out(1, static_cast<char>(0x80 | opcode));
    const auto size = data.size();
    const int wide = size < 126 ? 0 : size < 65536 ? 2 : 8;
    out += static_cast<char>(0x80 | (wide == 0 ? size : wide == 2 ? 126 : 127));
    for (int i = wide - 1; i >= 0; --i)
        out += static_cast<char>(static_cast<std::uint64_t>(size) >> (8 * i));
    std::random_device random;
    const auto mask = random();
    for (int i = 0; i < 4; ++i)
        out += static_cast<char>(mask >> (8 * i));
    for (std::size_t i = 0; i < size; ++i)
        out += static_cast<char>(data[i] ^ static_cast<char>(mask >> (8 * (i % 4))));
    return send(out, stop, deadline);
}

Outcome<std::string> DevTools::message(std::stop_token stop, Time deadline) {
    // Kept across calls, so a command that times out does not lose its place.
    for (;;) {
        if (auto head = fill(2, stop, deadline); !head)
            return std::unexpected(head.error());
        const auto first = static_cast<unsigned char>(input_[0]);
        const auto second = static_cast<unsigned char>(input_[1]);
        const int opcode = first & 0x0f;
        const std::size_t wide = (second & 0x7f) == 126 ? 2 : (second & 0x7f) == 127 ? 8 : 0;
        if ((first & 0x70) || (second & 0x80))
            return std::unexpected(broken);
        if (auto head = fill(2 + wide, stop, deadline); !head)
            return std::unexpected(head.error());
        std::uint64_t size = wide ? 0 : second & 0x7f;
        for (std::size_t i = 0; i < wide; ++i)
            size = size << 8 | static_cast<unsigned char>(input_[2 + i]);
        if (size > maxMessage || partial_.size() + size > maxMessage)
            return std::unexpected(broken);
        if (auto body = fill(2 + wide + size, stop, deadline); !body)
            return std::unexpected(body.error());
        const auto data = input_.substr(2 + wide, size);
        input_.erase(0, 2 + wide + size);
        if (opcode == 9) {
            if (auto pong = frame(10, data, stop, deadline); !pong)
                return std::unexpected(pong.error());
        } else if (opcode <= 1) {
            partial_ += data;
            if (first & 0x80)
                return std::exchange(partial_, {});
        } else if (opcode != 10)
            return std::unexpected(broken);
    }
}

Outcome<Json> DevTools::call(const std::string& session, const char* method, Json params,
                             std::stop_token stop, Time deadline) {
    const auto id = ++next_;
    Json command = {{"id", id}, {"method", method}, {"params", std::move(params)}};
    if (!session.empty())
        command["sessionId"] = session;
    if (auto sent = frame(1, command.dump(), stop, deadline); !sent)
        return std::unexpected(sent.error());
    for (;;) {
        auto text = message(stop, deadline);
        if (!text)
            return std::unexpected(text.error());
        auto reply = Json::parse(*text, nullptr, false);
        if (!reply.is_object())
            return std::unexpected(broken);
        // Skip events, and late replies to a command that timed out.
        if (!reply.contains("id") || reply.at("id") != id)
            continue;
        if (!reply.contains("result") || !reply.at("result").is_object())
            return std::unexpected(refused);
        return std::move(reply.at("result"));
    }
}
} // namespace paperbridge
