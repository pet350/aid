// Part of AID. Directory authentication and independent LDAP worker.
#include "ldap_auth.h"
#include "session_manager.h"
#include "logging.h"
#include "io.h"
#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#ifdef WITH_LDAP
#include <ldap.h>
#include <sys/time.h>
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

static int open_directory(DaemonContext *dc, LDAP **connection,
                          const char *stage)
{
    const AidLdapConfig *config = &dc->ldap.config;
    int version = LDAP_VERSION3;
    int require_cert = LDAP_OPT_X_TLS_DEMAND;
    int new_context = 0;
    struct timeval timeout = { .tv_sec = config->timeout_seconds };
    int ldap_status = ldap_initialize(connection, config->server_uri);
    if (ldap_status != LDAP_SUCCESS)
        return ldap_status;

    /* Keep option errors separate from LDAP protocol response codes. */
    const struct {
        int option;
        const void *value;
        const char *name;
    } options[] = {
        { LDAP_OPT_PROTOCOL_VERSION, &version, "LDAP_OPT_PROTOCOL_VERSION" },
        { LDAP_OPT_REFERRALS, LDAP_OPT_OFF, "LDAP_OPT_REFERRALS" },
        { LDAP_OPT_NETWORK_TIMEOUT, &timeout, "LDAP_OPT_NETWORK_TIMEOUT" },
        { LDAP_OPT_TIMEOUT, &timeout, "LDAP_OPT_TIMEOUT" },
        { LDAP_OPT_X_TLS_REQUIRE_CERT, &require_cert, "LDAP_OPT_X_TLS_REQUIRE_CERT" },
        { LDAP_OPT_X_TLS_CACERTFILE, config->ca_file, "LDAP_OPT_X_TLS_CACERTFILE" },
        { LDAP_OPT_X_TLS_NEWCTX, &new_context, "LDAP_OPT_X_TLS_NEWCTX" }
    };
    for (size_t option_index = 0;
         option_index < sizeof(options) / sizeof(options[0]); ++option_index) {
        if (options[option_index].option == LDAP_OPT_X_TLS_CACERTFILE &&
            (!config->ca_file || !*config->ca_file))
            continue;
        int option_status = ldap_set_option(*connection, options[option_index].option,
                                            options[option_index].value);
        if (option_status != LDAP_OPT_SUCCESS) {
            AID_WARN(dc, "LDAP", "stage=%s failed setting %s (option_status=%d)",
                     stage, options[option_index].name, option_status);
            return LDAP_LOCAL_ERROR;
        }
    }

    if (!strncmp(config->server_uri, "ldap://", 7))
        return ldap_start_tls_s(*connection, NULL, NULL);
    /* For LDAPS, libldap starts TLS when the first bind connects. */
    return LDAP_SUCCESS;
}

static AidLdapResult authenticate_directory(DaemonContext *dc,
                                             const char *username,
                                             const char *password)
{
    const AidLdapConfig *config = &dc->ldap.config;
    if (!username || !*username || !password || !*password) return AID_LDAP_DENIED;
    if (!config->server_uri || !config->base_dn || !config->required_group ||
        !config->username_attribute || !config->lookup_bind_dn || !config->lookup_password)
        return AID_LDAP_ERROR;

    LDAP *connection = NULL;
    LDAPMessage *user_results = NULL;
    LDAPMessage *group_results = NULL;
    char *user_base = NULL, *group_base = NULL, *escaped_username = NULL;
    char *user_filter = NULL, *group_filter = NULL;
    char *user_dn = NULL;
    AidLdapResult result = AID_LDAP_ERROR;
    int timeout = config->timeout_seconds > 0 ? config->timeout_seconds : 10;
    struct timeval deadline = { .tv_sec = timeout, .tv_usec = 0 };

    const char *stage = "lookup connection/TLS";
    int ldap_status = open_directory(dc, &connection, stage);
    if (ldap_status) goto cleanup;
    AID_DEBUG(dc, "LDAP", "stage=%s ready", stage);
    stage = "lookup bind";
    ldap_status = bind_directory(connection, config->lookup_bind_dn, config->lookup_password);
    if (ldap_status != LDAP_SUCCESS) goto cleanup;

    AID_DEBUG(dc, "LDAP", "stage=%s successful", stage);
    stage = "user search";

    user_base = search_base(config->user_ou, config->base_dn);
    group_base = search_base(config->group_ou, config->base_dn);
    escaped_username = escape_filter_value(username);
    if (!user_base || !group_base || !escaped_username) goto cleanup;
    size_t filter_length = strlen(config->username_attribute) + strlen(escaped_username) + 4;
    user_filter = malloc(filter_length);
    if (!user_filter) goto cleanup;
    snprintf(user_filter, filter_length, "(%s=%s)", config->username_attribute, escaped_username);
    char *no_attributes[] = {"1.1", NULL};
    ldap_status = ldap_search_ext_s(connection, user_base, config->user_scope, user_filter,
                                   no_attributes, 0, NULL, NULL, &deadline, 2, &user_results);
    if (ldap_status != LDAP_SUCCESS) goto cleanup;
    AID_DEBUG(dc, "LDAP", "user search entries=%d", ldap_count_entries(connection, user_results));
    if (ldap_count_entries(connection, user_results) != 1) {
        result = AID_LDAP_DENIED;
        goto cleanup;
    }
    LDAPMessage *user_entry = ldap_first_entry(connection, user_results);
    user_dn = ldap_get_dn(connection, user_entry);
    if (!user_dn) goto cleanup;

    /* Credential check uses a separate connection, leaving the lookup bind intact. */
    LDAP *user_connection = NULL;
    stage = "user connection/TLS";
    ldap_status = open_directory(dc, &user_connection, stage);
    if (ldap_status) {
        if (user_connection) ldap_unbind_ext_s(user_connection, NULL, NULL);
        goto cleanup;
    }
    AID_DEBUG(dc, "LDAP", "stage=%s ready", stage);
    stage = "user bind";
    int bind_status = bind_directory(user_connection, user_dn, password);
    ldap_status = bind_status;
    ldap_unbind_ext_s(user_connection, NULL, NULL);
    if (bind_status != LDAP_SUCCESS) {
        result = bind_status == LDAP_INVALID_CREDENTIALS ? AID_LDAP_DENIED : AID_LDAP_ERROR;
        goto cleanup;
    }

    AID_DEBUG(dc, "LDAP", "stage=%s successful", stage);

    /* Group membership is checked using the user DN in the group's member
     * attribute. This supports standard groupOfNames/AD direct membership. */
    stage = "group search";
    char *escaped_group_name = escape_filter_value(config->required_group);
    if (!escaped_group_name) goto cleanup;
    size_t group_filter_length = strlen(escaped_group_name) + 6;
    group_filter = malloc(group_filter_length);
    if (group_filter)
        snprintf(group_filter, group_filter_length, "(cn=%s)", escaped_group_name);
    free(escaped_group_name);
    if (!group_filter) goto cleanup;
    ldap_status = ldap_search_ext_s(connection, group_base, config->group_scope,
                                          group_filter, no_attributes, 0, NULL, NULL,
                                          &deadline, 2, &group_results);
    if (ldap_status != LDAP_SUCCESS) goto cleanup;
    AID_DEBUG(dc, "LDAP", "group search entries=%d", ldap_count_entries(connection, group_results));
    if (ldap_count_entries(connection, group_results) != 1) {
        result = AID_LDAP_DENIED;
        goto cleanup;
    }
    char *group_dn = ldap_get_dn(connection, ldap_first_entry(connection, group_results));
    if (!group_dn) goto cleanup;
    struct berval member = { .bv_val = user_dn, .bv_len = strlen(user_dn) };
    stage = "group membership";
    int comparison = ldap_compare_ext_s(connection, group_dn, "member", &member, NULL, NULL);
    ldap_status = comparison;
    ldap_memfree(group_dn);
    if (comparison == LDAP_COMPARE_TRUE) result = AID_LDAP_AUTHORIZED;
    else if (comparison == LDAP_COMPARE_FALSE || comparison == LDAP_NO_SUCH_ATTRIBUTE)
        result = AID_LDAP_DENIED;
cleanup:
    /* Use libldap's fixed error descriptions, not server diagnostic text
     * which may contain account details. Never log credentials. */
    if (result == AID_LDAP_ERROR) {
        if (ldap_status == LDAP_SUCCESS)
            ldap_status = LDAP_LOCAL_ERROR;
        AID_WARN(dc, "LDAP", "stage=%s failed: %s (ldap_status=%d)",
                 stage, ldap_err2string(ldap_status), ldap_status);
    } else {
        AID_DEBUG(dc, "LDAP", "stage=%s ldap_status=%d result=%d",
                  stage, ldap_status, result);
    }
    if (user_dn) ldap_memfree(user_dn);
    if (user_results) ldap_msgfree(user_results);
    if (group_results) ldap_msgfree(group_results);
    if (connection) ldap_unbind_ext_s(connection, NULL, NULL);
    free(user_base);
    free(group_base);
    free(escaped_username);
    free(user_filter);
    free(group_filter);
    return result;
}

#endif

#ifdef WITH_LDAP
static gboolean has_text(const char *text)
{
    return text && *text;
}
#endif

int aid_ldap_validate(DaemonContext *dc)
{
    if (!dc->ldap.enabled) return 0;
#ifndef WITH_LDAP
    daemon_context_error(dc, "LDAP enabled but not compiled (WITH_LDAP=0)");
    return -1;
#else
    AidLdapConfig *config = &dc->ldap.config;
    if (!has_text(config->server_uri) || !has_text(config->base_dn) ||
        !has_text(config->username_attribute) || !has_text(config->required_group) ||
        !has_text(config->lookup_bind_dn) || !has_text(config->lookup_password) ||
        config->timeout_seconds < 1 || config->timeout_seconds > 15 ||
        config->user_scope < 0 || config->user_scope > 2 ||
        config->group_scope < 0 || config->group_scope > 2) {
        daemon_context_error(dc, "LDAP requires server URI, base DN, username attribute, group, lookup bind credentials, valid scopes and timeout 1-15");
        return -1;
    }
    LDAPURLDesc *url = NULL;
    int parsed = ldap_url_parse(config->server_uri, &url);
    gboolean valid_uri = parsed == LDAP_URL_SUCCESS && url &&
        has_text(url->lud_host) && (!strcmp(url->lud_scheme, "ldap") ||
        !strcmp(url->lud_scheme, "ldaps")) && !has_text(url->lud_dn) &&
        !url->lud_attrs && !url->lud_filter && !url->lud_exts &&
        !strpbrk(config->server_uri, " \t\r\n");
    if (url) ldap_free_urldesc(url);
    for (const unsigned char *character = (const unsigned char *)config->username_attribute;
         *character; ++character) {
        if (!isalnum(*character) && *character != '-' && *character != '.')
            valid_uri = FALSE;
    }
    if (!valid_uri) {
        daemon_context_error(dc, "LDAP requires a single ldap:// (StartTLS) or ldaps:// server URI and a valid username attribute");
        return -1;
    }
    return 0;
#endif
}

#ifdef WITH_LDAP
static void *ldap_worker_main(void *argument)
{
    DaemonContext *dc = argument;
    AidLdapWorker *worker = &dc->ldap.worker;
    pthread_mutex_lock(&worker->mutex);
    while (!worker->stopping) {
        while (!worker->queued && !worker->stopping)
            pthread_cond_wait(&worker->condition, &worker->mutex);
        if (worker->stopping) break;
        worker->queued = false;
        worker->working = true;
        pthread_mutex_unlock(&worker->mutex);

        /* Only this worker accesses the active credential buffers. */
        AID_DEBUG(dc, "LDAP", "directory authentication started");
        AidLdapResult result = authenticate_directory(dc,
                                                      worker->username, worker->password);
        pthread_mutex_lock(&worker->mutex);
        OPENSSL_cleanse(worker->password, sizeof(worker->password));
        OPENSSL_cleanse(worker->username, sizeof(worker->username));
        worker->working = false;
        worker->result = result;
        worker->completed = !worker->stopping;
    }
    pthread_mutex_unlock(&worker->mutex);
    return NULL;
}
#endif

int aid_ldap_worker_start(DaemonContext *dc)
{
    if (!dc->ldap.enabled) return 0;
#ifndef WITH_LDAP
    return -1;
#else
    AidLdapWorker *worker = &dc->ldap.worker;
    if (pthread_mutex_init(&worker->mutex, NULL)) return -1;
    if (pthread_cond_init(&worker->condition, NULL)) {
        pthread_mutex_destroy(&worker->mutex);
        return -1;
    }
    if (pthread_create(&worker->thread, NULL, ldap_worker_main, dc)) {
        pthread_cond_destroy(&worker->condition);
        pthread_mutex_destroy(&worker->mutex);
        return -1;
    }
    worker->running = true;
    AID_INFO(dc, "LDAP", "authentication worker started (verified TLS required)");
    if (dc->ldap.config.allow_legacy_encrypted)
        AID_WARN(dc, "LDAP", "legacy AID1 auth allowed; use only on an independently protected trusted network");
    return 0;
#endif
}

void aid_ldap_worker_stop(DaemonContext *dc)
{
    AidLdapWorker *worker = &dc->ldap.worker;
    if (!worker->running) return;
    pthread_mutex_lock(&worker->mutex);
    worker->stopping = true;
    pthread_cond_signal(&worker->condition);
    pthread_mutex_unlock(&worker->mutex);
    pthread_join(worker->thread, NULL);
    OPENSSL_cleanse(worker->password, sizeof(worker->password));
    OPENSSL_cleanse(worker->username, sizeof(worker->username));
    pthread_cond_destroy(&worker->condition);
    pthread_mutex_destroy(&worker->mutex);
    worker->running = false;
    AID_INFO(dc, "LDAP", "authentication worker stopped");
}

void aid_ldap_config_free(DaemonContext *dc)
{
    AidLdapConfig *config = &dc->ldap.config;
    free(config->server_uri);
    free(config->base_dn);
    free(config->user_ou);
    free(config->group_ou);
    free(config->username_attribute);
    free(config->required_group);
    free(config->lookup_bind_dn);
    if (config->lookup_password)
        OPENSSL_cleanse(config->lookup_password, strlen(config->lookup_password));
    free(config->lookup_password);
    free(config->ca_file);
}

static void reset_auth(AidSession *session)
{
    session->auth.stage = AID_AUTH_IDLE;
    session->auth.generation++;
    OPENSSL_cleanse(session->auth.username, sizeof(session->auth.username));
}

static time_t monotonic_seconds(void)
{
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ? now.tv_sec : 0;
}

/* Input arrives from the I/O loop with its listener lock held. Never perform
 * a directory operation here. AID1 is legacy CBC without authentication. */
gboolean aid_ldap_handle_input(DaemonContext *dc, AidSession *session,
                               const char *payload, char **response)
{
    *response = NULL;
    while (*payload && isspace((unsigned char)*payload)) ++payload;
    gboolean auth_frame = !strncmp(payload, "/auth", 5) &&
        (!payload[5] || isspace((unsigned char)payload[5]));
    if (!dc->ldap.enabled) {
        if (auth_frame) *response = strdup("% LDAP authentication is disabled.");
        return auth_frame;
    }
    gboolean enable = !strcmp(payload, "/enable");
    gboolean inline_enable = !strncmp(payload, "/enable", 7) && isspace((unsigned char)payload[7]);
    gboolean cancel = !strcmp(payload, "/disable") || !strcmp(payload, "/auth cancel");
    pthread_mutex_lock(&session->mutex);
    if (cancel) {
        reset_auth(session);
        session->privilege_level = AID_PRIVILEGE_USER;
        *response = strdup("User mode.\nAID>");
    } else if (inline_enable) {
        *response = strdup("% LDAP requires /enable followed by authentication prompts.");
    } else if (enable) {
        AidListener *listener = &dc->listeners.entries[session->listener_index];
        if (session->transport_type != AID_IO_UNIX &&
            !(listener->encryption_enabled && dc->ldap.config.allow_legacy_encrypted)) {
            *response = strdup("% LDAP requires a local UNIX socket or explicitly permitted legacy encrypted transport.");
        } else if (session->auth.stage == AID_AUTH_PENDING || session->request_active ||
                   session->request_head) {
            *response = strdup("% Session is busy; wait for the pending response.");
        } else if (session->privilege_level == AID_PRIVILEGE_ENABLE) {
            *response = strdup("Privileged mode already enabled.\nAID#");
        } else {
            reset_auth(session);
            session->auth.stage = AID_AUTH_USERNAME;
            session->auth.deadline = monotonic_seconds() + 120;
            *response = strdup("Username:");
        }
    } else if (session->auth.stage == AID_AUTH_IDLE) {
        pthread_mutex_unlock(&session->mutex);
        if (auth_frame) *response = strdup("% No authentication in progress. Use /enable.");
        return auth_frame;
    } else if (session->auth.stage == AID_AUTH_PENDING) {
        *response = strdup("% LDAP authentication in progress.");
    } else if (monotonic_seconds() >= session->auth.deadline) {
        reset_auth(session);
        *response = strdup("% Authentication prompt expired. Use /enable.");
    } else if (session->auth.stage == AID_AUTH_USERNAME) {
        const char *username = !strncmp(payload, "/auth username ", 15) ? payload + 15 : NULL;
        if (!username || !*username || strlen(username) > AID_LDAP_USERNAME_MAX) {
            *response = strdup("% Use /auth username <username> (or /auth cancel).");
        } else {
            strcpy(session->auth.username, username);
            session->auth.stage = AID_AUTH_PASSWORD;
            session->auth.deadline = monotonic_seconds() + 120;
            *response = strdup("Password:");
        }
    } else if (session->auth.stage == AID_AUTH_PASSWORD) {
        const char *password = !strncmp(payload, "/auth password ", 15) ? payload + 15 : NULL;
        AidLdapWorker *worker = &dc->ldap.worker;
        if (!password || !*password || strlen(password) > AID_LDAP_PASSWORD_MAX) {
            *response = strdup("% Use a prompt-aware client or /auth cancel.");
        } else if (!worker->running) {
            reset_auth(session);
            *response = strdup("% LDAP authentication unavailable.");
        } else {
            pthread_mutex_lock(&worker->mutex);
            if (worker->queued || worker->working || worker->completed || worker->stopping) {
                reset_auth(session);
                *response = strdup("% LDAP worker busy; retry /enable.");
            } else {
                worker->session_index = (size_t)(session - dc->sessions.entries);
                worker->session_id = session->session_id;
                worker->generation = session->auth.generation;
                strcpy(worker->username, session->auth.username);
                strcpy(worker->password, password);
                OPENSSL_cleanse(session->auth.username, sizeof(session->auth.username));
                session->auth.stage = AID_AUTH_PENDING;
                worker->queued = true;
                pthread_cond_signal(&worker->condition);
            }
            pthread_mutex_unlock(&worker->mutex);
        }
    }
    pthread_mutex_unlock(&session->mutex);
    return TRUE;
}

/* The main I/O thread delivers results. The session ID and authentication
 * generation prevent a cancelled or reused session from gaining privilege. */
void aid_ldap_service(DaemonContext *dc)
{
    AidLdapWorker *worker = &dc->ldap.worker;
    if (!worker->running) return;
    pthread_mutex_lock(&worker->mutex);
    if (!worker->completed) {
        pthread_mutex_unlock(&worker->mutex);
        return;
    }
    size_t session_index = worker->session_index;
    guint64 session_id = worker->session_id;
    guint64 generation = worker->generation;
    AidLdapResult result = worker->result;
    worker->completed = false;
    pthread_mutex_unlock(&worker->mutex);

    AidSession *session = &dc->sessions.entries[session_index];
    pthread_mutex_lock(&session->mutex);
    gboolean valid = session->active && !session->stopping && !session->input_closed &&
        session->session_id == session_id && session->auth.generation == generation &&
        session->auth.stage == AID_AUTH_PENDING;
    if (valid) {
        reset_auth(session);
        if (result == AID_LDAP_AUTHORIZED)
            session->privilege_level = AID_PRIVILEGE_ENABLE;
    }
    pthread_mutex_unlock(&session->mutex);
    if (!valid) return;
    aid_session_touch(session);
    AID_INFO(dc, "LDAP", "session=%llu authentication %s", (unsigned long long)session_id,
             result == AID_LDAP_AUTHORIZED ? "authorized" :
             result == AID_LDAP_DENIED ? "denied" : "directory unavailable");
    aid_io_send_session(dc, session,
        result == AID_LDAP_AUTHORIZED ? "Privileged mode enabled.\nAID#" :
        "% Enable authentication failed.\nAID>");
}
