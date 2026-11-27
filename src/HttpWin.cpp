#include "Http.h"
#include "Codec.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cctype>

namespace Http
{
namespace
{
std::wstring Wide(const std::string& text)
{
    if (text.empty())
    {
        return {};
    }

    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring output(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), output.data(), length);
    return output;
}

std::string Narrow(const wchar_t* text, size_t length)
{
    if (!text || !length)
    {
        return {};
    }

    const int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string output(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), output.data(), size, nullptr, nullptr);
    return output;
}

std::string Failure(const char* where)
{
    const DWORD code = GetLastError();

    switch (code)
    {
    case ERROR_WINHTTP_TIMEOUT:
        return "Request timed out";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return "Host name could not be resolved";
    case ERROR_WINHTTP_CANNOT_CONNECT:
        return "Could not connect to the server";
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return "Connection was reset";
    case ERROR_WINHTTP_SECURE_FAILURE:
        return "TLS certificate or handshake failed";
    case ERROR_WINHTTP_OPERATION_CANCELLED:
        return "Request cancelled";
    default:
        return std::string(where) + " failed (" + std::to_string(code) + ")";
    }
}

struct WinsockInit
{
    WinsockInit()
    {
        WSADATA data;
        ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }

    ~WinsockInit()
    {
        if (ready)
        {
            WSACleanup();
        }
    }

    bool ready = false;
};

bool ResolvesPrivate(const std::string& host, std::string& error)
{
    static WinsockInit winsock;

    if (!winsock.ready)
    {
        error = "Networking is unavailable";
        return true;
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;

    if (getaddrinfo(host.c_str(), nullptr, &hints, &results) != 0 || !results)
    {
        error = "Host name could not be resolved";
        return true;
    }

    bool blocked = false;

    for (auto* entry = results; entry; entry = entry->ai_next)
    {
        if (entry->ai_family == AF_INET)
        {
            const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ai_addr);
            blocked = blocked || Codec::IsPrivateIPv4(ntohl(address->sin_addr.s_addr));
        }
        else if (entry->ai_family == AF_INET6)
        {
            const auto* address = reinterpret_cast<const sockaddr_in6*>(entry->ai_addr);
            blocked = blocked || Codec::IsPrivateIPv6(address->sin6_addr.s6_addr);
        }
    }

    freeaddrinfo(results);

    if (blocked)
    {
        error = "Private and local network addresses are blocked (set allow_private in http.cfg to allow)";
    }

    return blocked;
}

struct Handle
{
    HINTERNET value = nullptr;

    Handle() = default;

    explicit Handle(HINTERNET handle) : value(handle)
    {
    }

    ~Handle()
    {
        if (value)
        {
            WinHttpCloseHandle(value);
        }
    }

    Handle(const Handle&) = delete;

    Handle& operator=(const Handle&) = delete;
};

} // namespace

void Cancel::Abort()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_aborted = true;

    if (m_handle)
    {
        WinHttpCloseHandle(static_cast<HINTERNET>(m_handle));
        m_handle = nullptr;
    }
}

bool Cancel::Attach(void* handle)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if (m_aborted)
    {
        return false;
    }

    m_handle = handle;
    return true;
}

void Cancel::Detach(void* handle)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if (m_handle == handle)
    {
        WinHttpCloseHandle(static_cast<HINTERNET>(handle));
        m_handle = nullptr;
    }
}

Response Perform(const Request& input, const Policy& policy, Cancel& cancel)
{
    Response response;
    const auto started = std::chrono::steady_clock::now();
    const auto finish = [&response, started]()
    {
        response.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return response;
    };

    Handle session(WinHttpOpen(L"Legacy-Addon-HTTP/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));

    if (!session.value)
    {
        session.value = WinHttpOpen(L"Legacy-Addon-HTTP/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }

    if (!session.value)
    {
        response.error = Failure("WinHttpOpen");
        return finish();
    }

    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(session.value, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

    std::string method = input.method;
    std::string body = input.body;
    bool hasBody = input.hasBody;
    bool sensitiveHeaders = true;
    std::string current = input.url;
    const int timeout = std::clamp(input.timeoutSeconds, 1, 60) * 1000;

    for (int hop = 0; hop <= 5; ++hop)
    {
        if (cancel.Aborted())
        {
            response.error = "Request cancelled";
            return finish();
        }

        const auto problem = CheckTarget(current, policy);

        if (!problem.empty())
        {
            response.error = problem;
            return finish();
        }

        const auto url = *Codec::ParseUrl(current);
        std::string resolveError;

        if (!policy.allowPrivate && ResolvesPrivate(url.host, resolveError))
        {
            response.error = resolveError;
            return finish();
        }

        Handle connection(WinHttpConnect(session.value, Wide(url.host).c_str(), url.port, 0));

        if (!connection.value)
        {
            response.error = Failure("WinHttpConnect");
            return finish();
        }

        HINTERNET request = WinHttpOpenRequest(connection.value, Wide(method).c_str(), Wide(url.path).c_str(), nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, url.scheme == "https" ? WINHTTP_FLAG_SECURE : 0);

        if (!request)
        {
            response.error = Failure("WinHttpOpenRequest");
            return finish();
        }

        if (!cancel.Attach(request))
        {
            WinHttpCloseHandle(request);
            response.error = "Request cancelled";
            return finish();
        }

        const auto release = [&cancel, request]()
        {
            cancel.Detach(request);
        };

        DWORD disable = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
        WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout);

        std::wstring headerText;
        bool hasUserAgent = false;

        for (const auto& header : input.headers)
        {
            std::string lower = header.first;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char character)
            {
                return static_cast<char>(std::tolower(character));
            });

            if (!sensitiveHeaders && (lower == "authorization" || lower == "cookie" || lower == "proxy-authorization"))
            {
                continue;
            }

            if ((lower == "content-type" || lower == "content-length") && !hasBody)
            {
                continue;
            }

            hasUserAgent = hasUserAgent || lower == "user-agent";
            headerText += Wide(header.first + ": " + header.second + "\r\n");
        }

        if (!hasUserAgent)
        {
            headerText += L"User-Agent: Legacy-Addon-HTTP/1.0\r\n";
        }

        const BOOL sent = WinHttpSendRequest(request, headerText.c_str(), static_cast<DWORD>(-1L),
            hasBody && !body.empty() ? const_cast<char*>(body.data()) : WINHTTP_NO_REQUEST_DATA,
            hasBody ? static_cast<DWORD>(body.size()) : 0, hasBody ? static_cast<DWORD>(body.size()) : 0, 0);

        if (!sent || !WinHttpReceiveResponse(request, nullptr))
        {
            response.error = cancel.Aborted() ? "Request cancelled" : Failure("Request");
            release();
            return finish();
        }

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
            WINHTTP_NO_HEADER_INDEX);

        response.status = static_cast<int>(status);
        response.headers.clear();
        response.finalUrl = url.ToString();

        DWORD rawSize = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &rawSize,
            WINHTTP_NO_HEADER_INDEX);
        std::string location;

        if (rawSize)
        {
            std::vector<wchar_t> raw(rawSize / sizeof(wchar_t) + 1);

            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &rawSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                const auto text = Narrow(raw.data(), rawSize / sizeof(wchar_t));
                size_t start = text.find("\r\n");
                start = start == std::string::npos ? text.size() : start + 2;

                while (start < text.size())
                {
                    size_t end = text.find("\r\n", start);

                    if (end == std::string::npos)
                    {
                        end = text.size();
                    }

                    const auto line = text.substr(start, end - start);
                    const auto colon = line.find(':');

                    if (colon != std::string::npos && response.headers.size() < 128)
                    {
                        std::string key = line.substr(0, colon);
                        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char character)
                        {
                            return static_cast<char>(std::tolower(character));
                        });
                        auto value = line.substr(colon + 1);
                        value.erase(0, value.find_first_not_of(' '));
                        bool merged = false;

                        for (auto& existing : response.headers)
                        {
                            if (existing.first == key)
                            {
                                existing.second += ", " + value;
                                merged = true;
                                break;
                            }
                        }

                        if (!merged)
                        {
                            response.headers.emplace_back(key, value);
                        }

                        if (key == "location")
                        {
                            location = value;
                        }
                    }

                    start = end + 2;
                }
            }
        }

        const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;

        if (redirect && !location.empty())
        {
            release();

            if (hop == 5)
            {
                response.error = "Too many redirects";
                return finish();
            }

            const auto next = Codec::ResolveLocation(url, location);

            if (!next)
            {
                response.error = "Invalid redirect location";
                return finish();
            }

            if (url.scheme == "https" && next->scheme == "http")
            {
                response.error = "Refused redirect from https to http";
                return finish();
            }

            sensitiveHeaders = sensitiveHeaders && url.host == next->host && url.port == next->port && url.scheme == next->scheme;

            if (status == 303 || ((status == 301 || status == 302) && method != "GET" && method != "HEAD"))
            {
                method = status == 303 && method == "HEAD" ? "HEAD" : "GET";
                body.clear();
                hasBody = false;
            }

            current = next->ToString();
            continue;
        }

        response.body.clear();

        while (method != "HEAD")
        {
            DWORD available = 0;

            if (!WinHttpQueryDataAvailable(request, &available))
            {
                response.error = cancel.Aborted() ? "Request cancelled" : Failure("Read");
                release();
                return finish();
            }

            if (!available)
            {
                break;
            }

            if (response.body.size() + available > input.maxSize)
            {
                response.error = "Response is larger than maxSize (" + std::to_string(input.maxSize) + " bytes)";
                release();
                return finish();
            }

            const size_t offset = response.body.size();
            response.body.resize(offset + available);
            DWORD read = 0;

            if (!WinHttpReadData(request, response.body.data() + offset, available, &read))
            {
                response.error = cancel.Aborted() ? "Request cancelled" : Failure("Read");
                release();
                return finish();
            }

            response.body.resize(offset + read);
        }

        release();
        response.ok = true;
        return finish();
    }

    response.error = "Too many redirects";
    return finish();
}

} // namespace Http
