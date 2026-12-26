// Retry arithmetic and provider delay regression tests. No real sleeps or I/O.
#include "ai_retry.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int attempts;
    int failures;
    long failure_status;
    const char *failure_body;
    unsigned int sleeps[AID_RETRY_MAX_RETRIES];
    int sleep_count;
} RetryFixture;

static RetryFixture *active_fixture;

/* Link with --wrap=sleep to verify the actual delay without waiting. */
unsigned int __wrap_sleep(unsigned int seconds)
{
    assert(active_fixture);
    assert(seconds <= AID_RETRY_MAX_SLEEP);
    assert(active_fixture->sleep_count < AID_RETRY_MAX_RETRIES);
    active_fixture->sleeps[active_fixture->sleep_count++] = seconds;
    return 0;
}

static char *mock_attempt(const char *payload, long *status, void *user_data)
{
    assert(!strcmp(payload, "retry test"));
    RetryFixture *fixture = user_data;
    ++fixture->attempts;
    *status = fixture->attempts <= fixture->failures ? fixture->failure_status : 200;
    return strdup(*status == 200 ? "success" : fixture->failure_body);
}

static RetryFixture check_attempts(int enabled, int retries, int base_delay,
                                   int failures, long failure_status, const char *failure_body,
                                   int expected_attempts, long expected_status)
{
    DaemonContext context = {0};
    context.retry.enabled = enabled;
    context.retry.max_retries = retries;
    context.retry.delay_sec = base_delay;
    RetryFixture fixture = {
        .failures = failures,
        .failure_status = failure_status,
        .failure_body = failure_body
    };
    active_fixture = &fixture;
    long status = -1;
    char *response = aid_retry_execute(&context, mock_attempt, "retry test", &fixture, &status);
    active_fixture = NULL;
    assert(response && !strcmp(response, status == 200 ? "success" : failure_body));
    free(response);
    assert(status == expected_status);
    assert(fixture.attempts == expected_attempts);
    assert(fixture.sleep_count == expected_attempts - 1);
    assert(context.retry.total_retries == (guint64)(expected_attempts - 1));
    return fixture;
}

static void check_parser(void)
{
    const char *invalid_values[] = {NULL, "", " ", "-", "-1", "101",
        "2147483647", "2147483648", "4294967296",
        "9999999999999999999999999999999999999999999999",
        "3.0", "2junk", "1 2", "0x10", "NaN"};
    for (size_t index = 0; index < sizeof(invalid_values) / sizeof(invalid_values[0]); ++index) {
        gint result = 42;
        assert(aid_retry_parse_value(invalid_values[index], AID_RETRY_MAX_RETRIES, &result) != 0);
        assert(result == 42);
    }
    gint result = -1;
    assert(!aid_retry_parse_value("0", AID_RETRY_MAX_RETRIES, &result) && result == 0);
    assert(!aid_retry_parse_value(" 100 \t", AID_RETRY_MAX_RETRIES, &result) && result == 100);
    assert(!aid_retry_parse_value("+3600", AID_RETRY_MAX_BASE_DELAY, &result) && result == 3600);
    assert(aid_retry_parse_value("3601", AID_RETRY_MAX_BASE_DELAY, &result) != 0 && result == 3600);
    assert(aid_retry_parse_value("1", -1, &result) != 0);
    assert(aid_retry_parse_value("1", 10, NULL) != 0);
}

static void check_delays(void)
{
    const char *invalid_hints[] = {NULL, "not JSON", "{}", "{\"retry_after\":null}",
        "{\"retry_after\":true}", "{\"retry_after\":\"10\"}", "{\"retry_after\":-1}",
        "{\"retry_after\":-5.5}", "{\"retry_after\":NaN}", "{\"retry_after\":Infinity}",
        "{\"retry_after\":-Infinity}", "{\"retry_after\":1e9999}"};
    for (size_t index = 0; index < sizeof(invalid_hints) / sizeof(invalid_hints[0]); ++index)
        assert(aid_retry_delay(invalid_hints[index], 7.0) == 7.0);
    assert(aid_retry_delay("{\"retry_after\":0}", 7.0) == 0.0);
    assert(aid_retry_delay("{\"retry_after\":3}", 7.0) == 3.0);
    assert(aid_retry_delay("{\"retry_after\":3.5}", 7.0) == 3.5);
    assert(aid_retry_delay("{\"retry_after\":1000000000}", 7.0) == 60.0);
    assert(aid_retry_delay("{\"retry_after\":1e100}", 7.0) == 60.0);
    assert(aid_retry_delay(NULL, -1.0) == 0.0);
    assert(aid_retry_delay(NULL, NAN) == 0.0);
    assert(aid_retry_delay(NULL, INFINITY) == 0.0);
    assert(aid_retry_delay(NULL, 3600.0) == 60.0);
}

int main(void)
{
    check_parser();
    check_delays();
    check_attempts(0, INT_MAX, INT_MAX, 5, 429, "{}", 1, 429);
    check_attempts(1, 0, 2, 5, 429, "{}", 1, 429);
    check_attempts(1, INT_MIN, 2, 5, 429, "{}", 1, 429);
    check_attempts(1, 3, 2, 0, 429, "{}", 1, 200);
    check_attempts(1, 3, 2, 5, 401, "{}", 1, 401);
    check_attempts(1, 3, 2, 2, 503, "{}", 3, 200);
    check_attempts(1, 3, 2, 8, 429, "{}", 4, 429);
    check_attempts(1, INT_MAX, INT_MAX, INT_MAX, 429, "{}", 101, 429);

    RetryFixture fixture = check_attempts(1, 6, 2, 7, 429, "{}", 7, 429);
    const unsigned int expected[] = {2, 4, 8, 16, 32, 32};
    assert(!memcmp(fixture.sleeps, expected, sizeof(expected)));
    fixture = check_attempts(1, 2, INT_MAX, 2, 429, "{}", 3, 200);
    assert(fixture.sleeps[0] == 60 && fixture.sleeps[1] == 60);
    fixture = check_attempts(1, 2, INT_MIN, 2, 429, "{}", 3, 200);
    assert(fixture.sleeps[0] == 0 && fixture.sleeps[1] == 0);
    fixture = check_attempts(1, 2, 7, 1, 429, "{\"retry_after\":-5.5}", 2, 200);
    assert(fixture.sleeps[0] == 7);
    fixture = check_attempts(1, 2, 7, 1, 429, "{\"retry_after\":0}", 2, 200);
    assert(fixture.sleeps[0] == 0);
    fixture = check_attempts(1, 2, 7, 1, 429, "{\"retry_after\":1e100}", 2, 200);
    assert(fixture.sleeps[0] == 60);
    puts("Retry parser, INT_MIN/INT_MAX, bounded attempts, provider hints, delays and counters: PASS");
    return 0;
}
