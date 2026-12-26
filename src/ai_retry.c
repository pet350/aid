// Part of AID the Artificial Intelligence Daemon
// AI provider retry handling.
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "ai_retry.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <limits.h>
#include <json-c/json.h>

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
                json_object_is_type(retry_after_json, json_type_double)) {
                double retry_after_seconds = json_object_get_double(retry_after_json);
                json_object_put(response_json);
                return retry_after_seconds;
            }
            json_object_put(response_json);
        }
    }
    return fallback_delay;
}

char *aid_retry_execute(DaemonContext *daemon_context, AidHttpAttempt http_attempt,
                        const char *payload, void *user_data, long *status_code)
{
    int maximum_attempts = 1;
    if (daemon_context->retry.enabled) {
        if (daemon_context->retry.max_retries < 0) {
            maximum_attempts = 1;
        } else if (daemon_context->retry.max_retries >= INT_MAX) {
            maximum_attempts = INT_MAX;
        } else {
            maximum_attempts = daemon_context->retry.max_retries + 1;
        }
    }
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
        double fallback_delay = daemon_context->retry.delay_sec * (1 << capped_exponent);
        double retry_delay_seconds = aid_retry_delay(response_body, fallback_delay);
        sleep((unsigned int)(retry_delay_seconds < 60.0 ? retry_delay_seconds : 60.0));
        free(response_body);
        response_body = NULL;
    }

    if (status_code) {
        *status_code = http_status_code;
    }
    return response_body;
}
