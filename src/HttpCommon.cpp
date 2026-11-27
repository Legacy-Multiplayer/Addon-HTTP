#include "Codec.h"
#include "Http.h"

namespace Http
{
std::string CheckTarget(const std::string& text, const Policy& policy)
{
    const auto url = Codec::ParseUrl(text);

    if (!url)
    {
        return "Invalid URL (use http:// or https:// with a host)";
    }

    if (url->scheme == "http" && !policy.allowHttp)
    {
        return "Plain http:// is disabled (use https:// or set allow_http in http.cfg)";
    }

    if (!Codec::HostAllowed(url->host, policy.allowList))
    {
        return "Host " + url->host + " is not in the http.cfg allow list";
    }

    if (!policy.allowPrivate && Codec::IsLocalHostName(url->host))
    {
        return "Private and local network addresses are blocked (set allow_private in http.cfg to allow)";
    }

    return {};
}

} // namespace Http
