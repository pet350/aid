// Prompt-aware authentication over the existing AID server protocol.
#include "auth.h"
#include "colors.h"
#include "line_editor.h"
#include "transport.h"

#include <ctype.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static size_t trimmed_length(const char *response)
{
    size_t length = strlen(response);
    while (length && isspace((unsigned char)response[length - 1])) --length;
    return length;
}

static bool matches(const char *response, const char *expected)
{
    return response && trimmed_length(response) == strlen(expected) &&
           !strncmp(response, expected, strlen(expected));
}

void aid_display_response(AppContext *app, const char *response, bool command_response)
{
    size_t length = trimmed_length(response);
    if (command_response && length >= 4 &&
        (length == 4 || response[length - 5] == '\n') &&
        (!memcmp(response + length - 4, "AID#", 4) ||
         !memcmp(response + length - 4, "AID>", 4))) {
        app->session.privileged = response[length - 1] == '#';
        length -= 4;
        while (length && (response[length - 1] == '\n' || response[length - 1] == '\r')) --length;
    }
    if (length) {
        fputs(aid_color_sequence(app, COLOR_OUTPUT), stdout);
        // Do not execute terminal control sequences supplied in remote text.
        for (size_t index = 0; index < length; ++index) {
            unsigned char character = (unsigned char)response[index];
            if (character == '\n' || character == '\t' || (character >= 32 && character != 127))
                putchar(character);
        }
        printf("%s\n", aid_color_reset(app, false));
        fflush(stdout);
    }
}

static int cancel_authentication(AppContext *app)
{
    app->session.privileged = false;
    if (aid_stop_requested) {
        aid_connection_send(app, "/auth cancel");
        return -1;
    }
    char *response = aid_exchange(app, "/auth cancel");
    if (!response) return -1;
    aid_display_response(app, response, true);
    free(response);
    return 0;
}

static bool credentials_allowed(AppContext *app)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        aid_color_error(app, "Authentication requires interactive terminal input; no password was sent.");
        return false;
    }
    if (app->connection.unix_path) return true;
    if (!app->connection.encrypted) {
        aid_color_error(app, "Refusing to send credentials over plaintext transport. Use --socket or a protected connection.");
        return false;
    }
    if (!app->connection.allow_legacy_ldap) {
        aid_color_error(app, "AID1 lacks integrity/replay protection. Use --socket, or explicitly allow legacy authentication on an independently protected link with --allow-legacy-ldap.");
        return false;
    }
    return true;
}

static void show_authentication_reply(AppContext *app, const char *response)
{
    // Only the documented success response can enter privileged mode here.
    app->session.privileged = matches(response, "Privileged mode enabled.\nAID#") ||
                              matches(response, "Privileged mode already enabled.\nAID#");
    if (app->session.privileged) {
        aid_display_response(app, "Privileged mode enabled.", false);
    } else {
        // Do not let an unrecognized response grant privilege merely by
        // ending in a prompt marker.
        aid_display_response(app, response, false);
        app->session.privileged = false;
    }
}

int aid_enable(AppContext *app)
{
    if (app->connection.serial.device && !credentials_allowed(app)) return 0;
    char *response = aid_exchange(app, "/enable");
    if (!response) return -1;

    bool ldap = matches(response, "Username:");
    bool old_password = matches(response, "Password required. Use /enable <password>.");
    if (!ldap && !old_password) {
        show_authentication_reply(app, response);
        free(response);
        return 0;
    }
    free(response);

    if (!credentials_allowed(app))
        return ldap ? cancel_authentication(app) : 0;

    if (ldap) {
        char *username = aid_read_line(app, "Username: ", false);
        if (!username || !*username || strlen(username) > LDAP_USERNAME_MAX ||
            strpbrk(username, "\r\n")) {
            free(username);
            return cancel_authentication(app);
        }
        char username_frame[LDAP_USERNAME_MAX + 16];
        snprintf(username_frame, sizeof(username_frame), "/auth username %s", username);
        free(username);
        response = aid_exchange(app, username_frame);
        OPENSSL_cleanse(username_frame, sizeof(username_frame));
        if (!response) {
            aid_connection_send(app, "/auth cancel");
            return -1;
        }
        bool password_prompt = matches(response, "Password:");
        if (!password_prompt) aid_display_response(app, response, false);
        free(response);
        if (!password_prompt) return cancel_authentication(app);
    }

    char password[LDAP_PASSWORD_MAX + 1];
    if (aid_read_secret(app, "Password: ", password, sizeof(password))) {
        OPENSSL_cleanse(password, sizeof(password));
        return ldap ? cancel_authentication(app) : 0;
    }
    char password_frame[LDAP_PASSWORD_MAX + 16];
    snprintf(password_frame, sizeof(password_frame), "%s%s",
             ldap ? "/auth password " : "/enable ", password);
    OPENSSL_cleanse(password, sizeof(password));

    int sent = aid_connection_send(app, password_frame);
    OPENSSL_cleanse(password_frame, sizeof(password_frame));
    response = sent == 0 ? aid_receive_response(app) : NULL;
    if (!response) {
        // Do not reuse a session with an uncertain authentication result.
        if (ldap) aid_connection_send(app, "/auth cancel");
        else aid_connection_send(app, "/disable");
        return -1;
    }
    bool success = matches(response, "Privileged mode enabled.\nAID#");
    bool denied = matches(response, "% Enable authentication failed.\nAID>") ||
                  matches(response, "% Enable authentication failed.");
    if (success || denied) {
        app->session.privileged = success;
        aid_display_response(app, success ? "Privileged mode enabled." :
                             "% Enable authentication failed.", false);
    } else {
        // A worker busy or expired prompt must not leave credentials pending.
        aid_color_error(app, "Unexpected authentication reply; enable was not granted.");
        free(response);
        return ldap ? cancel_authentication(app) : 0;
    }
    free(response);
    return 0;
}
