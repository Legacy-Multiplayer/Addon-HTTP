#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Codec
{
std::string UrlEncode(std::string_view text);

std::string UrlDecode(std::string_view text);

std::string Base64Encode(std::string_view data);

std::optional<std::string> Base64Decode(std::string_view text);

std::string BuildQuery(const std::vector<std::pair<std::string, std::string>>& pairs);

struct Url
{
    std::string scheme;
    std::string host;
    uint16_t port = 0;
    std::string path;

    std::string ToString() const;
};

std::optional<Url> ParseUrl(std::string_view text);

std::optional<Url> ResolveLocation(const Url& base, std::string_view location);

bool IsPrivateIPv4(uint32_t address);

bool IsPrivateIPv6(const uint8_t bytes[16]);

bool IsLocalHostName(std::string_view host);

bool HostAllowed(std::string_view host, const std::vector<std::string>& allowList);

std::vector<std::string> SplitList(std::string_view text);

} // namespace Codec
