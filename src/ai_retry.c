// Part of AID the Artificial Intelligence Daemon
// AI provider retry handling.
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "ai_retry.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <json-c/json.h>

int aid_retry_parse_value(const char *text, int maximum, gint *destination)
{
    if (!text || !destination || maximum < 0) return -1;
    errno = 0;
    char *end = NULL;
    long parsed = strtol(text, &end, 10);
    if (errno || end == text || parsed < 0 || parsed > maximum) return -1;
    while (isspace((unsigned char)*end)) ++end;
    if (*end) return -1;
    *destination = (gint)parsed;
    return 0;
}

/* Guard the execution boundary even if a caller constructs a context
 * directly instead of using the validated configuration paths. */
static int bounded_retry_value(int value, int maximum)
{
    if (value < 0) return 0;
    return value > maximum ? maximum : value;
}

static double bounded_sleep(double seconds)
{
    if (!isfinite(seconds) || seconds < 0.0) return 0.0;
    return seconds > AID_RETRY_MAX_SLEEP ? AID_RETRY_MAX_SLEEP : seconds;
}

int aid_retry_transient(long http_status_code, const char *response_body)
{
    if (http_status_code == 0 || http_status_code == 408 ||
        http_status_code == 409 || http_status_code == 425 ||
        http_status_code == 429 ||
        (http_status_code >= 500 && http_status_code <= 599)) {
        return 1;
    }

    if (response_body &&
        (strcasestr(response_body, "rate limit") ||
         strcasestr(response_body, "too many requests") ||
         strcasestr(response_body, "temporarily unavailable") ||
         strcasestr(response_body, "overloaded"))) {
        return 1;
    }
    return 0;
}

double aid_retry_delay(const char *response_body, double fallback_delay)
{
    if (response_body) {
        struct json_object *response_json = json_tokener_parse(response_body);
        if (response_json) {
            struct json_object *retry_after_json = NULL;
            if (json_object_object_get_ex(response_json, "retry_after", &retry_after_json) &&
                (json_object_is_type(retry_after_json, json_type_double) ||
                 json_object_is_type(retry_after_json, json_type_int))) {
                double retry_after_seconds = json_object_get_double(retry_after_json);
                json_object_put(response_json);
                if (isfinite(retry_after_seconds) && retry_after_seconds >= 0.0)
                    return bounded_sleep(retry_after_seconds);
                return bounded_sleep(fallback_delay);
            }
            json_object_put(response_json);
        }
    }
    return bounded_sleep(fallback_delay);
}

char *aid_retry_execute(DaemonContext *daemon_context, AidHttpAttempt http_attempt,
                        const char *payload, void *user_data, long *status_code)
{
    /* Clamp before addition, not after: signed overflow is undefined.
     * The first HTTP attempt is not a retry. */
    const int maximum_attempts = 1 + (daemon_context->retry.enabled
        ? bounded_retry_value(daemon_context->retry.max_retries, AID_RETRY_MAX_RETRIES)
        : 0);
    const int base_delay_seconds = bounded_retry_value(daemon_context->retry.delay_sec,
                                                        AID_RETRY_MAX_BASE_DELAY);
    char *response_body = NULL;
    long http_status_code = 0;

    for (int attempt_index = 0; attempt_index < maximum_attempts; attempt_index++) {
        response_body = http_attempt(payload, &http_status_code, user_data);
        if (!aid_retry_transient(http_status_code, response_body) ||
            attempt_index == maximum_attempts - 1) {
            break;
        }

        daemon_context->retry.total_retries++;
        int capped_exponent = attempt_index < 4 ? attempt_index : 4;
        double fallback_delay = (double)base_delay_seconds * (1u << capped_exponent);
        double retry_delay_seconds = aid_retry_delay(response_body, fallback_delay);
        /* aid_retry_delay returns a finite value in [0, AID_RETRY_MAX_SLEEP]. */
        sleep((unsigned int)retry_delay_seconds);
        free(response_body);
        response_body = NULL;
    }

    if (status_code) {
        *status_code = http_status_code;
    }
    return response_body;
}
