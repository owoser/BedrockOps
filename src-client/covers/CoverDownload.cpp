#include "CoverDownload.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <string_view>

namespace bedrockops::covers::detail {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Network {
    WSADATA ws{};
    bool const winsock = WSAStartup(MAKEWORD(2, 2), &ws) == 0;
    bool const curl = winsock && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    ~Network() {
        if (curl) curl_global_cleanup();
        if (winsock) WSACleanup();
    }
};

struct Address {
    int family{};
    std::array<std::uint8_t, 16> bytes{};
    std::string text;
};

bool localInterfaceAddress(int family, std::array<std::uint8_t, 16> const& bytes) {
    // A globally allocated address can still belong to this PC. Do not connect to it.
    MIB_UNICASTIPADDRESS_TABLE* table{};
    if (GetUnicastIpAddressTable(static_cast<ADDRESS_FAMILY>(family), &table) != NO_ERROR || !table) return true;
    std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, decltype(&FreeMibTable)> owned(table, &FreeMibTable);
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        auto const& local = table->Table[i].Address;
        if (local.si_family != family) continue;
        if (family == AF_INET && std::memcmp(&local.Ipv4.sin_addr, bytes.data(), 4) == 0) return true;
        if (family == AF_INET6 && std::memcmp(&local.Ipv6.sin6_addr, bytes.data(), 16) == 0) return true;
    }
    return false;
}

std::optional<Address> publicAddress(sockaddr const* addr, std::size_t len, std::uint16_t port, bool formatText) {
    if (!addr || len < sizeof(addr->sa_family)) return {};
    Address out;
    out.family = addr->sa_family;
    std::array<char, INET6_ADDRSTRLEN> text{};
    if (out.family == AF_INET && len >= sizeof(sockaddr_in)) {
        auto const* a = reinterpret_cast<sockaddr_in const*>(addr);
        std::array<std::uint8_t, 4> bytes{};
        std::memcpy(bytes.data(), &a->sin_addr, bytes.size());
        if (ntohs(a->sin_port) != port || !isPublicIpv4(bytes)) return {};
        std::ranges::copy(bytes, out.bytes.begin());
        if (formatText && !InetNtopA(AF_INET, &a->sin_addr, text.data(), text.size())) return {};
    } else if (out.family == AF_INET6 && len >= sizeof(sockaddr_in6)) {
        auto const* a = reinterpret_cast<sockaddr_in6 const*>(addr);
        std::memcpy(out.bytes.data(), &a->sin6_addr, out.bytes.size());
        if (a->sin6_scope_id != 0 || ntohs(a->sin6_port) != port || !isPublicIpv6(out.bytes)) return {};
        if (formatText && !InetNtopA(AF_INET6, &a->sin6_addr, text.data(), text.size())) return {};
    } else return {};
    if (localInterfaceAddress(out.family, out.bytes)) return {};
    if (formatText) out.text = text.data();
    return out;
}

std::vector<Address> resolve(RemoteUrl const& url, std::function<bool()> const& cancelled) {
    ADDRINFOEXW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    // The trailing dot prevents appending private DNS search suffixes. TLS/Host still use the original name.
    std::wstring hostname(url.host.begin(), url.host.end());
    hostname.push_back(L'.');
    auto const port = std::to_wstring(url.port);
    PADDRINFOEXW results{};
    HANDLE cancelHandle{};
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) return {};
    auto const until = Clock::now() + 3s;
    auto rc = GetAddrInfoExW(hostname.c_str(), port.c_str(), NS_DNS, nullptr, &hints, &results, nullptr,
                             &overlapped, nullptr, &cancelHandle);
    if (rc == WSA_IO_PENDING) {
        DWORD wait;
        do { wait = WaitForSingleObject(overlapped.hEvent, 50); }
        while (wait == WAIT_TIMEOUT && !cancelled() && Clock::now() < until);
        if (wait != WAIT_OBJECT_0) {
            // OVERLAPPED and the result pointer must outlive the cancellation completion.
            GetAddrInfoExCancel(&cancelHandle);
            WaitForSingleObject(overlapped.hEvent, INFINITE);
        }
        rc = GetAddrInfoExOverlappedResult(&overlapped);
    }
    CloseHandle(overlapped.hEvent);
    std::unique_ptr<ADDRINFOEXW, decltype(&FreeAddrInfoExW)> owned(results, &FreeAddrInfoExW);
    if (rc || cancelled() || Clock::now() >= until) return {};
    std::vector<Address> pinned;
    for (auto* ai = results; ai && pinned.size() < 16; ai = ai->ai_next) {
        auto ip = publicAddress(ai->ai_addr, ai->ai_addrlen, url.port, true);
        if (!ip) continue; // A mixed answer cannot authorize any non-public destinations.
        if (std::ranges::any_of(pinned, [&](Address const& a) { return a.family == ip->family && a.bytes == ip->bytes; })) continue;
        pinned.push_back(std::move(*ip));
    }
    return pinned;
}

struct Transfer {
    RemoteUrl const& url;
    std::function<bool()> const& cancelled;
    std::vector<Address> const& pinned;
    std::vector<std::uint8_t> body;
    std::size_t headerBytes{};
};

curl_socket_t socketFor(void* data, curlsocktype purpose, curl_sockaddr* addr) noexcept {
    auto& t = *static_cast<Transfer*>(data);
    try {
        if (purpose != CURLSOCKTYPE_IPCXN || !addr || addr->socktype != SOCK_STREAM || t.cancelled()) return CURL_SOCKET_BAD;
        auto actual = publicAddress(&addr->addr, addr->addrlen, t.url.port, false);
        if (!actual || !std::ranges::any_of(t.pinned, [&](auto const& ip) {
                return ip.family == actual->family && ip.bytes == actual->bytes;
            })) return CURL_SOCKET_BAD;
        return socket(addr->family, addr->socktype, addr->protocol);
    } catch (...) { return CURL_SOCKET_BAD; }
}

std::size_t writeBody(char* ptr, std::size_t size, std::size_t count, void* user) noexcept {
    auto& transfer = *static_cast<Transfer*>(user);
    try {
        if (!size || count > (kMaxImageBytes - transfer.body.size()) / size || transfer.cancelled()) return 0;
        auto const n = size * count;
        auto const* p = reinterpret_cast<std::uint8_t const*>(ptr);
        transfer.body.insert(transfer.body.end(), p, p + n);
        return n;
    } catch (...) { return 0; }
}

std::size_t writeHeader(char*, std::size_t size, std::size_t count, void* user) noexcept {
    constexpr std::size_t limit = 24 * 1024;
    auto& transfer = *static_cast<Transfer*>(user);
    if (!size || count > (limit - transfer.headerBytes) / size) return 0;
    auto const n = size * count;
    transfer.headerBytes += n;
    return n;
}

int progress(void* data, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) noexcept {
    try {
        auto& transfer = *static_cast<Transfer*>(data);
        return total > static_cast<curl_off_t>(kMaxImageBytes) || now > static_cast<curl_off_t>(kMaxImageBytes)
            || transfer.cancelled() ? 1 : 0;
    } catch (...) { return 1; }
}

} // namespace

std::vector<std::uint8_t> downloadCover(RemoteUrl const& url, std::function<bool()> const& cancelled) {
    // Use a fresh easy handle with a private host cache, no remembered credentials, cookies, HSTS or Alt-Svc.
    // Windows Schannel keeps normal platform certificate/hostname validation. It is not asked for ambient client credentials.
    if (cancelled()) return {};
    Network network;
    if (!network.curl || cancelled()) return {};
    auto const pinned = resolve(url, cancelled);
    if (pinned.empty()) return {};
    std::string resolveLine = url.host + ':' + std::to_string(url.port) + ':';
    for (auto const& ip : pinned) {
        if (resolveLine.back() != ':') resolveLine += ',';
        if (ip.family == AF_INET6) resolveLine += '[';
        resolveLine += ip.text;
        if (ip.family == AF_INET6) resolveLine += ']';
    }
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> hosts(curl_slist_append(nullptr, resolveLine.c_str()), &curl_slist_free_all);
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy(curl_easy_init(), &curl_easy_cleanup);
    if (!hosts || !easy || cancelled()) return {};
    Transfer transfer{url, cancelled, pinned, {}, 0};
    auto set = [&](CURLoption option, auto value) { return curl_easy_setopt(easy.get(), option, value) == CURLE_OK; };
    if (!set(CURLOPT_URL, url.url.c_str()) || !set(CURLOPT_RESOLVE, hosts.get())
        || !set(CURLOPT_PROTOCOLS_STR, url.https ? "https" : "http")
        || !set(CURLOPT_PROXY, "") || !set(CURLOPT_PRE_PROXY, "") || !set(CURLOPT_NOPROXY, "*")
        || !set(CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED)) || !set(CURLOPT_HTTPAUTH, static_cast<long>(CURLAUTH_NONE))
        || !set(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L) || !set(CURLOPT_FOLLOWLOCATION, 0L)
        || !set(CURLOPT_HTTPGET, 1L) || !set(CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1))
        || !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L)
        || !set(CURLOPT_SSL_OPTIONS, 0L) || !set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2))
        || !set(CURLOPT_NOSIGNAL, 1L) || !set(CURLOPT_FRESH_CONNECT, 1L) || !set(CURLOPT_FORBID_REUSE, 1L)
        || !set(CURLOPT_CONNECTTIMEOUT_MS, 3500L) || !set(CURLOPT_TIMEOUT_MS, 8500L)
        || !set(CURLOPT_LOW_SPEED_LIMIT, 256L) || !set(CURLOPT_LOW_SPEED_TIME, 4L)
        || !set(CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(kMaxImageBytes))
        || !set(CURLOPT_HTTP_CONTENT_DECODING, 0L) || !set(CURLOPT_ACCEPT_ENCODING, static_cast<char const*>(nullptr))
        || !set(CURLOPT_USERAGENT, "BedrockOps-Cover/1")
        || !set(CURLOPT_OPENSOCKETFUNCTION, &socketFor) || !set(CURLOPT_OPENSOCKETDATA, &transfer)
        || !set(CURLOPT_WRITEFUNCTION, &writeBody) || !set(CURLOPT_WRITEDATA, &transfer)
        || !set(CURLOPT_HEADERFUNCTION, &writeHeader) || !set(CURLOPT_HEADERDATA, &transfer)
        || !set(CURLOPT_NOPROGRESS, 0L) || !set(CURLOPT_XFERINFOFUNCTION, &progress) || !set(CURLOPT_XFERINFODATA, &transfer)) return {};
    if (curl_easy_perform(easy.get()) != CURLE_OK || cancelled()) return {};
    long status{};
    if (curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status != 200) return {};
    return std::move(transfer.body);
}

} // namespace bedrockops::covers::detail
