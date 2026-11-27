#include "Codec.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace Codec
{
namespace
{
char Lower(char character)
{
    return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
}

std::string ToLower(std::string_view text)
{
    std::string output(text);
    std::transform(output.begin(), output.end(), output.begin(), [](char character)
    {
        return Lower(character);
    });
    return output;
}

int HexValue(char character)
{
    if (character >= '0' && character <= '9')
    {
        return character - '0';
    }

    if (character >= 'a' && character <= 'f')
    {
        return character - 'a' + 10;
    }

    if (character >= 'A' && character <= 'F')
    {
        return character - 'A' + 10;
    }

    return -1;
}

constexpr const char* Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string RemoveDotSegments(const std::string& path)
{
    std::vector<std::string> parts;
    size_t start = 0;
    const bool trailing = !path.empty() && path.back() == '/';

    while (start <= path.size())
    {
        size_t end = path.find('/', start);

        if (end == std::string::npos)
        {
            end = path.size();
        }

        const auto part = path.substr(start, end - start);

        if (part == "..")
        {
            if (!parts.empty())
            {
                parts.pop_back();
            }
        }
        else if (!part.empty() && part != ".")
        {
            parts.push_back(part);
        }

        start = end + 1;
    }

    std::string output;

    for (const auto& part : parts)
    {
        output += "/" + part;
    }

    if (output.empty() || (trailing && output.back() != '/'))
    {
        output += "/";
    }

    return output;
}

} // namespace

std::string UrlEncode(std::string_view text)
{
    std::string output;
    output.reserve(text.size() * 3);

    for (const char raw : text)
    {
        const auto character = static_cast<unsigned char>(raw);

        if (std::isalnum(character) || character == '-' || character == '_' || character == '.' || character == '~')
        {
            output.push_back(raw);
        }
        else
        {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), "%%%02X", character);
            output += buffer;
        }
    }

    return output;
}

std::string UrlDecode(std::string_view text)
{
    std::string output;
    output.reserve(text.size());

    for (size_t index = 0; index < text.size(); ++index)
    {
        const char character = text[index];

        if (character == '+')
        {
            output.push_back(' ');
        }
        else if (character == '%' && index + 2 < text.size() && HexValue(text[index + 1]) >= 0 && HexValue(text[index + 2]) >= 0)
        {
            output.push_back(static_cast<char>(HexValue(text[index + 1]) * 16 + HexValue(text[index + 2])));
            index += 2;
        }
        else
        {
            output.push_back(character);
        }
    }

    return output;
}

std::string Base64Encode(std::string_view data)
{
    std::string output;
    output.reserve((data.size() + 2) / 3 * 4);
    size_t index = 0;

    while (index + 2 < data.size())
    {
        const uint32_t chunk = (static_cast<uint8_t>(data[index]) << 16) | (static_cast<uint8_t>(data[index + 1]) << 8) | static_cast<uint8_t>(data[index + 2]);
        output.push_back(Alphabet[(chunk >> 18) & 63]);
        output.push_back(Alphabet[(chunk >> 12) & 63]);
        output.push_back(Alphabet[(chunk >> 6) & 63]);
        output.push_back(Alphabet[chunk & 63]);
        index += 3;
    }

    const size_t rest = data.size() - index;

    if (rest == 1)
    {
        const uint32_t chunk = static_cast<uint8_t>(data[index]) << 16;
        output.push_back(Alphabet[(chunk >> 18) & 63]);
        output.push_back(Alphabet[(chunk >> 12) & 63]);
        output += "==";
    }
    else if (rest == 2)
    {
        const uint32_t chunk = (static_cast<uint8_t>(data[index]) << 16) | (static_cast<uint8_t>(data[index + 1]) << 8);
        output.push_back(Alphabet[(chunk >> 18) & 63]);
        output.push_back(Alphabet[(chunk >> 12) & 63]);
        output.push_back(Alphabet[(chunk >> 6) & 63]);
        output.push_back('=');
    }

    return output;
}

std::optional<std::string> Base64Decode(std::string_view text)
{
    std::string output;
    uint32_t buffer = 0;
    int bits = 0;
    size_t padding = 0;

    for (const char character : text)
    {
        if (character == ' ' || character == '\n' || character == '\r' || character == '\t')
        {
            continue;
        }

        if (character == '=')
        {
            ++padding;
            continue;
        }

        if (padding)
        {
            return std::nullopt;
        }

        int value = -1;

        if (character >= 'A' && character <= 'Z')
        {
            value = character - 'A';
        }
        else if (character >= 'a' && character <= 'z')
        {
            value = character - 'a' + 26;
        }
        else if (character >= '0' && character <= '9')
        {
            value = character - '0' + 52;
        }
        else if (character == '+' || character == '-')
        {
            value = 62;
        }
        else if (character == '/' || character == '_')
        {
            value = 63;
        }
        else
        {
            return std::nullopt;
        }

        buffer = (buffer << 6) | static_cast<uint32_t>(value);
        bits += 6;

        if (bits >= 8)
        {
            bits -= 8;
            output.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }

    if (padding > 2)
    {
        return std::nullopt;
    }

    return output;
}

std::string BuildQuery(const std::vector<std::pair<std::string, std::string>>& pairs)
{
    std::string output;

    for (const auto& pair : pairs)
    {
        if (!output.empty())
        {
            output.push_back('&');
        }

        output += UrlEncode(pair.first) + "=" + UrlEncode(pair.second);
    }

    return output;
}

std::string Url::ToString() const
{
    const bool defaultPort = (scheme == "https" && port == 443) || (scheme == "http" && port == 80);
    const std::string authority = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    return scheme + "://" + authority + (defaultPort ? "" : ":" + std::to_string(port)) + path;
}

std::optional<Url> ParseUrl(std::string_view text)
{
    if (text.size() > 2048 || std::any_of(text.begin(), text.end(), [](unsigned char c) { return c <= 32 || c == 127; }))
    {
        return std::nullopt;
    }

    const auto schemeEnd = text.find("://");

    if (schemeEnd == std::string_view::npos)
    {
        return std::nullopt;
    }

    Url url;
    url.scheme = ToLower(text.substr(0, schemeEnd));

    if (url.scheme != "http" && url.scheme != "https")
    {
        return std::nullopt;
    }

    auto rest = text.substr(schemeEnd + 3);
    const auto pathStart = rest.find_first_of("/?#");
    auto authority = rest.substr(0, pathStart);
    std::string path = pathStart == std::string_view::npos ? "/" : std::string(rest.substr(pathStart));

    const auto fragment = path.find('#');

    if (fragment != std::string::npos)
    {
        path = path.substr(0, fragment);
    }

    if (path.empty() || path[0] == '?')
    {
        path = "/" + path;
    }

    if (authority.find('@') != std::string_view::npos || authority.empty())
    {
        return std::nullopt;
    }

    std::string host;
    std::string_view portText;

    if (authority[0] == '[')
    {
        const auto close = authority.find(']');

        if (close == std::string_view::npos)
        {
            return std::nullopt;
        }

        host = std::string(authority.substr(1, close - 1));

        if (close + 1 < authority.size())
        {
            if (authority[close + 1] != ':')
            {
                return std::nullopt;
            }

            portText = authority.substr(close + 2);
        }
    }
    else
    {
        const auto colon = authority.find(':');
        host = std::string(authority.substr(0, colon));

        if (colon != std::string_view::npos)
        {
            portText = authority.substr(colon + 1);
        }
    }

    if (host.empty())
    {
        return std::nullopt;
    }

    url.host = ToLower(host);
    url.port = url.scheme == "https" ? 443 : 80;

    if (!portText.empty())
    {
        if (portText.size() > 5 || portText.find_first_not_of("0123456789") != std::string_view::npos)
        {
            return std::nullopt;
        }

        const int port = std::stoi(std::string(portText));

        if (port < 1 || port > 65535)
        {
            return std::nullopt;
        }

        url.port = static_cast<uint16_t>(port);
    }

    url.path = path;
    return url;
}

std::optional<Url> ResolveLocation(const Url& base, std::string_view location)
{
    if (location.empty())
    {
        return std::nullopt;
    }

    if (location.find("://") != std::string_view::npos)
    {
        return ParseUrl(location);
    }

    if (location.size() >= 2 && location[0] == '/' && location[1] == '/')
    {
        return ParseUrl(base.scheme + ":" + std::string(location));
    }

    Url url = base;
    std::string target(location);
    const auto fragment = target.find('#');

    if (fragment != std::string::npos)
    {
        target = target.substr(0, fragment);
    }

    std::string query;
    const auto question = target.find('?');

    if (question != std::string::npos)
    {
        query = target.substr(question);
        target = target.substr(0, question);
    }

    if (target.empty())
    {
        auto basePath = base.path.substr(0, base.path.find('?'));
        url.path = basePath + query;
        return url;
    }

    if (target[0] != '/')
    {
        auto basePath = base.path.substr(0, base.path.find('?'));
        basePath = basePath.substr(0, basePath.rfind('/') + 1);
        target = basePath + target;
    }

    url.path = RemoveDotSegments(target) + query;
    return url;
}

bool IsPrivateIPv4(uint32_t address)
{
    const uint8_t a = static_cast<uint8_t>(address >> 24);
    const uint8_t b = static_cast<uint8_t>(address >> 16);

    return a == 0 || a == 10 || a == 127 || (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
        (a == 100 && b >= 64 && b <= 127) || a >= 224;
}

bool IsPrivateIPv6(const uint8_t bytes[16])
{
    bool zeroPrefix = true;

    for (int index = 0; index < 10; ++index)
    {
        zeroPrefix = zeroPrefix && bytes[index] == 0;
    }

    if (zeroPrefix && bytes[10] == 0xFF && bytes[11] == 0xFF)
    {
        const uint32_t mapped = (static_cast<uint32_t>(bytes[12]) << 24) | (static_cast<uint32_t>(bytes[13]) << 16) |
            (static_cast<uint32_t>(bytes[14]) << 8) | bytes[15];
        return IsPrivateIPv4(mapped);
    }

    bool allZeroExceptLast = zeroPrefix && bytes[10] == 0 && bytes[11] == 0 && bytes[12] == 0 && bytes[13] == 0 && bytes[14] == 0;

    if (allZeroExceptLast && (bytes[15] == 0 || bytes[15] == 1))
    {
        return true;
    }

    return (bytes[0] & 0xFE) == 0xFC || (bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80) || bytes[0] == 0xFF;
}

bool IsLocalHostName(std::string_view host)
{
    const auto lower = ToLower(host);
    return lower == "localhost" || (lower.size() > 10 && lower.compare(lower.size() - 10, 10, ".localhost") == 0) ||
        (lower.size() > 6 && lower.compare(lower.size() - 6, 6, ".local") == 0) ||
        (lower.size() > 9 && lower.compare(lower.size() - 9, 9, ".internal") == 0);
}

bool HostAllowed(std::string_view host, const std::vector<std::string>& allowList)
{
    if (allowList.empty())
    {
        return true;
    }

    const auto lower = ToLower(host);

    for (const auto& entry : allowList)
    {
        if (lower == entry)
        {
            return true;
        }

        if (entry.size() > 2 && entry.compare(0, 2, "*.") == 0)
        {
            const auto suffix = entry.substr(1);

            if (lower.size() > suffix.size() && lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0)
            {
                return true;
            }
        }
    }

    return false;
}

std::vector<std::string> SplitList(std::string_view text)
{
    std::vector<std::string> output;
    std::string current;

    for (const char character : text)
    {
        if (character == ',' || character == ' ' || character == ';' || character == '\t')
        {
            if (!current.empty())
            {
                output.push_back(ToLower(current));
                current.clear();
            }
        }
        else
        {
            current.push_back(character);
        }
    }

    if (!current.empty())
    {
        output.push_back(ToLower(current));
    }

    return output;
}

} // namespace Codec
