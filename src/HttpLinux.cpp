#include "Http.h"
#include "Codec.h"

#include <curl/curl.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <limits>

namespace Http
{
namespace
{
struct CurlRuntime
{
    const CURLcode result = curl_global_init(CURL_GLOBAL_DEFAULT);
    ~CurlRuntime()
    {
        if (result == CURLE_OK)
        {
            curl_global_cleanup();
        }
    }
};

struct Transfer
{
    Response& response;
    const Request& request;
    const Policy& policy;
    Cancel& cancel;
    std::string location;
    size_t headerBytes = 0;
    bool privatePeer = false;
};

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return text;
}

size_t ReadBody(char* data, size_t size, size_t count, void* context) noexcept
{
    auto& transfer = *static_cast<Transfer*>(context);
    try
    {
        if (transfer.cancel.Aborted() || (size && count > std::numeric_limits<size_t>::max() / size))
        {
            return 0;
        }
        const size_t bytes = size * count;
        if (bytes > transfer.request.maxSize - std::min(transfer.request.maxSize, transfer.response.body.size()))
        {
            transfer.response.error = "Response is larger than maxSize (" + std::to_string(transfer.request.maxSize) + " bytes)";
            return 0;
        }
        transfer.response.body.append(data, bytes);
        return bytes;
    }
    catch (...)
    {
        return 0;
    }
}

size_t ReadHeader(char* data, size_t size, size_t count, void* context) noexcept
{
    auto& transfer = *static_cast<Transfer*>(context);
    try
    {
        if (transfer.cancel.Aborted() || (size && count > std::numeric_limits<size_t>::max() / size))
        {
            return 0;
        }
        const size_t bytes = size * count;
        if (bytes > 65536 - transfer.headerBytes)
        {
            transfer.response.error = "Response headers are too large";
            return 0;
        }
        transfer.headerBytes += bytes;
        std::string line(data, bytes);
        if (line.rfind("HTTP/", 0) == 0)
        {
            transfer.response.headers.clear();
            transfer.location.clear();
        }
        const auto colon = line.find(':');
        if (colon != std::string::npos)
        {
            auto key = Lower(line.substr(0, colon));
            auto value = line.substr(colon + 1);
            const auto first = value.find_first_not_of(" \t");
            value = first == std::string::npos ? std::string() : value.substr(first);
            const auto last = value.find_last_not_of(" \t\r\n");
            value = last == std::string::npos ? std::string() : value.substr(0, last + 1);
            if (key == "location")
            {
                transfer.location = value;
            }
            auto existing = std::find_if(transfer.response.headers.begin(), transfer.response.headers.end(),
                [&key](const auto& header) { return header.first == key; });
            if (existing != transfer.response.headers.end())
            {
                existing->second += ", " + value;
            }
            else if (transfer.response.headers.size() < 128)
            {
                transfer.response.headers.emplace_back(std::move(key), std::move(value));
            }
        }
        return bytes;
    }
    catch (...)
    {
        return 0;
    }
}

int Progress(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<Cancel*>(context)->Aborted() ? 1 : 0;
}

curl_socket_t OpenSocket(void* context, curlsocktype, curl_sockaddr* address)
{
    auto& transfer = *static_cast<Transfer*>(context);
    if (transfer.cancel.Aborted())
    {
        return CURL_SOCKET_BAD;
    }
    if (!transfer.policy.allowPrivate)
    {
        bool blocked = true;
        if (address->family == AF_INET)
        {
            const auto* peer = reinterpret_cast<const sockaddr_in*>(&address->addr);
            blocked = Codec::IsPrivateIPv4(ntohl(peer->sin_addr.s_addr));
        }
        else if (address->family == AF_INET6)
        {
            const auto* peer = reinterpret_cast<const sockaddr_in6*>(&address->addr);
            blocked = Codec::IsPrivateIPv6(peer->sin6_addr.s6_addr);
        }
        if (blocked)
        {
            transfer.privatePeer = true;
            return CURL_SOCKET_BAD;
        }
    }
    return socket(address->family, address->socktype, address->protocol);
}
} // namespace

void Cancel::Abort()
{
    m_aborted = true;
}

bool Cancel::Attach(void*)
{
    return !Aborted();
}

void Cancel::Detach(void*)
{
}

Response Perform(const Request& input, const Policy& policy, Cancel& cancel)
{
    Response response;
    const auto started = std::chrono::steady_clock::now();
    const auto finish = [&]()
    {
        response.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return response;
    };
    static CurlRuntime runtime;
    if (runtime.result != CURLE_OK)
    {
        response.error = "HTTP networking could not initialize";
        return finish();
    }
    std::string current = input.url;
    std::string method = input.method;
    std::string body = input.body;
    bool hasBody = input.hasBody;
    bool sensitiveHeaders = true;
    for (int hop = 0; hop <= 5; ++hop)
    {
        if (cancel.Aborted())
        {
            response.error = "Request cancelled";
            return finish();
        }
        response.error = CheckTarget(current, policy);
        if (!response.error.empty())
        {
            return finish();
        }
        const auto url = *Codec::ParseUrl(current);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        const long remaining = static_cast<long>(std::clamp(input.timeoutSeconds, 1, 60) * 1000 - elapsed);
        if (remaining <= 0)
        {
            response.error = "Request timed out";
            return finish();
        }
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
        if (!handle)
        {
            response.error = "HTTP request could not initialize";
            return finish();
        }
        CURL* curl = handle.get();
        response.body.clear();
        response.headers.clear();
        response.finalUrl = url.ToString();
        Transfer transfer{response, input, policy, cancel, {}, 0, false};
        char error[CURL_ERROR_SIZE]{};
        curl_easy_setopt(curl, CURLOPT_URL, response.finalUrl.c_str());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
        curl_easy_setopt(curl, CURLOPT_NOBODY, method == "HEAD" ? 1L : 0L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, remaining);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, remaining);
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Legacy-Addon-HTTP/1.0");
        curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ReadBody);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ReadHeader);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, OpenSocket);
        curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, &transfer);
        curl_easy_setopt(curl, CURLOPT_NETRC, CURL_NETRC_IGNORED);
        if (hasBody)
        {
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
        }
        curl_slist* rawHeaders = nullptr;
        for (const auto& header : input.headers)
        {
            const auto key = Lower(header.first);
            if ((!sensitiveHeaders && (key == "authorization" || key == "cookie" || key == "proxy-authorization")) ||
                (!hasBody && (key == "content-type" || key == "content-length")))
            {
                continue;
            }
            auto* next = curl_slist_append(rawHeaders, (header.first + ": " + header.second).c_str());
            if (!next)
            {
                curl_slist_free_all(rawHeaders);
                response.error = "HTTP headers could not be allocated";
                return finish();
            }
            rawHeaders = next;
        }
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(rawHeaders, curl_slist_free_all);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, rawHeaders);
        const CURLcode result = curl_easy_perform(curl);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        response.status = static_cast<int>(status);
        if (result != CURLE_OK)
        {
            if (cancel.Aborted())
            {
                response.error = "Request cancelled";
            }
            else if (response.error.empty())
            {
                response.error = transfer.privatePeer ? "Private and local network addresses are blocked" :
                    result == CURLE_OPERATION_TIMEDOUT ? "Request timed out" :
                    std::string(error[0] ? error : curl_easy_strerror(result));
            }
            return finish();
        }
        const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        if (!redirect || transfer.location.empty())
        {
            response.ok = true;
            return finish();
        }
        if (hop == 5)
        {
            response.error = "Too many redirects";
            return finish();
        }
        const auto next = Codec::ResolveLocation(url, transfer.location);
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
    }
    response.error = "Too many redirects";
    return finish();
}
} // namespace Http
