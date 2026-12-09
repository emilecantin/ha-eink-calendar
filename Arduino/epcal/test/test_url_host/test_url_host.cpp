/**
 * Native unit tests for pulling the host out of the Home Assistant URL
 * (url_validation.h).
 *
 * The firmware resolves the host itself before connecting, so that a failed
 * DNS lookup ("typo in the address") can be told apart from a host that
 * exists but doesn't answer. That needs the host, and whether it is a name
 * at all — an IP literal has nothing to look up.
 *
 * Run with: pio test -e native
 */
#include <unity.h>
#include <string.h>

#include "url_validation.h"

void setUp(void) {}
void tearDown(void) {}

static const char* host_of(const char* url) {
    static char host[64];
    memset(host, 'x', sizeof(host));
    return url_extract_host(url, host, sizeof(host)) ? host : NULL;
}

void test_host_with_port(void) {
    TEST_ASSERT_EQUAL_STRING("homeassistant.local", host_of("http://homeassistant.local:8123"));
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://ha.example.com:8123"));
}

void test_host_without_port(void) {
    TEST_ASSERT_EQUAL_STRING("ha", host_of("http://ha"));
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://ha.example.com"));
}

void test_host_with_path_or_trailing_slash(void) {
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://ha.example.com/"));
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://ha.example.com:8123/api/x"));
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://ha.example.com?x=1"));
}

void test_ipv4_host(void) {
    TEST_ASSERT_EQUAL_STRING("192.168.1.50", host_of("http://192.168.1.50:8123"));
}

void test_userinfo_is_not_the_host(void) {
    TEST_ASSERT_EQUAL_STRING("ha.example.com", host_of("https://user:pw@ha.example.com:8123"));
}

void test_bracketed_ipv6_host(void) {
    TEST_ASSERT_EQUAL_STRING("fe80::1", host_of("http://[fe80::1]:8123"));
}

void test_invalid_urls_have_no_host(void) {
    TEST_ASSERT_NULL(host_of(NULL));
    TEST_ASSERT_NULL(host_of(""));
    TEST_ASSERT_NULL(host_of("homeassistant.local:8123"));  // no scheme
    TEST_ASSERT_NULL(host_of("ftp://ha.example.com"));
    TEST_ASSERT_NULL(host_of("http://"));
    TEST_ASSERT_NULL(host_of("http://:8123"));
}

void test_host_too_long_for_the_buffer_is_rejected(void) {
    char host[8];
    TEST_ASSERT_FALSE(url_extract_host("http://ha.example.com:8123", host, sizeof(host)));
    TEST_ASSERT_TRUE(url_extract_host("http://ha.lan:8123", host, sizeof(host)));
    TEST_ASSERT_EQUAL_STRING("ha.lan", host);
}

void test_ip_literals_need_no_lookup(void) {
    TEST_ASSERT_TRUE(host_is_ip_literal("192.168.1.50"));
    TEST_ASSERT_TRUE(host_is_ip_literal("10.0.0.1"));
    TEST_ASSERT_TRUE(host_is_ip_literal("fe80::1"));
}

void test_names_need_a_lookup(void) {
    TEST_ASSERT_FALSE(host_is_ip_literal("homeassistant.local"));
    TEST_ASSERT_FALSE(host_is_ip_literal("ha"));
    TEST_ASSERT_FALSE(host_is_ip_literal("192.168.1.50.example.com"));
    TEST_ASSERT_FALSE(host_is_ip_literal("192.168.1"));       // not four parts
    TEST_ASSERT_FALSE(host_is_ip_literal("1.2.3.4.5"));
    TEST_ASSERT_FALSE(host_is_ip_literal("192.168.1.x"));
    TEST_ASSERT_FALSE(host_is_ip_literal(""));
    TEST_ASSERT_FALSE(host_is_ip_literal(NULL));
}

int main(int argc, char** argv) {
    UNITY_BEGIN();
    RUN_TEST(test_host_with_port);
    RUN_TEST(test_host_without_port);
    RUN_TEST(test_host_with_path_or_trailing_slash);
    RUN_TEST(test_ipv4_host);
    RUN_TEST(test_userinfo_is_not_the_host);
    RUN_TEST(test_bracketed_ipv6_host);
    RUN_TEST(test_invalid_urls_have_no_host);
    RUN_TEST(test_host_too_long_for_the_buffer_is_rejected);
    RUN_TEST(test_ip_literals_need_no_lookup);
    RUN_TEST(test_names_need_a_lookup);
    return UNITY_END();
}
