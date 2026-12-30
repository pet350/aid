/* Public HTTPS page policy. Validate the actual socket destination, not only
 * a DNS lookup performed earlier: DNS rebinding cannot skip this check.
 * No proxy, credentials, nonstandard ports, or local network destinations. */
#define _POSIX_C_SOURCE 200809L
#include "web.h"
#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <string.h>
#include <strings.h>

static bool ipv4_public(uint32_t host)
{
    /* Conservative blocklist of special-purpose, private, shared, multicast,
     * reserved and documentation ranges (including the 192.0.0.0/24 block). */
    return (host & UINT32_C(0xff000000)) != UINT32_C(0x00000000) &&
           (host & UINT32_C(0xff000000)) != UINT32_C(0x0a000000) &&
           (host & UINT32_C(0xffc00000)) != UINT32_C(0x64400000) &&
           (host & UINT32_C(0xff000000)) != UINT32_C(0x7f000000) &&
           (host & UINT32_C(0xffff0000)) != UINT32_C(0xa9fe0000) &&
           (host & UINT32_C(0xfff00000)) != UINT32_C(0xac100000) &&
           (host & UINT32_C(0xffffff00)) != UINT32_C(0xc0000000) &&
           (host & UINT32_C(0xffffff00)) != UINT32_C(0xc0000200) &&
           (host & UINT32_C(0xffffff00)) != UINT32_C(0xc0586300) &&
           (host & UINT32_C(0xffff0000)) != UINT32_C(0xc0a80000) &&
           (host & UINT32_C(0xfffe0000)) != UINT32_C(0xc6120000) &&
           (host & UINT32_C(0xffffff00)) != UINT32_C(0xc6336400) &&
           (host & UINT32_C(0xffffff00)) != UINT32_C(0xcb007100) &&
           host < UINT32_C(0xe0000000);
}

bool web_public_address(const struct sockaddr *address, size_t length)
{
    if (!address || length < sizeof(address->sa_family)) return false;
    if (address->sa_family == AF_INET && length >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)address;
        return ntohs(ipv4->sin_port) == 443 && ipv4_public(ntohl(ipv4->sin_addr.s_addr));
    }
    if (address->sa_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *ipv6 = (const struct sockaddr_in6 *)address;
        const unsigned char *bytes = ipv6->sin6_addr.s6_addr;
        /* Permit ordinary global unicast only, exclude mapped IPv4, NAT64,
         * local, multicast, transition, special-purpose and documentation
         * addresses. Conservatively reject all 2001:0000::/23. */
        return ntohs(ipv6->sin6_port) == 443 && !ipv6->sin6_scope_id &&
               (bytes[0] & 0xe0) == 0x20 &&
               !(bytes[0] == 0x20 && bytes[1] == 0x01 &&
                  (bytes[2] < 2 || (bytes[2] == 0x0d && bytes[3] == 0xb8))) &&
               !(bytes[0] == 0x20 && bytes[1] == 0x02) &&
               !(bytes[0] == 0x3f && bytes[1] == 0xff && (bytes[2] & 0xf0) == 0);
    }
    return false;
}

/* Restrict to DNS-style fully qualified hostnames or public numeric IPs.
 * The socket policy also rejects alternate numeric representations parsed
 * by libcurl and checks every actual connection including redirects. */
bool web_page_url_allowed(const char *url)
{
    if (!url || strlen(url) > WEB_PAGE_URL_MAX || !web_safe_url(url, strlen(url)) ||
        strncmp(url, "https://", 8)) return false;
    CURLU *parsed = curl_url();
    if (!parsed) return false;
    char *host = NULL, *port = NULL, *user = NULL, *password = NULL;
    bool allowed = false;
    if (curl_url_set(parsed, CURLUPART_URL, url, 0) ||
        curl_url_get(parsed, CURLUPART_HOST, &host, 0) ||
        curl_url_get(parsed, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT) ||
        !strcmp(host, "") || strcmp(port, "443") ||
        curl_url_get(parsed, CURLUPART_USER, &user, 0) != CURLUE_NO_USER ||
        curl_url_get(parsed, CURLUPART_PASSWORD, &password, 0) != CURLUE_NO_PASSWORD)
        goto done;

    if (host[0] == '[') {
        size_t length = strlen(host);
        struct sockaddr_in6 address = {.sin6_family = AF_INET6, .sin6_port = htons(443)};
        if (length < 3 || host[length - 1] != ']') goto done;
        host[length - 1] = 0;
        allowed = inet_pton(AF_INET6, host + 1, &address.sin6_addr) == 1 &&
                  web_public_address((const struct sockaddr *)&address, sizeof(address));
        goto done;
    }
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(443)};
    if (inet_pton(AF_INET, host, &address.sin_addr) == 1) {
        allowed = web_public_address((const struct sockaddr *)&address, sizeof(address));
        goto done;
    }
    /* No search-suffix lookups, local names or non-ASCII hostnames. IDNs
     * already encoded as DNS A-labels are fine. Require at least one dot. */
    size_t length = strlen(host);
    if (length && host[length - 1] == '.') host[--length] = 0;
    const char *last_dot = strrchr(host, '.');
    if (!last_dot || last_dot == host || !last_dot[1]) goto done;
    static const char *const local_suffixes[] = {
        ".local", ".localhost", ".lan", ".internal", ".home", ".onion", ".test", ".invalid", ".arpa"
    };
    for (size_t index = 0; index < sizeof(local_suffixes)/sizeof(local_suffixes[0]); ++index)
        if (!strcasecmp(last_dot, local_suffixes[index])) goto done;
    size_t label = 0;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = (unsigned char)host[index];
        if (character == '.') {
            if (!label || host[index - 1] == '-') goto done;
            label = 0;
        } else {
            if (!((character >= 'a' && character <= 'z') ||
                  (character >= 'A' && character <= 'Z') ||
                  (character >= '0' && character <= '9') || character == '-') ||
                (!label && character == '-') || ++label > 63) goto done;
        }
    }
    allowed = length <= 253 && label && host[length - 1] != '-';
done:
    curl_free(host);
    curl_free(port);
    curl_free(user);
    curl_free(password);
    curl_url_cleanup(parsed);
    return allowed;
}
