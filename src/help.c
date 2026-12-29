// Part of AID the Artificial Intelligence Daemon
// help.c - Cisco-style, mode-aware interactive command help
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "help.h"
#include "plugin_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *aid_help_response(DaemonContext *dc, gboolean privileged)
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
        "  /sessions timeout     Show UDP idle expiration timeout\n"
        "  /session              Display this client session\n"
        "  /session memory       Display conversation retention\n"
        "  /session memory clear Clear this session history and summary\n"
        "  /session memory summary Show this session summary\n"
        "  /listeners            List configured listener endpoints\n"
        "  /plugins [status]     List loaded native plugins\n"
        "  /plugins commands    List available plugin commands\n"
        "  /plugins info <name> Display plugin information\n"
        "  /listener status      Display listener status\n"
        "  /log status          Display active and configured log levels\n"
        "  /log level           Display active log level\n"
        "  /debug status         Display debug state\n"
        "  /verbose status       Display verbose logging state\n"
        "  /ai retry status      Display AI retry settings\n"
        "  /enable [password]    Enter privileged EXEC mode\n"
        "  /disable              Return to user EXEC mode\n"
        "  /auth cancel          Cancel LDAP authentication\n"
        "  LDAP: /enable prompts for username and password (prompt-aware client).\n"
        "\n"
        "PRIVILEGED EXEC COMMANDS (AID#)\n"
        "------------------------------\n"
        "  /log level <level>   Set error/warn/info/debug/trace/default\n"
        "  /debug on             Enable debug logging\n"
        "  /debug off            Disable debug logging\n"
        "  /verbose on           Enable verbose logging\n"
        "  /verbose off          Disable verbose logging\n"
        "  /ai retry on          Enable AI retries\n"
        "  /ai retry off         Disable AI retries\n"
        "  /ai retry status      Display AI retry state\n"
        "  /ai retry max <n>     Set maximum retries (0-100)\n"
        "  /ai retry delay <s>   Set base retry delay in seconds (0-3600)\n"
        "  /sessions timeout <seconds> Set UDP idle expiration (0 disables)\n"
        "  /session memory set <enabled|bytes|turns> <value>   Set runtime memory limits\n"
        "  /session memory set <summary-enabled|summary-threshold|summary-bytes> <value>\n"
        "  /plugins enable <name>  Enable a loaded plugin\n"
        "  /plugins disable <name> Disable a loaded plugin\n"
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
    char *plugin_help = aid_plugins_help(dc, privileged);
    size_t plugin_length = plugin_help ? strlen(plugin_help) : 0;
    char *response = malloc(body_length + plugin_length + mode_length + 1);
    if (response) {
        memcpy(response, help_body, body_length);
        if (plugin_length)
            memcpy(response + body_length, plugin_help, plugin_length);
        memcpy(response + body_length + plugin_length, mode_line, mode_length + 1);
    }
    free(plugin_help);
    return response;
}
