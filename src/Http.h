#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Http
{
struct Policy
{
    bool allowHttp = false;
    bool allowPrivate = false;
    std::vector<std::string> allowList;
};

struct Request
{
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    bool hasBody = false;
    int timeoutSeconds = 15;
    size_t maxSize = 8 * 1024 * 1024;
};

struct Response
{
    bool ok = false;
    int status = 0;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string finalUrl;
    std::string error;
    double milliseconds = 0.0;
};

class Cancel
{
public:
    void Abort();

    bool Aborted() const
    {
        return m_aborted.load();
    }

    bool Attach(void* handle);

    void Detach(void* handle);

private:
    std::atomic<bool> m_aborted{false};
    std::mutex m_mutex;
    void* m_handle = nullptr;
};

std::string CheckTarget(const std::string& url, const Policy& policy);

Response Perform(const Request& request, const Policy& policy, Cancel& cancel);

} // namespace Http
