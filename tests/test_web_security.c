/* Test the same destination and extraction code linked into production. */
#include "web.h"
#include <arpa/inet.h>
#include <assert.h>
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

static bool address_allowed(const char *literal, unsigned port)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, literal, &address.sin_addr) == 1)
        return web_public_address((const struct sockaddr *)&address, sizeof(address));
    struct sockaddr_in6 ipv6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
    assert(inet_pton(AF_INET6, literal, &ipv6.sin6_addr) == 1);
    return web_public_address((const struct sockaddr *)&ipv6, sizeof(ipv6));
}

int main(void)
{
    assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    const char *blocked_urls[] = {
        "http://example.com/", "file:///etc/passwd", "ftp://example.com/",
        "https://localhost/", "https://foo.localhost/", "https://jakku.gigaware.lan/",
        "https://foo.home.arpa/", "https://foo.internal/", "https://127.0.0.1/",
        "https://127.1/", "https://0177.0.0.1/", "https://2130706433/",
        "https://0x7f000001/", "https://10.0.0.1/", "https://169.254.169.254/",
        "https://[::1]/", "https://[::ffff:127.0.0.1]/", "https://[fe80::1%25eth0]/",
        "https://example.com:636/", "https://example.com:5556/",
        "https://user@example.com/", "https://user:pass@example.com/", "https://@example.com/",
        "https://example.com\r\nHost: other", "https://bad%2eexample.com/",
        "https://example.com\\@localhost/", "https://-example.com/", "https://example..com/"
    };
    for (size_t index = 0; index < sizeof(blocked_urls)/sizeof(blocked_urls[0]); ++index) {
        if (web_page_url_allowed(blocked_urls[index])) fprintf(stderr, "Unexpected URL: %s\n", blocked_urls[index]);
        assert(!web_page_url_allowed(blocked_urls[index]));
    }
    const char *good_urls[] = {"https://example.com/", "https://example.com:443/x?q=1#top",
                               "https://1.1.1.1/", "https://[2606:4700:4700::1111]/",
                               "https://www.example.com./f%C3%A9"};
    for (size_t index = 0; index < sizeof(good_urls)/sizeof(good_urls[0]); ++index)
        assert(web_page_url_allowed(good_urls[index]));
    const char *blocked_ips[] = {
        "0.0.0.0", "10.2.3.4", "100.64.0.1", "127.1.2.3", "169.254.169.254",
        "172.16.184.18", "192.0.0.1", "192.0.2.1", "192.88.99.1", "192.168.0.1",
        "198.18.0.1", "198.51.100.1", "203.0.113.1", "224.0.0.1", "255.255.255.255",
        "::", "::1", "::ffff:8.8.8.8", "64:ff9b::a00:1", "fc00::1", "fe80::1",
        "ff02::1", "2001::1", "2001:db8::1", "2002:7f00:1::1", "3fff::1"
    };
    for (size_t index = 0; index < sizeof(blocked_ips)/sizeof(blocked_ips[0]); ++index)
        assert(!address_allowed(blocked_ips[index], 443));
    assert(address_allowed("8.8.8.8", 443));
    assert(address_allowed("2606:4700:4700::1111", 443));
    assert(!address_allowed("8.8.8.8", 53));
    assert(!address_allowed("2606:4700:4700::1111", 636));

    const char page[] = "<!doctype html><html><head><title>SECRET</title></head>"
        "<body><h1>Title</h1><!-- PRIVATE --><script>BAD</script><style>CSS</style>"
        "<p class='a > b'>Hello &amp; caf&#233; &lt;3 &quot;test&quot;</p>"
        "<template>TEMPLATE</template><p>Done &#x1b;\xe2\x80\xae</p></body></html>";
    char text[256];
    bool truncated = false;
    assert(web_extract_page(page, strlen(page), true, text, sizeof(text), &truncated));
    assert(!truncated && strstr(text, "Title\nHello & café <3 \"test\"") && strstr(text, "Done"));
    assert(!strstr(text, "SECRET") && !strstr(text, "PRIVATE") && !strstr(text, "BAD") &&
           !strstr(text, "CSS") && !strstr(text, "TEMPLATE") && !strchr(text, 27) && !strstr(text, "\xe2\x80\xae"));
    const char *plain = "one\n2 < 3 &amp;\nUTF-8 café";
    assert(web_extract_page(plain, strlen(plain), false, text, sizeof(text), &truncated));
    assert(!strcmp(text, plain));
    char tiny[5];
    assert(web_extract_page("abcéx", strlen("abcéx"), true, tiny, sizeof(tiny), &truncated));
    assert(truncated && !strcmp(tiny, "abc"));
    assert(!web_extract_page("<script>unclosed", 16, true, text, sizeof(text), &truncated));
    assert(!web_extract_page("<!--unclosed", 12, true, text, sizeof(text), &truncated));
    assert(web_extract_page("hello<p a='>unterminated", 24, true, text, sizeof(text), &truncated));
    assert(!strcmp(text, "hello"));
    curl_global_cleanup();
    puts("Web public URL/address policy, port restrictions, extraction, UTF-8 and truncation: PASS");
    return 0;
}
