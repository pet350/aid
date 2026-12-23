#define _POSIX_C_SOURCE 200809L
#include "ldap_auth.h"
#include <ldap.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/time.h>

struct AidLdapRequest {
    char *username;
    char *password;
    AidLdapResult result;
    bool finished;
    pthread_cond_t completed;
};

static void wipe_secret(char *secret)
{
    if (!secret) return;
    volatile char *cursor = (volatile char *)secret;
    size_t length = strlen(secret);
    while (length--) *cursor++ = 0;
}

static char *search_base(const char *organizational_unit, const char *base_dn)
{
    if (!organizational_unit || !*organizational_unit) return strdup(base_dn);
    size_t length = strlen(organizational_unit) + strlen(base_dn) + 2;
    char *result = malloc(length);
    if (result) snprintf(result, length, "%s,%s", organizational_unit, base_dn);
    return result;
}

static char *escape_filter_value(const char *value)
{
    size_t length = strlen(value);
    char *escaped = malloc(length * 3 + 1);
    if (!escaped) return NULL;
    char *output = escaped;
    for (const unsigned char *input = (const unsigned char *)value; *input; ++input) {
        if (*input == '*' || *input == '(' || *input == ')' || *input == '\\') {
            snprintf(output, 4, "\\%02x", *input);
            output += 3;
        } else {
            *output++ = (char)*input;
        }
    }
    *output = '\0';
    return escaped;
}

static int bind_directory(LDAP *connection, const char *dn, const char *password)
{
    struct berval credential = { .bv_val = (char *)password, .bv_len = strlen(password) };
    return ldap_sasl_bind_s(connection, dn, LDAP_SASL_SIMPLE, &credential,
                            NULL, NULL, NULL);
}

static AidLdapResult authenticate_directory(const AidLdapConfig *config,
                                             const char *username,
                                             const char *password)
{
    if (!username || !*username || !password || !*password) return AID_LDAP_DENIED;
    if (!config->server_uri || !config->base_dn || !config->required_group ||
        !config->username_attribute || !config->lookup_bind_dn || !config->lookup_password)
        return AID_LDAP_ERROR;
    /* Require a verified TLS transport. ldap:// StartTLS can be added later. */
    if (strncmp(config->server_uri, "ldaps://", 8) != 0) return AID_LDAP_ERROR;

    LDAP *connection = NULL;
    LDAPMessage *user_results = NULL;
    LDAPMessage *group_results = NULL;
    char *user_base = NULL, *group_base = NULL, *escaped_username = NULL;
    char *escaped_user_dn = NULL, *user_filter = NULL, *group_filter = NULL;
    char *user_dn = NULL;
    AidLdapResult result = AID_LDAP_ERROR;
    int timeout = config->timeout_seconds > 0 ? config->timeout_seconds : 10;
    struct timeval deadline = { .tv_sec = timeout, .tv_usec = 0 };

    if (ldap_initialize(&connection, config->server_uri) != LDAP_SUCCESS) goto cleanup;
    int version = LDAP_VERSION3;
    int require_cert = LDAP_OPT_X_TLS_DEMAND;
    ldap_set_option(connection, LDAP_OPT_PROTOCOL_VERSION, &version);
    ldap_set_option(connection, LDAP_OPT_X_TLS_REQUIRE_CERT, &require_cert);
    ldap_set_option(connection, LDAP_OPT_NETWORK_TIMEOUT, &deadline);
    ldap_set_option(connection, LDAP_OPT_TIMEOUT, &deadline);
    if (bind_directory(connection, config->lookup_bind_dn, config->lookup_password) != LDAP_SUCCESS)
        goto cleanup;

    user_base = search_base(config->user_ou, config->base_dn);
    group_base = search_base(config->group_ou, config->base_dn);
    escaped_username = escape_filter_value(username);
    if (!user_base || !group_base || !escaped_username) goto cleanup;
    size_t filter_length = strlen(config->username_attribute) + strlen(escaped_username) + 4;
    user_filter = malloc(filter_length);
    if (!user_filter) goto cleanup;
    snprintf(user_filter, filter_length, "(%s=%s)", config->username_attribute, escaped_username);
    if (ldap_search_ext_s(connection, user_base, config->user_scope, user_filter,
                          NULL, 0, NULL, NULL, &deadline, 2, &user_results) != LDAP_SUCCESS)
        goto cleanup;
    if (ldap_count_entries(connection, user_results) != 1) {
        result = AID_LDAP_DENIED;
        goto cleanup;
    }
    LDAPMessage *user_entry = ldap_first_entry(connection, user_results);
    user_dn = ldap_get_dn(connection, user_entry);
    if (!user_dn) goto cleanup;

    /* Credential check uses a separate connection, leaving the lookup bind intact. */
    LDAP *user_connection = NULL;
    if (ldap_initialize(&user_connection, config->server_uri) != LDAP_SUCCESS) goto cleanup;
    ldap_set_option(user_connection, LDAP_OPT_PROTOCOL_VERSION, &version);
    ldap_set_option(user_connection, LDAP_OPT_X_TLS_REQUIRE_CERT, &require_cert);
    ldap_set_option(user_connection, LDAP_OPT_NETWORK_TIMEOUT, &deadline);
    ldap_set_option(user_connection, LDAP_OPT_TIMEOUT, &deadline);
    int bind_status = bind_directory(user_connection, user_dn, password);
    ldap_unbind_ext_s(user_connection, NULL, NULL);
    if (bind_status != LDAP_SUCCESS) {
        result = AID_LDAP_DENIED;
        goto cleanup;
    }

    /* Group membership is checked using the user DN in the group's member
     * attribute. This supports standard groupOfNames/AD direct membership. */
    escaped_user_dn = escape_filter_value(user_dn);
    char *escaped_group_name = escape_filter_value(config->required_group);
    if (!escaped_user_dn || !escaped_group_name) {
        free(escaped_group_name);
        goto cleanup;
    }
    size_t group_filter_length = strlen(escaped_group_name) + strlen(escaped_user_dn) + 32;
    group_filter = malloc(group_filter_length);
    if (!group_filter) {
        free(escaped_group_name);
        goto cleanup;
    }
    snprintf(group_filter, group_filter_length, "(&(cn=%s)(member=%s))",
             escaped_group_name, escaped_user_dn);
    free(escaped_group_name);
    int search_status = ldap_search_ext_s(connection, group_base, config->group_scope,
                                          group_filter, NULL, 0, NULL, NULL,
                                          &deadline, 2, &group_results);
    if (search_status == LDAP_SUCCESS)
        result = ldap_count_entries(connection, group_results) == 1
                 ? AID_LDAP_AUTHORIZED : AID_LDAP_DENIED;
cleanup:
    if (user_dn) ldap_memfree(user_dn);
    if (user_results) ldap_msgfree(user_results);
    if (group_results) ldap_msgfree(group_results);
    if (connection) ldap_unbind_ext_s(connection, NULL, NULL);
    free(user_base);
    free(group_base);
    free(escaped_username);
    free(escaped_user_dn);
    free(user_filter);
    free(group_filter);
    return result;
}

static void *ldap_worker_main(void *argument)
{
    AidLdapWorker *worker = argument;
    pthread_mutex_lock(&worker->mutex);
    while (!worker->stopping) {
        while (!worker->pending && !worker->stopping)
            pthread_cond_wait(&worker->condition, &worker->mutex);
        if (worker->stopping) break;
        AidLdapRequest *request = worker->pending;
        pthread_mutex_unlock(&worker->mutex);
        AidLdapResult result = authenticate_directory(&worker->config,
                                                       request->username, request->password);
        pthread_mutex_lock(&worker->mutex);
        request->result = result;
        request->finished = true;
        worker->pending = NULL;
        pthread_cond_signal(&request->completed);
        pthread_cond_broadcast(&worker->condition);
    }
    pthread_mutex_unlock(&worker->mutex);
    return NULL;
}

int aid_ldap_worker_start(AidLdapWorker *worker, const AidLdapConfig *config)
{
    if (!worker || !config) return -1;
    memset(worker, 0, sizeof(*worker));
    worker->config = *config;
    if (pthread_mutex_init(&worker->mutex, NULL)) return -1;
    if (pthread_cond_init(&worker->condition, NULL)) {
        pthread_mutex_destroy(&worker->mutex);
        return -1;
    }
    if (pthread_create(&worker->thread, NULL, ldap_worker_main, worker)) {
        pthread_cond_destroy(&worker->condition);
        pthread_mutex_destroy(&worker->mutex);
        return -1;
    }
    worker->running = true;
    return 0;
}

AidLdapResult aid_ldap_worker_authenticate(AidLdapWorker *worker,
                                             const char *username, const char *password)
{
    if (!worker || !worker->running || !username || !password) return AID_LDAP_ERROR;
    AidLdapRequest request = {0};
    request.username = strdup(username);
    request.password = strdup(password);
    if (!request.username || !request.password) {
        free(request.username);
        if (request.password) { wipe_secret(request.password); free(request.password); }
        return AID_LDAP_ERROR;
    }
    pthread_cond_init(&request.completed, NULL);
    pthread_mutex_lock(&worker->mutex);
    while (worker->pending && !worker->stopping)
        pthread_cond_wait(&worker->condition, &worker->mutex);
    if (!worker->stopping) {
        worker->pending = &request;
        pthread_cond_signal(&worker->condition);
        while (!request.finished && !worker->stopping)
            pthread_cond_wait(&request.completed, &worker->mutex);
    }
    AidLdapResult result = request.finished ? request.result : AID_LDAP_SHUTDOWN;
    pthread_mutex_unlock(&worker->mutex);
    pthread_cond_destroy(&request.completed);
    wipe_secret(request.password);
    free(request.password);
    free(request.username);
    return result;
}

void aid_ldap_worker_stop(AidLdapWorker *worker)
{
    if (!worker || !worker->running) return;
    pthread_mutex_lock(&worker->mutex);
    worker->stopping = true;
    if (worker->pending) pthread_cond_broadcast(&worker->pending->completed);
    pthread_cond_broadcast(&worker->condition);
    pthread_mutex_unlock(&worker->mutex);
    pthread_join(worker->thread, NULL);
    pthread_cond_destroy(&worker->condition);
    pthread_mutex_destroy(&worker->mutex);
    worker->running = false;
}
