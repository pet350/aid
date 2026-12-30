/* Part of AID. Native plugin registry and bounded command dispatch. */
#include "plugin_manager.h"
#include "file_transfer.h"
#include "logging.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>

#ifdef WITH_PLUGINS
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static gboolean valid_identifier(const char *name)
{
    if (!name || !*name || strlen(name) > 48)
        return FALSE;
    for (const char *character = name; *character; ++character) {
        if (!(*character >= 'a' && *character <= 'z') &&
            !(*character >= '0' && *character <= '9') &&
            *character != '-' && *character != '_')
            return FALSE;
    }
    return TRUE;
}

static gboolean valid_text(const char *value, size_t maximum)
{
    if (!value || !*value || strnlen(value, maximum + 1) > maximum)
        return FALSE;
    for (const unsigned char *character = (const unsigned char *)value;
         *character; ++character) {
        if (*character < 32 || *character == 127)
            return FALSE;
    }
    return TRUE;
}

static gboolean reserved_command(const char *command)
{
    static const char *reserved[] = {
        "/help", "/version", "/status", "/stats", "/session", "/sessions",
        "/listener", "/listeners", "/log", "/debug", "/verbose", "/enable",
        "/disable", "/auth", "/ai", "/dump", "/quit", "/exit", "/plugins"
    };
    for (size_t index = 0; index < sizeof(reserved) / sizeof(reserved[0]); ++index) {
        if (!strcmp(command, reserved[index]))
            return TRUE;
    }
    return FALSE;
}

/* The registry is immutable except enable flags/counters after startup. */
static gboolean valid_descriptor(DaemonContext *dc,
                                 const AIDPluginDescriptor *descriptor)
{
    if (!descriptor || descriptor->abi_version != AID_PLUGIN_ABI_VERSION ||
        descriptor->struct_size != sizeof(AIDPluginDescriptor))
        return FALSE;
    if (!valid_identifier(descriptor->name) ||
        !valid_text(descriptor->version, 32) ||
        !valid_text(descriptor->description, 160) ||
        descriptor->operation_count > AID_PLUGIN_MAX_OPERATIONS ||
        (descriptor->operation_count && !descriptor->operations))
        return FALSE;

    for (size_t index = 0; index < dc->plugins.count; ++index) {
        if (!strcmp(dc->plugins.entries[index].descriptor->name, descriptor->name))
            return FALSE;
    }

    for (size_t index = 0; index < descriptor->operation_count; ++index) {
        const AIDPluginOperation *operation = &descriptor->operations[index];
        if (!valid_identifier(operation->name) || !operation->command ||
            operation->command[0] != '/' ||
            !valid_identifier(operation->command + 1) ||
            reserved_command(operation->command) ||
            !valid_text(operation->description, 160) ||
            !operation->execute ||
            !(operation->flags & (AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE)) ||
            (operation->flags & ~(AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED |
                                 AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT |
                                 AID_PLUGIN_LOCAL_ONLY | AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP |
                                 AID_PLUGIN_AI_RESTRICTED_READ)) ||
            ((operation->flags & AID_PLUGIN_LOCAL_ONLY) &&
             (operation->flags & AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP)) ||
            ((operation->flags & AID_PLUGIN_AI_RESTRICTED_READ) &&
             ((operation->flags & (AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT |
                                   AID_PLUGIN_PRIVILEGED)) !=
              (AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT | AID_PLUGIN_PRIVILEGED) ||
              (operation->flags & AID_PLUGIN_USER_CALLABLE) ||
              !(operation->flags & (AID_PLUGIN_LOCAL_ONLY | AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP)))) ||
            (!(operation->flags & AID_PLUGIN_AI_RESTRICTED_READ) &&
             (operation->flags & (AID_PLUGIN_LOCAL_ONLY | AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP)) &&
             ((operation->flags & (AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED)) !=
              (AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED) ||
              (operation->flags & AID_PLUGIN_AI_CALLABLE))) ||
            ((operation->flags & AID_PLUGIN_AI_JSON_INPUT) &&
             (!(operation->flags & AID_PLUGIN_AI_CALLABLE) || !operation->parameters_json)) ||
            (operation->parameters_json &&
             strnlen(operation->parameters_json, 4097) > 4096))
            return FALSE;

        for (size_t previous = 0; previous < index; ++previous) {
            if (!strcmp(operation->command, descriptor->operations[previous].command) ||
                !strcmp(operation->name, descriptor->operations[previous].name))
                return FALSE;
        }
        for (size_t plugin_index = 0; plugin_index < dc->plugins.count; ++plugin_index) {
            const AIDPluginDescriptor *existing = dc->plugins.entries[plugin_index].descriptor;
            for (size_t operation_index = 0; operation_index < existing->operation_count;
                 ++operation_index) {
                if (!strcmp(operation->command, existing->operations[operation_index].command))
                    return FALSE;
            }
        }
    }
    return TRUE;
}

static gboolean trusted_permissions(const struct stat *metadata)
{
    return (metadata->st_uid == 0 || metadata->st_uid == geteuid()) &&
           !(metadata->st_mode & (S_IWGRP | S_IWOTH));
}

/* Linux: open the actual file, check it, then load through its pinned fd.
 * Keep the fd until shutdown to prevent reuse of the loader's pathname. */
static void load_plugin(DaemonContext *dc, int directory_fd, const char *filename)
{
    if (dc->plugins.count >= AID_MAX_PLUGINS) {
        AID_WARN(dc, "PLUGIN", "registry full; skipped '%s'", filename);
        return;
    }
    int library_fd = openat(directory_fd, filename,
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat metadata;
    if (library_fd < 0 || fstat(library_fd, &metadata) < 0 ||
        !S_ISREG(metadata.st_mode) || !trusted_permissions(&metadata)) {
        AID_WARN(dc, "PLUGIN", "rejected untrusted or nonregular file '%s'", filename);
        if (library_fd >= 0)
            close(library_fd);
        return;
    }

    char fd_path[64];
    snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", library_fd);
    void *library_handle = dlopen(fd_path, RTLD_NOW | RTLD_LOCAL);
    if (!library_handle) {
        AID_WARN(dc, "PLUGIN", "cannot load '%s': %s", filename, dlerror());
        close(library_fd);
        return;
    }

    /* POSIX dlsym supplies a function address. memcpy avoids a pedantic cast. */
    dlerror();
    void *entry_address = dlsym(library_handle, AID_PLUGIN_ENTRY);
    const char *symbol_error = dlerror();
    AIDPluginGetDescriptor get_descriptor = NULL;
    _Static_assert(sizeof(get_descriptor) == sizeof(entry_address),
                   "unsupported function pointer representation");
    memcpy(&get_descriptor, &entry_address, sizeof(get_descriptor));
    if (symbol_error || !get_descriptor) {
        AID_WARN(dc, "PLUGIN", "'%s' has no %s", filename, AID_PLUGIN_ENTRY);
        goto reject;
    }

    const AIDPluginDescriptor *descriptor = get_descriptor();
    if (!valid_descriptor(dc, descriptor)) {
        AID_WARN(dc, "PLUGIN", "'%s' rejected: incompatible ABI, invalid metadata or command collision", filename);
        goto reject;
    }

    void *plugin_state = NULL;
    /* Optional host-aware startup. Old ABI 1 modules need no changes. */
    dlerror();
    void *host_address = dlsym(library_handle, AID_PLUGIN_HOST_INIT);
    const char *host_error = dlerror();
    AIDPluginHostInitialize host_initialize = NULL;
    _Static_assert(sizeof(host_initialize) == sizeof(host_address),
                   "unsupported function pointer representation");
    if (!host_error)
        memcpy(&host_initialize, &host_address, sizeof(host_address));
    int initialized = 0;
    if (host_initialize) {
        AIDPluginHost host = {.struct_size = sizeof(host)};
#ifdef WITH_LDAP
        const AIDPluginSystemLdap system_ldap = {
            .server_uri = dc->ldap.config.server_uri,
            .base_dn = dc->ldap.config.base_dn,
            .lookup_bind_dn = dc->ldap.config.lookup_bind_dn,
            .lookup_password = dc->ldap.config.lookup_password,
            .ca_file = dc->ldap.config.ca_file,
            .timeout_seconds = dc->ldap.config.timeout_seconds,
            .user_scope = dc->ldap.config.user_scope
        };
        if (dc->ldap.enabled)
            host.system_ldap = &system_ldap;
#endif
        initialized = host_initialize(&plugin_state, &host);
    } else if (descriptor->initialize) {
        initialized = descriptor->initialize(&plugin_state);
    }
    if (initialized != 0) {
        AID_WARN(dc, "PLUGIN", "'%s' initialization failed", filename);
        goto reject;
    }
    AidPlugin *plugin = &dc->plugins.entries[dc->plugins.count++];
    plugin->library_handle = library_handle;
    plugin->library_fd = library_fd;
    plugin->descriptor = descriptor;
    plugin->plugin_state = plugin_state;
    plugin->enabled = TRUE;
    AID_INFO(dc, "PLUGIN", "loaded name=%s version=%s ABI=%u operations=%zu",
             descriptor->name, descriptor->version, descriptor->abi_version,
             descriptor->operation_count);
    return;

reject:
    dlclose(library_handle);
    close(library_fd);
}
#endif

int aid_plugins_start(DaemonContext *dc)
{
    if (!dc->plugins.enabled) {
        AID_DEBUG(dc, "PLUGIN", "startup loading disabled");
        return 0;
    }
#ifndef WITH_PLUGINS
    AID_ERROR(dc, "PLUGIN", "plugins enabled in config but not compiled in");
    daemon_context_error(dc, "plugins require a build with WITH_PLUGINS=1");
    return -1;
#else
    if (!dc->plugins.directory || dc->plugins.directory[0] != '/') {
        daemon_context_error(dc, "plugin_directory must be an absolute path");
        return -1;
    }

    int directory_fd = open(dc->plugins.directory, O_RDONLY | O_DIRECTORY |
                            O_NOFOLLOW | O_CLOEXEC);
    struct stat metadata;
    if (directory_fd < 0 || fstat(directory_fd, &metadata) < 0 ||
        !trusted_permissions(&metadata)) {
        if (directory_fd >= 0)
            close(directory_fd);
        daemon_context_error(dc, "plugin directory missing or untrusted: %s",
                             dc->plugins.directory);
        return -1;
    }

    DIR *directory = fdopendir(directory_fd);
    if (!directory) {
        close(directory_fd);
        daemon_context_error(dc, "cannot scan plugin directory");
        return -1;
    }
    AID_INFO(dc, "PLUGIN", "scanning %s (ABI %u)", dc->plugins.directory,
             AID_PLUGIN_ABI_VERSION);
    struct dirent *entry;
    for (;;) {
        errno = 0;
        entry = readdir(directory);
        if (!entry) {
            int scan_error = errno;
            closedir(directory);
            if (scan_error) {
                daemon_context_error(dc, "plugin directory scan: %s", strerror(scan_error));
                return -1;
            }
            break;
        }
        size_t filename_length = strlen(entry->d_name);
        if (filename_length > 3 && !strcmp(entry->d_name + filename_length - 3, ".so"))
            load_plugin(dc, directory_fd, entry->d_name);
    }
    AID_INFO(dc, "PLUGIN", "%zu plugin(s) loaded", dc->plugins.count);
    return 0;
#endif
}

void aid_plugins_shutdown(DaemonContext *dc)
{
#ifdef WITH_PLUGINS
    /* Called only after all session threads have joined. No live dlclose. */
    while (dc->plugins.count) {
        AidPlugin *plugin = &dc->plugins.entries[--dc->plugins.count];
        AID_DEBUG(dc, "PLUGIN", "shutting down %s", plugin->descriptor->name);
        if (plugin->descriptor->shutdown)
            plugin->descriptor->shutdown(plugin->plugin_state);
        dlclose(plugin->library_handle);
        close(plugin->library_fd);
        memset(plugin, 0, sizeof(*plugin));
    }
#else
    (void)dc;
#endif
}

static const char *skip_spaces(const char *text)
{
    while (*text && isspace((unsigned char)*text))
        ++text;
    return text;
}

/* Caller holds registry mutex; entries remain valid until process shutdown. */
static const AIDPluginOperation *find_operation(DaemonContext *dc,
                                               const char *payload,
                                               AidPlugin **owner)
{
    payload = skip_spaces(payload);
    if (*payload != '/')
        return NULL;
    size_t command_length = strcspn(payload, " \t\r\n\v\f");
    for (size_t index = 0; index < dc->plugins.count; ++index) {
        AidPlugin *plugin = &dc->plugins.entries[index];
        const AIDPluginDescriptor *descriptor = plugin->descriptor;
        for (size_t operation_index = 0; operation_index < descriptor->operation_count;
             ++operation_index) {
            const AIDPluginOperation *operation = &descriptor->operations[operation_index];
            if (strlen(operation->command) == command_length &&
                !strncmp(operation->command, payload, command_length)) {
                *owner = plugin;
                return operation;
            }
        }
    }
    return NULL;
}

gboolean aid_plugins_is_command(DaemonContext *dc, const char *payload)
{
    if (!payload || *skip_spaces(payload) != '/')
        return FALSE;
    AidPlugin *owner = NULL;
    pthread_mutex_lock(&dc->plugins.mutex);
    gboolean found = find_operation(dc, payload, &owner) != NULL;
    pthread_mutex_unlock(&dc->plugins.mutex);
    return found;
}

#define PLUGIN_LIST_CAPACITY 12288u
static void append_line(char *buffer, size_t *used, const char *format, ...)
{
    static const char truncated[] = "\n[Additional entries omitted.]\n";
    size_t available = PLUGIN_LIST_CAPACITY - *used;
    if (available <= sizeof(truncated))
        return;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(buffer + *used, available - sizeof(truncated),
                            format, arguments);
    va_end(arguments);
    if (written < 0)
        return;
    if ((size_t)written >= available - sizeof(truncated)) {
        memcpy(buffer + *used, truncated, sizeof(truncated));
        *used = PLUGIN_LIST_CAPACITY - sizeof(truncated);
    } else {
        *used += (size_t)written;
    }
}

char *aid_plugins_help(DaemonContext *dc, gboolean privileged)
{
    char *output = calloc(1, PLUGIN_LIST_CAPACITY);
    if (!output)
        return NULL;
    size_t used = 0;
    pthread_mutex_lock(&dc->plugins.mutex);
    append_line(output, &used, "\nPLUGIN COMMANDS\n");
    for (size_t index = 0; index < dc->plugins.count; ++index) {
        const AidPlugin *plugin = &dc->plugins.entries[index];
        if (!plugin->enabled)
            continue;
        const AIDPluginDescriptor *descriptor = plugin->descriptor;
        for (size_t operation_index = 0; operation_index < descriptor->operation_count;
             ++operation_index) {
            const AIDPluginOperation *operation = &descriptor->operations[operation_index];
            if (!(operation->flags & AID_PLUGIN_USER_CALLABLE) ||
                (!privileged && (operation->flags & AID_PLUGIN_PRIVILEGED)))
                continue;
            append_line(output, &used, "  %-24s %s%s\n", operation->command,
                        operation->description,
                        (operation->flags & AID_PLUGIN_PRIVILEGED) ? " [privileged]" : "");
        }
    }
    pthread_mutex_unlock(&dc->plugins.mutex);
    return output;
}

char *aid_plugins_manage(DaemonContext *dc, AidSession *session, const char *command)
{
    const char *arguments = skip_spaces(command + strlen("/plugins"));
    pthread_mutex_lock(&session->mutex);
    gboolean privileged = session->privilege_level == AID_PRIVILEGE_ENABLE;
    pthread_mutex_unlock(&session->mutex);

    if (!strcmp(arguments, "commands"))
        return aid_plugins_help(dc, privileged);

    char *output = calloc(1, PLUGIN_LIST_CAPACITY);
    if (!output)
        return NULL;
    size_t used = 0;
    pthread_mutex_lock(&dc->plugins.mutex);
    if (!*arguments || !strcmp(arguments, "status")) {
#ifdef WITH_PLUGINS
        const char *support = dc->plugins.enabled ? "enabled" : "disabled";
#else
        const char *support = "not compiled";
#endif
        append_line(output, &used, "Native plugins: %s (ABI %u)\nLoaded: %zu/%u\n",
                    support, AID_PLUGIN_ABI_VERSION, dc->plugins.count, AID_MAX_PLUGINS);
        append_line(output, &used, "AI tool dispatch: %s\n",
                    dc->plugins.ai_tools_enabled && dc->plugins.enabled ?
                    (!strcasecmp(dc->provider.provider, "gemini") ?
                     "enabled (Gemini)" : "enabled (OpenAI-compatible)") : "disabled");
        for (size_t index = 0; index < dc->plugins.count; ++index) {
            const AidPlugin *plugin = &dc->plugins.entries[index];
            append_line(output, &used, "  %-20s %-12s %-8s active=%zu\n",
                        plugin->descriptor->name, plugin->descriptor->version,
                        plugin->enabled ? "ENABLED" : "DISABLED", plugin->active_calls);
        }
    } else {
        const char *separator = strchr(arguments, ' ');
        size_t action_length = separator ? (size_t)(separator - arguments) : strlen(arguments);
        const char *name = separator ? skip_spaces(separator) : "";
        gboolean enable = action_length == 6 && !strncmp(arguments, "enable", 6);
        gboolean disable = action_length == 7 && !strncmp(arguments, "disable", 7);
        gboolean info = action_length == 4 && !strncmp(arguments, "info", 4);
        if ((enable || disable) && !privileged) {
            append_line(output, &used, "%% Insufficient privilege. Enter enable mode first.\n");
        } else if ((enable || disable || info) && *name && !strpbrk(name, " \t\r\n")) {
            AidPlugin *found = NULL;
            for (size_t index = 0; index < dc->plugins.count; ++index) {
                if (!strcmp(name, dc->plugins.entries[index].descriptor->name)) {
                    found = &dc->plugins.entries[index];
                    break;
                }
            }
            if (!found) {
                append_line(output, &used, "%% Unknown plugin '%s'.\n", name);
            } else if (info) {
                append_line(output, &used, "%s %s: %s\nState: %s\nOperations: %zu\nActive calls: %zu\n",
                            found->descriptor->name, found->descriptor->version,
                            found->descriptor->description, found->enabled ? "enabled" : "disabled",
                            found->descriptor->operation_count, found->active_calls);
            } else {
                found->enabled = enable;
                append_line(output, &used, "Plugin '%s' %s. Already running calls may finish.\n",
                            name, enable ? "enabled" : "disabled");
                /* No plugin callback or unload is performed here. */
                AID_INFO(dc, "PLUGIN", "session=%llu %s plugin=%s",
                         (unsigned long long)session->session_id,
                         enable ? "enabled" : "disabled", name);
            }
        } else {
            append_line(output, &used, "Usage: /plugins [status|commands|info <name>|enable <name>|disable <name>]\n");
        }
    }
    pthread_mutex_unlock(&dc->plugins.mutex);
    return output;
}

static char *execute_reserved(DaemonContext *dc, AidPlugin *plugin,
                              const AIDPluginOperation *operation,
                              uint64_t session_id, gboolean privileged,
                              guint64 auth_generation, const char *input, size_t input_length,
                              gboolean *success, AidSession *manual_session)
{
    /* No registry, session or listener mutex held while foreign code runs. */
    char *output = calloc(1, AID_PLUGIN_MAX_OUTPUT + 1);
    if (output) {
        AidFileOfferContext offer_context = {dc, manual_session, auth_generation};
        bool file_available = privileged && aid_file_transfer_available(&offer_context);
        AIDPluginIO io = {
            .struct_size = sizeof(AIDPluginIO),
            .session_id = session_id,
            .privileged = privileged,
            .command = operation->command,
            .input = input,
            .input_length = input_length,
            .output = output,
            .output_capacity = AID_PLUGIN_MAX_OUTPUT + 1,
            .auth_generation = auth_generation,
            .offer_file = file_available ? aid_file_transfer_offer : NULL,
            .file_context = file_available ? &offer_context : NULL
        };
        AID_DEBUG(dc, "PLUGIN", "session=%llu executing %s/%s",
                  (unsigned long long)session_id, plugin->descriptor->name, operation->name);
        int result = operation->execute(plugin->plugin_state, &io);
        if (io.output_length > AID_PLUGIN_MAX_OUTPUT ||
            strnlen(output, AID_PLUGIN_MAX_OUTPUT + 1) != io.output_length) {
            free(output);
            output = strdup("% Plugin returned invalid output.");
        } else if (result == 0) {
            *success = TRUE;
            if (!io.output_length) {
                free(output);
                output = strdup("Plugin completed.");
            }
        } else if (!io.output_length) {
            free(output);
            output = strdup("% Plugin operation failed.");
        }
        if (!*success)
            AID_WARN(dc, "PLUGIN", "session=%llu %s/%s failed", (unsigned long long)session_id,
                     plugin->descriptor->name, operation->name);
        else
            AID_TRACE(dc, "PLUGIN", "session=%llu %s completed", (unsigned long long)session_id,
                      operation->command);
    }
    pthread_mutex_lock(&dc->plugins.mutex);
    plugin->active_calls--;
    pthread_mutex_unlock(&dc->plugins.mutex);
    return output ? output : strdup("% Plugin response allocation failed.");
}

/* A UDP session is keyed by listener index as well as its peer address.
 * service_udp queues payloads on an encrypted listener only after AID1
 * decryption succeeds. Encryption does not change for a live listener slot
 * (stop/reset preserves it; add allocates a new slot). Check the live
 * listener under its lock and release that lock before invoking plugin code.
 * Never hold the session or registry mutex while acquiring the listener lock. */
static gboolean encrypted_udp_permitted(DaemonContext *dc, int listener_index,
                                        AidPlugin *plugin,
                                        const AIDPluginOperation *operation,
                                        const char *input)
{
#ifdef WITH_PLUGINS
    pthread_mutex_lock(&dc->listeners.mutex);
    gboolean encrypted = FALSE;
    if (listener_index >= 0 && listener_index < dc->listeners.count) {
        const AidListener *listener = &dc->listeners.entries[listener_index];
        encrypted = listener->type == AID_IO_UDP && listener->enabled &&
                    listener->opened && listener->fd >= 0 && listener->encryption_enabled;
    }
    pthread_mutex_unlock(&dc->listeners.mutex);
    if (!encrypted) {
        AID_DEBUG(dc, "PLUGIN", "encrypted UDP policy: listener %d is not an active encrypted UDP listener", listener_index);
        return FALSE;
    }

    /* Libraries remain pinned through session-worker shutdown. The optional
     * pure policy hook reads the plugin's immutable config and command; no
     * network I/O, mutation or secrets are needed to make the decision. */
    dlerror();
    void *policy_address = dlsym(plugin->library_handle, AID_PLUGIN_ENCRYPTED_UDP_POLICY);
    const char *symbol_error = dlerror();
    AIDPluginEncryptedUdpPolicy policy = NULL;
    _Static_assert(sizeof(policy) == sizeof(policy_address),
                   "unsupported function pointer representation");
    if (!symbol_error)
        memcpy(&policy, &policy_address, sizeof(policy_address));
    if (!policy) {
        AID_DEBUG(dc, "PLUGIN", "%s: encrypted UDP policy hook missing", operation->command);
        return FALSE;
    }
    gboolean allowed = policy(plugin->plugin_state, operation->command, input) == 1;
    if (!allowed)
        AID_DEBUG(dc, "PLUGIN", "%s: encrypted UDP denied by plugin policy", operation->command);
    return allowed;
#else
    (void)dc; (void)listener_index; (void)plugin; (void)operation; (void)input;
    return FALSE;
#endif
}

char *aid_plugins_execute(DaemonContext *dc, AidSession *session,
                          const char *payload, gboolean privileged_at_enqueue,
                          guint64 auth_generation, gboolean *success)
{
    *success = FALSE;
    pthread_mutex_lock(&session->mutex);
    gboolean privileged = privileged_at_enqueue &&
                          session->privilege_level == AID_PRIVILEGE_ENABLE &&
                          session->auth.generation == auth_generation;
    gboolean stopping = session->stopping;
    uint64_t session_id = session->session_id;
    AidIoType transport_type = session->transport_type;
    int listener_index = session->listener_index;
    gboolean local_session = transport_type == AID_IO_UNIX;
    pthread_mutex_unlock(&session->mutex);

    if (stopping || !atomic_load(&dc->runtime.running))
        return strdup("% Session shutting down.");

    AidPlugin *plugin = NULL;
    pthread_mutex_lock(&dc->plugins.mutex);
    const AIDPluginOperation *operation = find_operation(dc, payload, &plugin);
    const char *error = NULL;
    if (!operation)
        error = "% Unknown plugin command.";
    else if (!plugin->enabled)
        error = "% Plugin is disabled.";
    else if (!(operation->flags & AID_PLUGIN_USER_CALLABLE))
        error = "% Plugin operation is not user-callable.";
    else if ((operation->flags & AID_PLUGIN_PRIVILEGED) && !privileged)
        error = "% Insufficient privilege. Enter enable mode first.";
    else if ((operation->flags & AID_PLUGIN_LOCAL_ONLY) && !local_session)
        error = "% Plugin requires a local UNIX socket session.";
    else if ((operation->flags & AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP) &&
             !local_session && transport_type != AID_IO_UDP)
        error = "% Plugin requires a local UNIX socket or explicitly permitted encrypted UDP.";
    if (error) {
        pthread_mutex_unlock(&dc->plugins.mutex);
        return strdup(error);
    }
    const char *input = skip_spaces(skip_spaces(payload) + strlen(operation->command));
    size_t input_length = strlen(input);
    if (input_length > AID_PLUGIN_MAX_INPUT) {
        pthread_mutex_unlock(&dc->plugins.mutex);
        return strdup("% Plugin input exceeds maximum size.");
    }
    plugin->active_calls++;
    pthread_mutex_unlock(&dc->plugins.mutex);

    if ((operation->flags & AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP) && !local_session &&
        !encrypted_udp_permitted(dc, listener_index, plugin, operation, input)) {
        pthread_mutex_lock(&dc->plugins.mutex);
        plugin->active_calls--;
        pthread_mutex_unlock(&dc->plugins.mutex);
        return strdup("% Plugin requires a local UNIX socket or explicitly permitted encrypted UDP.");
    }
    return execute_reserved(dc, plugin, operation, session_id, privileged,
                            auth_generation, input, input_length, success, session);
}


/* Restricted reads are the only AI operations allowed to carry privilege.
 * Check both request snapshot and current generation, then immutable policy
 * and actual listener. No plugin callback runs under daemon locks. */
static gboolean restricted_read_permitted(DaemonContext *dc, AidSession *session,
                                          AidPlugin *plugin,
                                          const AIDPluginOperation *operation,
                                          gboolean privileged_at_enqueue,
                                          guint64 auth_generation,
                                          const char *input)
{
    if (!privileged_at_enqueue) return FALSE;
    pthread_mutex_lock(&session->mutex);
    gboolean authorized = !session->stopping &&
        session->privilege_level == AID_PRIVILEGE_ENABLE &&
        session->auth.generation == auth_generation;
    AidIoType transport = session->transport_type;
    int listener_index = session->listener_index;
    pthread_mutex_unlock(&session->mutex);
    if (!authorized) return FALSE;
#ifdef WITH_PLUGINS
    dlerror();
    void *address = dlsym(plugin->library_handle, AID_PLUGIN_AI_READ_POLICY);
    const char *error = dlerror();
    AIDPluginAIReadPolicy policy = NULL;
    _Static_assert(sizeof(policy) == sizeof(address), "unsupported function pointer representation");
    if (!error) memcpy(&policy, &address, sizeof(address));
    if (!policy || policy(plugin->plugin_state, operation->command) != 1)
        return FALSE;
    if (transport == AID_IO_UNIX) return TRUE;
    return transport == AID_IO_UDP &&
        (operation->flags & AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP) &&
        encrypted_udp_permitted(dc, listener_index, plugin, operation, input);
#else
    (void)dc; (void)plugin; (void)operation; (void)transport; (void)listener_index; (void)input;
    return FALSE;
#endif
}

gboolean aid_plugins_ai_read_allowed(DaemonContext *dc, AidSession *session,
                                     const AIDPluginOperation *requested_operation,
                                     gboolean privileged_at_enqueue,
                                     guint64 auth_generation)
{
    AidPlugin *plugin = NULL;
    pthread_mutex_lock(&dc->plugins.mutex);
    const AIDPluginOperation *operation = find_operation(dc, requested_operation->command, &plugin);
    gboolean candidate = dc->plugins.enabled && dc->plugins.ai_tools_enabled &&
        operation && operation == requested_operation && plugin->enabled &&
        (operation->flags & AID_PLUGIN_AI_RESTRICTED_READ);
    pthread_mutex_unlock(&dc->plugins.mutex);
    return candidate && restricted_read_permitted(dc, session, plugin, operation,
                                                  privileged_at_enqueue, auth_generation, NULL);
}

char *aid_plugins_execute_ai(DaemonContext *dc, AidSession *session,
                             const AIDPluginOperation *requested_operation,
                             const char *json_input, gboolean privileged_at_enqueue,
                             guint64 auth_generation, gboolean *success)
{
    *success = FALSE;
    if (!requested_operation || !json_input || strlen(json_input) > AID_PLUGIN_MAX_INPUT)
        return strdup("% Invalid AI tool input.");

    pthread_mutex_lock(&session->mutex);
    gboolean stopping = session->stopping;
    uint64_t session_id = session->session_id;
    pthread_mutex_unlock(&session->mutex);
    if (stopping || !atomic_load(&dc->runtime.running))
        return strdup("% Session shutting down.");

    AidPlugin *plugin = NULL;
    pthread_mutex_lock(&dc->plugins.mutex);
    const AIDPluginOperation *operation = find_operation(dc, requested_operation->command, &plugin);
    const uint32_t required_flags = AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT;
    gboolean restricted = operation && (operation->flags & AID_PLUGIN_AI_RESTRICTED_READ);
    if (!dc->plugins.ai_tools_enabled || !operation || operation != requested_operation ||
        !plugin->enabled || (operation->flags & required_flags) != required_flags ||
        (!restricted && (operation->flags & (AID_PLUGIN_PRIVILEGED | AID_PLUGIN_LOCAL_ONLY |
                                             AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP)))) {
        pthread_mutex_unlock(&dc->plugins.mutex);
        return strdup("% AI tool is unavailable or unauthorized.");
    }
    plugin->active_calls++;
    pthread_mutex_unlock(&dc->plugins.mutex);

    if (restricted && !restricted_read_permitted(dc, session, plugin, operation,
                                                privileged_at_enqueue, auth_generation, json_input)) {
        pthread_mutex_lock(&dc->plugins.mutex);
        plugin->active_calls--;
        pthread_mutex_unlock(&dc->plugins.mutex);
        AID_DEBUG(dc, "TOOL", "session=%llu restricted read denied",
                  (unsigned long long)session_id);
        return strdup("% AI tool is unavailable or unauthorized.");
    }
    AID_INFO(dc, "TOOL", "session=%llu invoking %s/%s",
             (unsigned long long)session_id, plugin->descriptor->name, operation->name);
    char *output = execute_reserved(dc, plugin, operation, session_id, restricted,
                                    auth_generation, json_input, strlen(json_input), success, NULL);
    /* A /disable, re-authentication or plugin disable while a read ran must
     * not deliver newly obtained data to the model. */
    if (restricted && !aid_plugins_ai_read_allowed(dc, session, operation,
                                                   privileged_at_enqueue, auth_generation)) {
        free(output);
        *success = FALSE;
        return strdup("% AI tool is unavailable or unauthorized.");
    }
    return output;
}
