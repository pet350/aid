// Part of AID the Artificial Intelligence Daemon
// help.c - Cisco-style, mode-aware interactive command help
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "help.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *aid_help_response(gboolean privileged)
{
    static const char help_body[] =
        "AID command reference\n"
        "=====================\n"
        "\n"
        "USER EXEC COMMANDS (AID>)\n"
        "------------------------\n"
        "  /help                 Display this command reference\n"
        "  /version              Display AID version\n"
        "  /status               Display daemon and provider status\n"
        "  /stats                Display request and traffic counters\n"
        "  /sessions             List active client sessions\n"
        "  /session              Display this client session\n"
        "  /listeners            List configured listener endpoints\n"
        "  /listener status      Display listener status\n"
        "  /debug status         Display debug state\n"
        "  /verbose status       Display verbose logging state\n"
        "  /ai retry status      Display AI retry settings\n"
        "  /enable [password]    Enter privileged EXEC mode\n"
        "  /disable              Return to user EXEC mode\n"
        "\n"
        "PRIVILEGED EXEC COMMANDS (AID#)\n"
        "------------------------------\n"
        "  /debug on             Enable debug logging\n"
        "  /debug off            Disable debug logging\n"
        "  /verbose on           Enable verbose logging\n"
        "  /verbose off          Disable verbose logging\n"
        "  /ai retry on          Enable AI retries\n"
        "  /ai retry off         Disable AI retries\n"
        "  /ai retry status      Display AI retry state\n"
        "  /ai retry max <n>     Set maximum retry attempts (0-100)\n"
        "  /ai retry delay <s>   Set base retry delay in seconds (0-3600)\n"
        "  /dump config          Show how to inspect effective startup config\n"
        "  /listeners add udp <name> <port> [bind-address]\n"
        "                        Add and start a UDP listener\n"
        "  /listeners add unix <name> <path>\n"
        "                        Add and start a UNIX socket listener\n"
        "  /listeners add serial <name> <device> [baud]\n"
        "                        Add and start a serial listener\n"
        "  /listeners stop <name> Stop one listener\n"
        "  /listeners reset <name> Restart one listener\n"
        "\n"
        "NOTES\n"
        "-----\n"
        "  Commands beginning with / are handled by AID, not sent to the AI.\n"
        "  Privileged commands require successful /enable authentication.\n"
        "  Listener add/stop/reset commands require privileged EXEC mode (AID#).\n"
        "  Runtime listener changes are not saved to aid.conf and are lost on restart.\n"
        "  UDP add uses the global encryption setting; UNIX and serial default to plaintext.\n";

    const char *mode_line = privileged
        ? "\nCurrent privilege: PRIVILEGED\nAID#"
        : "\nCurrent privilege: USER\nAID>";
    size_t body_length = sizeof(help_body) - 1;
    size_t mode_length = strlen(mode_line);
    char *response = malloc(body_length + mode_length + 2);
    if (!response) return NULL;
    memcpy(response, help_body, body_length);
    memcpy(response + body_length, mode_line, mode_length + 1);
    return response;
}
