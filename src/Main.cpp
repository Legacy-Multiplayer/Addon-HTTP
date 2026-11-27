#include "SDK/Plugin.h"
#include "Codec.h"
#include "Http.h"
#include "Json.h"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>

using namespace SDK;

namespace
{
Json::Value ToJson(const CValue& value, int depth = 0);

Json::Value TableToJson(const CTable& table, int depth)
{
    if (depth > 32)
    {
        throw std::invalid_argument("JSON nesting is too deep");
    }

    const auto& entries = table.GetEntries();
    bool array = true;
    int64_t expected = 1;

    for (const auto& entry : entries)
    {
        const auto* index = std::get_if<int64_t>(&entry.first);

        if (!index || *index != expected)
        {
            array = false;
            break;
        }

        ++expected;
    }

    if (array)
    {
        Json::Array items;

        for (const auto& entry : entries)
        {
            items.push_back(ToJson(entry.second, depth + 1));
        }

        return Json::Value(std::move(items));
    }

    Json::Object object;

    for (const auto& entry : entries)
    {
        const auto* text = std::get_if<std::string>(&entry.first);
        object.emplace_back(text ? *text : std::to_string(std::get<int64_t>(entry.first)), ToJson(entry.second, depth + 1));
    }

    return Json::Value(std::move(object));
}

Json::Value ToJson(const CValue& value, int depth)
{
    return std::visit([depth](const auto& item) -> Json::Value
    {
        using Type = std::decay_t<decltype(item)>;

        if constexpr (std::is_same_v<Type, std::monostate>)
        {
            return Json::Value();
        }
        else if constexpr (std::is_same_v<Type, std::shared_ptr<const CTable>>)
        {
            return item ? TableToJson(*item, depth) : Json::Value();
        }
        else
        {
            return Json::Value(item);
        }
    }, value.GetData());
}

CValue ToLua(const Json::Value& value, int depth = 0)
{
    if (depth > 15)
    {
        throw std::length_error("JSON nesting deeper than 15 levels cannot be converted to Lua");
    }

    return std::visit([depth](const auto& item) -> CValue
    {
        using Type = std::decay_t<decltype(item)>;

        if constexpr (std::is_same_v<Type, std::monostate>)
        {
            return CValue{};
        }
        else if constexpr (std::is_same_v<Type, std::shared_ptr<Json::Array>>)
        {
            if (item->size() > 4096)
            {
                throw std::length_error("JSON arrays larger than 4096 items cannot be converted to Lua");
            }

            CTable table;
            int64_t index = 1;

            for (const auto& entry : *item)
            {
                table.Set(index++, ToLua(entry, depth + 1));
            }

            return CValue(table);
        }
        else if constexpr (std::is_same_v<Type, std::shared_ptr<Json::Object>>)
        {
            if (item->size() > 4096)
            {
                throw std::length_error("JSON objects larger than 4096 fields cannot be converted to Lua");
            }

            CTable table;

            for (const auto& entry : *item)
            {
                if (!entry.second.IsNull())
                {
                    table.Set(entry.first, ToLua(entry.second, depth + 1));
                }
            }

            return CValue(table);
        }
        else
        {
            return CValue(item);
        }
    }, value.GetData());
}

std::string ScalarText(const CValue& value, const char* what)
{
    return std::visit([what](const auto& item) -> std::string
    {
        using Type = std::decay_t<decltype(item)>;

        if constexpr (std::is_same_v<Type, std::string>)
        {
            return item;
        }
        else if constexpr (std::is_same_v<Type, bool>)
        {
            return item ? "true" : "false";
        }
        else if constexpr (std::is_same_v<Type, int64_t>)
        {
            return std::to_string(item);
        }
        else if constexpr (std::is_same_v<Type, double>)
        {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.17g", item);
            return buffer;
        }
        else
        {
            throw std::invalid_argument(std::string(what) + " values must be strings, numbers or booleans");
        }
    }, value.GetData());
}

std::vector<std::pair<std::string, std::string>> Pairs(const CTable& table, const char* what)
{
    std::vector<std::pair<std::string, std::string>> pairs;

    for (const auto& entry : table.GetEntries())
    {
        const auto* key = std::get_if<std::string>(&entry.first);
        pairs.emplace_back(key ? *key : std::to_string(std::get<int64_t>(entry.first)), ScalarText(entry.second, what));
    }

    return pairs;
}

std::vector<std::pair<std::string, std::string>> Headers(const std::optional<CTable>& table)
{
    std::vector<std::pair<std::string, std::string>> headers;

    if (!table)
    {
        return headers;
    }

    for (auto& header : Pairs(*table, "Header"))
    {
        if (header.first.empty() || header.first.find_first_of(" :\r\n\t") != std::string::npos ||
            std::any_of(header.first.begin(), header.first.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
            std::any_of(header.second.begin(), header.second.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
            header.second.size() > 8192)
        {
            throw std::invalid_argument("Invalid header: " + header.first);
        }

        headers.push_back(std::move(header));
    }

    if (headers.size() > 64)
    {
        throw std::invalid_argument("At most 64 headers are allowed");
    }

    return headers;
}

bool HasHeader(const std::vector<std::pair<std::string, std::string>>& headers, const char* name)
{
    for (const auto& header : headers)
    {
        if (header.first.size() == std::strlen(name) &&
            std::equal(header.first.begin(), header.first.end(), name, [](char a, char b)
            {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            }))
        {
            return true;
        }
    }

    return false;
}

} // namespace

class CHttp final : public CPlugin
{
    struct Job
    {
        uint64_t id;
        uint64_t epoch;
        Http::Request request;
        std::shared_ptr<Http::Cancel> cancel;
    };

    struct Done
    {
        uint64_t id;
        uint64_t epoch;
        Http::Response response;
    };

    bool OnLoad() override
    {
        LoadPolicy();

        Function("httpRequest", [this](CTable options, std::optional<CCallback> callback)
        {
            Http::Request request;
            request.url = options.Get<std::string>("url", std::string());
            request.headers = Headers(options.Contains("headers") ? std::optional<CTable>(options.Get<CTable>("headers")) : std::nullopt);

            if (options.Contains("json"))
            {
                request.body = Json::Dump(ToJson(options.Get<CValue>("json")));
                request.hasBody = true;

                if (!HasHeader(request.headers, "Content-Type"))
                {
                    request.headers.emplace_back("Content-Type", "application/json");
                }
            }
            else if (options.Contains("body"))
            {
                const auto body = options.Get<CValue>("body");

                if (const auto* text = std::get_if<std::string>(&body.GetData()))
                {
                    request.body = *text;
                }
                else
                {
                    request.body = Codec::BuildQuery(Pairs(body.As<CTable>(), "Form"));

                    if (!HasHeader(request.headers, "Content-Type"))
                    {
                        request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
                    }
                }

                request.hasBody = true;
            }

            request.method = options.Get<std::string>("method", std::string(request.hasBody ? "POST" : "GET"));
            std::transform(request.method.begin(), request.method.end(), request.method.begin(), [](unsigned char character)
            {
                return static_cast<char>(std::toupper(character));
            });
            request.timeoutSeconds = static_cast<int>(options.Get<int64_t>("timeout", int64_t{15}));
            request.maxSize = static_cast<size_t>(options.Get<int64_t>("maxSize", static_cast<int64_t>(m_maxResponse)));
            return Submit(std::move(request), std::move(callback));
        });

        Function("httpGet", [this](std::string url, std::optional<CCallback> callback, std::optional<CTable> headers)
        {
            Http::Request request;
            request.url = std::move(url);
            request.headers = Headers(headers);
            return Submit(std::move(request), std::move(callback));
        });

        Function("httpPost", [this](std::string url, CValue body, std::optional<CCallback> callback, std::optional<CTable> headers)
        {
            Http::Request request;
            request.url = std::move(url);
            request.method = "POST";
            request.headers = Headers(headers);
            request.hasBody = true;

            if (const auto* text = std::get_if<std::string>(&body.GetData()))
            {
                request.body = *text;

                if (!HasHeader(request.headers, "Content-Type"))
                {
                    request.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
                }
            }
            else
            {
                request.body = Codec::BuildQuery(Pairs(body.As<CTable>(), "Form"));

                if (!HasHeader(request.headers, "Content-Type"))
                {
                    request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
                }
            }

            return Submit(std::move(request), std::move(callback));
        });

        Function("httpPostJson", [this](std::string url, CValue value, std::optional<CCallback> callback, std::optional<CTable> headers)
        {
            Http::Request request;
            request.url = std::move(url);
            request.method = "POST";
            request.headers = Headers(headers);
            request.body = Json::Dump(ToJson(value));
            request.hasBody = true;

            if (!HasHeader(request.headers, "Content-Type"))
            {
                request.headers.emplace_back("Content-Type", "application/json");
            }

            return Submit(std::move(request), std::move(callback));
        });

        Function("cancelHttpRequest", [this](int64_t id)
        {
            return CancelRequest(static_cast<uint64_t>(id));
        });

        Function("jsonEncode", [](CValue value, std::optional<bool> pretty)
        {
            const auto json = ToJson(value);
            return pretty.value_or(false) ? Json::DumpPretty(json) : Json::Dump(json);
        });

        Function("jsonDecode", [](std::string text)
        {
            try
            {
                return std::make_tuple(ToLua(Json::Parse(text)), std::optional<std::string>{});
            }
            catch (const std::exception& error)
            {
                return std::make_tuple(CValue{}, std::optional<std::string>(error.what()));
            }
        });

        Function("urlEncode", [](std::string text)
        {
            return Codec::UrlEncode(text);
        });

        Function("urlDecode", [](std::string text)
        {
            return Codec::UrlDecode(text);
        });

        Function("buildQuery", [](CTable table)
        {
            return Codec::BuildQuery(Pairs(table, "Query"));
        });

        Function("base64Encode", [](std::string text)
        {
            return Codec::Base64Encode(text);
        });

        Function("base64Decode", [](std::string text)
        {
            auto decoded = Codec::Base64Decode(text);
            return std::make_tuple(decoded ? std::optional<std::string>(std::move(*decoded)) : std::nullopt,
                decoded ? std::optional<std::string>{} : std::optional<std::string>("Invalid base64 text"));
        });

        for (int index = 0; index < 4; ++index)
        {
            m_workers.emplace_back([this]()
            {
                Work();
            });
        }

        Every(15, [this]()
        {
            Pump();
        });

        Event("onMainScriptExit", [this]()
        {
            Reset();
        });

        return true;
    }

    void OnUnload() override
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
        }

        Reset();
        m_signal.notify_all();

        for (auto& worker : m_workers)
        {
            if (worker.joinable())
            {
                worker.join();
            }
        }

        m_workers.clear();
    }

    void LoadPolicy()
    {
        const auto path = std::filesystem::current_path() / "resources" / "http.cfg";
        std::ifstream input(path);
        std::string line;

        while (input && std::getline(input, line))
        {
            const auto first = line.find_first_not_of(" \t\r");

            if (first == std::string::npos || line[first] == '#' || line[first] == ';')
            {
                continue;
            }

            const auto equals = line.find('=');

            if (equals == std::string::npos)
            {
                continue;
            }

            auto key = line.substr(first, equals - first);
            key.erase(key.find_last_not_of(" \t") + 1);
            auto value = line.substr(equals + 1);
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t\r") + 1);

            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            {
                value = value.substr(1, value.size() - 2);
            }

            if (key == "allow_http")
            {
                m_policy.allowHttp = value == "true" || value == "1" || value == "yes";
            }
            else if (key == "allow_private")
            {
                m_policy.allowPrivate = value == "true" || value == "1" || value == "yes";
            }
            else if (key == "allow")
            {
                m_policy.allowList = Codec::SplitList(value);
            }
            else if (key == "max_response")
            {
                m_maxResponse = std::clamp<size_t>(static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10)), 1024, 32 * 1024 * 1024);
            }
        }

        Log.Info("HTTP policy: https{}{}, {}", m_policy.allowHttp ? " + http" : " only", m_policy.allowPrivate ? ", private addresses allowed" : "",
            m_policy.allowList.empty() ? std::string("any host") : std::to_string(m_policy.allowList.size()) + " allowed host(s)");
    }

    std::tuple<CValue, std::string> Submit(Http::Request request, std::optional<CCallback> callback)
    {
        static const std::set<std::string> methods = {"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"};

        if (!methods.count(request.method))
        {
            throw std::invalid_argument("Method must be GET, POST, PUT, PATCH, DELETE, HEAD or OPTIONS");
        }

        if (request.timeoutSeconds < 1 || request.timeoutSeconds > 60)
        {
            throw std::invalid_argument("timeout must be 1 to 60 seconds");
        }

        if (request.maxSize < 1 || request.maxSize > 32 * 1024 * 1024)
        {
            throw std::invalid_argument("maxSize must be 1 byte to 32 MiB");
        }

        if (request.body.size() > 8 * 1024 * 1024)
        {
            throw std::length_error("Request body exceeds 8 MiB");
        }

        const auto problem = Http::CheckTarget(request.url, m_policy);

        if (!problem.empty())
        {
            return {CValue(false), problem};
        }

        std::lock_guard<std::mutex> lock(m_mutex);

        if (m_queue.size() + m_active.size() >= 32)
        {
            return {CValue(false), "Too many HTTP requests in progress (32)"};
        }

        const uint64_t id = ++m_nextId;
        m_queue.push_back({id, m_epoch, std::move(request), std::make_shared<Http::Cancel>()});

        if (callback)
        {
            m_callbacks.emplace(id, std::move(*callback));
        }

        m_signal.notify_one();
        return {CValue(static_cast<int64_t>(id)), std::string()};
    }

    bool CancelRequest(uint64_t id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        for (auto job = m_queue.begin(); job != m_queue.end(); ++job)
        {
            if (job->id == id)
            {
                Http::Response response;
                response.error = "Request cancelled";
                m_done.push_back({id, job->epoch, std::move(response)});
                m_queue.erase(job);
                return true;
            }
        }

        const auto active = m_active.find(id);

        if (active != m_active.end())
        {
            active->second->Abort();
            return true;
        }

        return false;
    }

    void Reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_epoch;
        m_queue.clear();
        m_done.clear();
        m_callbacks.clear();

        for (auto& active : m_active)
        {
            active.second->Abort();
        }
    }

    void Work()
    {
        while (true)
        {
            Job job;

            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_signal.wait(lock, [this]()
                {
                    return m_stopping || !m_queue.empty();
                });

                if (m_stopping)
                {
                    return;
                }

                job = std::move(m_queue.front());
                m_queue.pop_front();
                m_active.emplace(job.id, job.cancel);
            }

            Http::Response response;
            try
            {
                response = Http::Perform(job.request, m_policy, *job.cancel);
            }
            catch (const std::exception& error)
            {
                response.error = error.what();
            }
            catch (...)
            {
                response.error = "HTTP request failed";
            }

            std::lock_guard<std::mutex> lock(m_mutex);
            m_active.erase(job.id);

            if (job.epoch == m_epoch)
            {
                m_done.push_back({job.id, job.epoch, std::move(response)});
            }
        }
    }

    void Pump()
    {
        std::vector<Done> done;

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            done.swap(m_done);
        }

        for (auto& item : done)
        {
            std::optional<CCallback> callback;

            {
                std::lock_guard<std::mutex> lock(m_mutex);

                if (item.epoch != m_epoch)
                {
                    continue;
                }

                const auto found = m_callbacks.find(item.id);

                if (found == m_callbacks.end())
                {
                    if (!item.response.ok)
                    {
                        Log.Warning("HTTP request {} failed: {}", item.id, item.response.error);
                    }

                    continue;
                }

                callback = std::move(found->second);
                m_callbacks.erase(found);
            }

            if (!callback->IsValid())
            {
                continue;
            }

            try
            {
                const auto& response = item.response;

                if (!response.ok)
                {
                    callback->Invoke(false, CValue{}, response.error);
                    continue;
                }

                CTable result;
                result.Set("status", static_cast<int64_t>(response.status));
                result.Set("ok", response.status >= 200 && response.status < 300);
                result.Set("body", response.body);
                result.Set("url", response.finalUrl);
                result.Set("time", static_cast<int64_t>(response.milliseconds + 0.5));
                CTable headers;
                std::string contentType;

                for (const auto& header : response.headers)
                {
                    headers.Set(header.first, header.second);

                    if (header.first == "content-type")
                    {
                        contentType = header.second;
                    }
                }

                result.Set("headers", headers);

                if (contentType.find("json") != std::string::npos && !response.body.empty())
                {
                    try
                    {
                        result.Set("json", ToLua(Json::Parse(response.body)));
                    }
                    catch (const std::exception& error)
                    {
                        result.Set("jsonError", std::string(error.what()));
                    }
                }

                callback->Invoke(true, CValue(result));
            }
            catch (const std::exception& error)
            {
                Log.Error("HTTP callback for request {} failed: {}", item.id, error.what());
            }
        }
    }

    Http::Policy m_policy;
    size_t m_maxResponse = 8 * 1024 * 1024;

    std::mutex m_mutex;
    std::condition_variable m_signal;
    std::deque<Job> m_queue;
    std::map<uint64_t, std::shared_ptr<Http::Cancel>> m_active;
    std::vector<Done> m_done;
    std::map<uint64_t, CCallback> m_callbacks;
    std::vector<std::thread> m_workers;
    uint64_t m_nextId = 0;
    uint64_t m_epoch = 0;
    bool m_stopping = false;
};

REGISTER_PLUGIN(CHttp)
