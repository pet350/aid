/* Confirmed local record administration. No AI or legacy UDP write dispatch. */
#define _POSIX_C_SOURCE 200809L
#include "ldap_plugin.h"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LDAP_WRITE_MAX_INPUT 4096

static char *trim(char *text)
{
    while (*text == ' ') ++text;
    char *end = text + strlen(text);
    while (end > text && end[-1] == ' ') --end;
    *end = 0;
    return text;
}

static bool allowed_attribute(const char *attribute, bool add)
{
    /* First write stage: ordinary record metadata, not credentials, account
     * control, group membership, ACLs, security descriptors or schema. */
    static const char *const metadata[] = {
        "description", "displayName", "givenName", "sn", "title",
        "telephoneNumber", "department", "mail"
    };
    for (size_t index = 0; index < sizeof(metadata)/sizeof(metadata[0]); ++index)
        if (!strcasecmp(attribute, metadata[index])) return true;
    return add && (!strcasecmp(attribute, "cn") || !strcasecmp(attribute, "ou") ||
                   !strcasecmp(attribute, "uid") || !strcasecmp(attribute, "objectClass"));
}

static bool allowed_class(const char *value)
{
    static const char *const classes[] = {
        "top", "organizationalUnit", "organizationalRole",
        "person", "organizationalPerson", "inetOrgPerson", "contact"
    };
    for (size_t index = 0; index < sizeof(classes)/sizeof(classes[0]); ++index)
        if (!strcasecmp(value, classes[index])) return true;
    return false;
}

static const char *operation_name(LdapWriteKind kind)
{
    switch (kind) {
    case LDAP_WRITE_ADD: return "ADD";
    case LDAP_WRITE_MODIFY: return "MODIFY";
    case LDAP_WRITE_DELETE: return "DELETE";
    case LDAP_WRITE_RENAME: return "RENAME";
    case LDAP_WRITE_SCHEMA_ADD: return "SCHEMA ADD";
    }
    return "UNKNOWN";
}

/* Even with an overly broad configured record writer, keep directory
 * configuration/schema trees out of ordinary record operations. The server's
 * delegated ACL is still the authoritative authorization boundary. */
static bool ordinary_record_dn(const char *dn)
{
    LDAPDN parsed = NULL;
    if (ldap_str2dn(dn, &parsed, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS || !parsed) {
        if (parsed) ldap_dnfree(parsed);
        return false;
    }
    bool allowed = true;
    static const char *const reserved[] = {"schema", "configuration", "config", "subschema"};
    for (size_t index = 0; parsed[index] && allowed; ++index) {
        for (size_t member = 0; parsed[index][member] && allowed; ++member) {
            LDAPAVA *ava = parsed[index][member];
            if (ava->la_attr.bv_len != 2 || strncasecmp(ava->la_attr.bv_val, "cn", 2)) continue;
            for (size_t name = 0; name < sizeof(reserved)/sizeof(reserved[0]); ++name)
                if (ava->la_value.bv_len == strlen(reserved[name]) &&
                    !strncasecmp(ava->la_value.bv_val, reserved[name], ava->la_value.bv_len))
                    allowed = false;
        }
    }
    ldap_dnfree(parsed);
    return allowed;
}

static bool valid_rename(const char *dn, const char *new_rdn)
{
    LDAPDN old = NULL, replacement = NULL;
    bool valid = false;
    if (!*new_rdn || strlen(new_rdn) > LDAP_WRITE_MAX_VALUE ||
        ldap_str2dn(dn, &old, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS ||
        ldap_str2dn(new_rdn, &replacement, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS ||
        !old || !old[0] || !old[0][0] || old[0][1] ||
        !replacement || !replacement[0] || replacement[1] ||
        !replacement[0][0] || replacement[0][1]) goto done;
    const struct berval *old_attr = &old[0][0]->la_attr;
    const struct berval *new_attr = &replacement[0][0]->la_attr;
    const struct berval *value = &replacement[0][0]->la_value;
    if (old_attr->bv_len != new_attr->bv_len ||
        strncasecmp(old_attr->bv_val, new_attr->bv_val, old_attr->bv_len) ||
        !((new_attr->bv_len == 2 && (!strncasecmp(new_attr->bv_val, "cn", 2) ||
                                     !strncasecmp(new_attr->bv_val, "ou", 2))) ||
          (new_attr->bv_len == 3 && !strncasecmp(new_attr->bv_val, "uid", 3))) ||
        !value->bv_len) goto done;
    for (size_t index = 0; index < value->bv_len; ++index)
        if ((unsigned char)value->bv_val[index] < 32 || (unsigned char)value->bv_val[index] > 126)
            goto done;
    valid = true;
done:
    if (old) ldap_dnfree(old);
    if (replacement) ldap_dnfree(replacement);
    return valid;
}

static bool parse_operation(const LdapPluginConfig *config, const char *input,
                            LdapWriteOperation *operation)
{
    /* A flat, bounded line grammar. No quoting, LDIF, external files,
     * wildcard, shell expansion or binary values. Only a full DN suffices. */
    size_t length = strlen(input);
    if (length > LDAP_WRITE_MAX_INPUT) return false;
    for (size_t index = 0; index < length; ++index)
        if ((unsigned char)input[index] < 32 || (unsigned char)input[index] > 126)
            return false;
    char buffer[LDAP_WRITE_MAX_INPUT + 1];
    memcpy(buffer, input, length + 1);
    char *field = strchr(buffer, '|');
    if (field) *field++ = 0;
    char *dn = trim(buffer);
    if (!*dn || strlen(dn) > LDAP_PLUGIN_MAX_DN ||
        !ldap_plugin_dn_is_descendant(dn, config->write_base_dn) || !ordinary_record_dn(dn))
        return false;
    memcpy(operation->dn, dn, strlen(dn) + 1);
    if (operation->kind == LDAP_WRITE_DELETE) return !field;
    if (operation->kind == LDAP_WRITE_RENAME) {
        if (!field || strchr(field, '|') || !valid_rename(dn, trim(field)) ||
            !ordinary_record_dn(trim(field))) return false;
        strcpy(operation->new_rdn, trim(field));
        return true;
    }
    if (!field) return false;
    bool add = operation->kind == LDAP_WRITE_ADD;
    bool structural_class = false;
    while (field) {
        char *next = strchr(field, '|');
        if (next) *next++ = 0;
        field = trim(field);
        char *separator = strchr(field, '=');
        if (!separator || operation->field_count == 12) return false;
        *separator++ = 0;
        const char *attribute = trim(field);
        const char *value = trim(separator);
        if (!*value || strlen(value) > LDAP_WRITE_MAX_VALUE ||
            !allowed_attribute(attribute, add)) return false;
        bool is_class = !strcasecmp(attribute, "objectClass");
        if (is_class) {
            if (!allowed_class(value)) return false;
            if (strcasecmp(value, "top")) structural_class = true;
        }
        for (size_t index = 0; index < operation->field_count; ++index) {
            const LdapWriteField *previous = &operation->fields[index];
            if (!strcasecmp(previous->attribute, attribute) &&
                (!is_class || !strcasecmp(previous->value, value))) return false;
        }
        LdapWriteField *destination = &operation->fields[operation->field_count++];
        snprintf(destination->attribute, sizeof(destination->attribute), "%s", attribute);
        memcpy(destination->value, value, strlen(value) + 1);
        field = next;
    }
    return operation->field_count && (!add || structural_class);
}

static void audit(const LdapRequestContext *request, const char *event,
                  const LdapWriteOperation *operation, int status)
{
    /* One bounded line under stdio's lock; no tokens, passwords or values.
     * DN contains only printable ASCII (validated during staging). */
    fprintf(stderr, "[LDAP-WRITE] session=%llu event=%s operation=%s dn=%s fields=%zu ldap_status=%d\n",
            (unsigned long long)request->io->session_id, event,
            operation_name(operation->kind), operation->dn,
            operation->field_count, status);
}

static int apply_operation(LdapPluginContext *context, LdapRequestContext *request,
                           LdapWriteOperation *operation)
{
    LDAPMod modifications[LDAP_WRITE_MAX_FIELDS] = {0};
    LDAPMod *modification_list[LDAP_WRITE_MAX_FIELDS + 1] = {0};
    char *values[LDAP_WRITE_MAX_FIELDS][LDAP_WRITE_MAX_FIELDS + 1] = {{0}};
    size_t value_counts[LDAP_WRITE_MAX_FIELDS] = {0};
    size_t modification_count = 0;
    for (size_t index = 0; index < operation->field_count; ++index) {
        LdapWriteField *field = &operation->fields[index];
        size_t slot = 0;
        for (; slot < modification_count; ++slot)
            if (!strcasecmp(modifications[slot].mod_type, field->attribute)) break;
        if (slot == modification_count) {
            modifications[slot].mod_op = (operation->kind == LDAP_WRITE_ADD || operation->kind == LDAP_WRITE_SCHEMA_ADD) ? LDAP_MOD_ADD : LDAP_MOD_REPLACE;
            modifications[slot].mod_type = field->attribute;
            modifications[slot].mod_values = values[slot];
            modification_list[slot] = &modifications[slot];
            ++modification_count;
        }
        values[slot][value_counts[slot]++] = field->value;
    }

    audit(request, "confirmed", operation, 0);
    bool schema = operation->kind == LDAP_WRITE_SCHEMA_ADD;
    if (schema ? ldap_plugin_connect_schema(context, request) : ldap_plugin_connect_write(context, request)) {
        audit(request, "connection-failed", operation, -1);
        ldap_plugin_disconnect(request);
        return -1;
    }
    /* No retry: a network failure after the server commits can be ambiguous. */
    if (schema && !ldap_plugin_schema_verify(context, request)) {
        audit(request, "schema-base-rejected", operation, -1);
        ldap_plugin_disconnect(request);
        return -1;
    }
    int status;
    switch (operation->kind) {
    case LDAP_WRITE_ADD:
    case LDAP_WRITE_SCHEMA_ADD:
        status = ldap_add_ext_s(request->connection, operation->dn, modification_list, NULL, NULL);
        break;
    case LDAP_WRITE_MODIFY:
        status = ldap_modify_ext_s(request->connection, operation->dn, modification_list, NULL, NULL);
        break;
    case LDAP_WRITE_DELETE:
        status = ldap_delete_ext_s(request->connection, operation->dn, NULL, NULL);
        break;
    case LDAP_WRITE_RENAME:
        status = ldap_rename_s(request->connection, operation->dn, operation->new_rdn, NULL, 1, NULL, NULL);
        break;
    default:
        status = LDAP_PARAM_ERROR;
    }
    ldap_plugin_disconnect(request);
    audit(request, "result", operation, status);
    if (status == LDAP_SUCCESS) {
        ldap_plugin_append(request, "LDAP write succeeded.\n");
        return 0;
    }
    ldap_plugin_append(request, "LDAP write did not report success: %s (%d). "
                       "Verify the record before preparing another write.\n",
                       ldap_err2string(status), status);
    return -1;
}

static void expire_pending(LdapWriteContext *writes, time_t now)
{
    for (size_t index = 0; index < LDAP_WRITE_MAX_PENDING; ++index)
        if (writes->pending[index].session_id && writes->pending[index].expires_at <= now)
            OPENSSL_cleanse(&writes->pending[index], sizeof(writes->pending[index]));
}

static LdapPendingWrite *find_pending(LdapWriteContext *writes, const AIDPluginIO *io)
{
    for (size_t index = 0; index < LDAP_WRITE_MAX_PENDING; ++index) {
        LdapPendingWrite *pending = &writes->pending[index];
        if (pending->session_id == io->session_id) {
            if (pending->auth_generation == io->auth_generation) return pending;
            OPENSSL_cleanse(pending, sizeof(*pending));
            return NULL;
        }
    }
    return NULL;
}

static int stage(LdapPluginContext *context, LdapRequestContext *request,
                 LdapWriteOperation *operation, time_t now)
{
    LdapPendingWrite prepared = {0};
    prepared.session_id = request->io->session_id;
    prepared.auth_generation = request->io->auth_generation;
    prepared.expires_at = now + LDAP_WRITE_TTL;
    unsigned char random_bytes[LDAP_WRITE_TOKEN_LENGTH / 2];
    if (RAND_bytes(random_bytes, sizeof(random_bytes)) != 1) {
        ldap_plugin_append(request, "LDAP: could not create confirmation token.");
        return -1;
    }
    for (size_t index = 0; index < sizeof(random_bytes); ++index)
        snprintf(prepared.token + 2 * index, 3, "%02x", (unsigned)random_bytes[index]);
    OPENSSL_cleanse(random_bytes, sizeof(random_bytes));

    ldap_plugin_append(request, "LDAP write preview (NOT applied)\nOperation: %s\nDN: ",
                       operation_name(operation->kind));
    ldap_plugin_value(request, operation->dn, strlen(operation->dn));
    ldap_plugin_append(request, "\n");
    if (operation->kind == LDAP_WRITE_MODIFY)
        ldap_plugin_append(request, "Replace listed attributes.\n");
    if (operation->kind == LDAP_WRITE_DELETE)
        ldap_plugin_append(request, "Delete this single entry; no recursive deletion requested.\n");
    if (operation->kind == LDAP_WRITE_RENAME) {
        ldap_plugin_append(request, "New RDN (same parent): ");
        ldap_plugin_value(request, operation->new_rdn, strlen(operation->new_rdn));
        ldap_plugin_append(request, "\nOld RDN value removed; descendants may be renamed by the server.\n");
    }
    if (operation->kind == LDAP_WRITE_SCHEMA_ADD)
        ldap_plugin_append(request, "WARNING: persistent schema addition; AD changes are forest-wide and cannot be deleted.\n");
    for (size_t index = 0; index < operation->field_count; ++index) {
        const LdapWriteField *field = &operation->fields[index];
        ldap_plugin_append(request, "%s: ", field->attribute);
        ldap_plugin_value(request, field->value, strlen(field->value));
        ldap_plugin_append(request, "\n");
    }
    ldap_plugin_append(request, "To apply within %d seconds: /ldap_write confirm %s\n"
                       "Cancel: /ldap_write cancel\n", LDAP_WRITE_TTL, prepared.token);
    if (request->truncated) {
        request->truncated = false;
        request->io->output_length = 0;
        request->io->output[0] = 0;
        ldap_plugin_append(request, "LDAP: preview exceeds output limit; no operation staged.");
        OPENSSL_cleanse(&prepared, sizeof(prepared));
        return -1;
    }

    prepared.operation = *operation;
    LdapWriteContext *writes = &context->writes;
    pthread_mutex_lock(&writes->mutex);
    expire_pending(writes, now);
    LdapPendingWrite *slot = find_pending(writes, request->io);
    if (!slot) {
        for (size_t index = 0; index < LDAP_WRITE_MAX_PENDING; ++index)
            if (!writes->pending[index].session_id) {
                slot = &writes->pending[index];
                break;
            }
    }
    if (slot) *slot = prepared;
    pthread_mutex_unlock(&writes->mutex);
    OPENSSL_cleanse(&prepared, sizeof(prepared));
    if (!slot) {
        request->io->output_length = 0;
        request->io->output[0] = 0;
        ldap_plugin_append(request, "LDAP: confirmation queue full; no operation staged.");
        return -1;
    }
    audit(request, "staged", operation, 0);
    return 0;
}

static int finish_pending(LdapPluginContext *context, LdapRequestContext *request,
                          const char *token, bool cancel, time_t now)
{
    LdapWriteOperation operation = {0};
    bool accepted = false;
    LdapWriteContext *writes = &context->writes;
    pthread_mutex_lock(&writes->mutex);
    expire_pending(writes, now);
    LdapPendingWrite *pending = find_pending(writes, request->io);
    if (pending && (cancel || (strlen(token) == LDAP_WRITE_TOKEN_LENGTH &&
        CRYPTO_memcmp(token, pending->token, LDAP_WRITE_TOKEN_LENGTH) == 0))) {
        operation = pending->operation;
        OPENSSL_cleanse(pending, sizeof(*pending)); /* Consume even on LDAP failure. */
        accepted = true;
    }
    pthread_mutex_unlock(&writes->mutex);
    if (!accepted) {
        ldap_plugin_append(request, "LDAP: no matching pending write (wrong session, token or expired).");
        return -1;
    }
    int result = 0;
    if (cancel) {
        audit(request, "cancelled", &operation, 0);
        ldap_plugin_append(request, "LDAP pending write cancelled.");
    } else {
        result = apply_operation(context, request, &operation);
    }
    OPENSSL_cleanse(&operation, sizeof(operation));
    return result;
}

int ldap_plugin_write(void *plugin_state, AIDPluginIO *io)
{
    LdapPluginContext *context = plugin_state;
    if (!context || !io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->privileged ||
        !io->session_id || !io->auth_generation || !io->command ||
        strcmp(io->command, "/ldap_write") || !io->input ||
        !io->output || io->output_capacity < 128 ||
        io->input_length > LDAP_WRITE_MAX_INPUT || io->input_length != strlen(io->input))
        return -1;
    io->output_length = 0;
    io->output[0] = 0;
    LdapRequestContext request = {.io = io};
    const char *input = io->input;
    if (!*input || !strcmp(input, "--help") || !strcmp(input, "help")) {
        ldap_plugin_append(&request,
            "LDAP record writes (local UNIX only, confirmation mandatory)\n"
            "  /ldap_write status\n"
            "  /ldap_write add FULL-DN | objectClass=organizationalUnit | ou=Name\n"
            "  /ldap_write modify FULL-DN | description=New value\n"
            "  /ldap_write delete FULL-DN\n"
            "  /ldap_write rename FULL-DN | CN=NewName\n"
            "  /ldap_write schema-attribute NAME | oid=OID | type=TYPE | single=BOOL\n"
            "  /ldap_write schema-class NAME | oid=OID | may=NAME [| may=NAME]\n"
            "  TYPE: string, integer, boolean. BOOL: Yes or No.\n"
            "  Schema commands accept optional | description=TEXT.\n"
            "  /ldap_write confirm TOKEN\n"
            "  /ldap_write cancel\n"
            "One pending operation per session; expires in %d seconds.\n"
            "Record writes: %s. Schema additions have a separate explicit gate. No AI, UDP, credential or membership writes.\n",
            LDAP_WRITE_TTL, context->config.allow_write ? "enabled" : "disabled");
        return 0;
    }
    if (!strcmp(input, "status")) {
        ldap_plugin_append(&request, "ALLOW_WRITE=%s\nWrite base: ",
                           context->config.allow_write ? "Yes" : "No");
        const char *base = context->config.write_base_dn;
        if (base) ldap_plugin_value(&request, base, strlen(base));
        else ldap_plugin_append(&request, "(not configured)");
        ldap_plugin_append(&request, "\nALLOW_DELETE=%s\nALLOW_RENAME=%s\nALLOW_SCHEMA_WRITE=%s\n",
                           context->config.allow_delete ? "Yes" : "No",
                           context->config.allow_rename ? "Yes" : "No",
                           context->config.schema.enabled ? "Yes" : "No");
        if (context->config.schema.enabled) {
            const LdapSchemaConfig *schema = &context->config.schema;
            ldap_plugin_append(&request, "Schema format: %s\nSchema base: %s\nOwned name prefix: %s\nOwned OID prefix: %s\n",
                               schema->format == LDAP_SCHEMA_AD ? "ad" : "openldap",
                               schema->base_dn, schema->name_prefix, schema->oid_prefix);
        }
        ldap_plugin_append(&request, "Local UNIX only; mandatory confirmation; no AI writes.\n");
        return 0;
    }
    struct timespec clock_value;
    if (clock_gettime(CLOCK_MONOTONIC, &clock_value)) {
        ldap_plugin_append(&request, "LDAP: monotonic clock unavailable.");
        return -1;
    }
    if (!strcmp(input, "cancel"))
        return finish_pending(context, &request, "", true, clock_value.tv_sec);
    if (!strncmp(input, "confirm ", 8))
        return finish_pending(context, &request, input + 8, false, clock_value.tv_sec);

    LdapWriteOperation operation = {0};
    bool attribute = !strncmp(input, "schema-attribute ", 17);
    bool schema_class = !strncmp(input, "schema-class ", 13);
    bool valid = false;
    if (attribute || schema_class) {
        if (!context->config.schema.enabled) {
            ldap_plugin_append(&request, "LDAP: schema writes disabled (ALLOW_SCHEMA_WRITE=No).");
            return -1;
        }
        valid = ldap_plugin_schema_prepare(&context->config, input + (attribute ? 17 : 13), attribute, &operation);
    } else {
        if (!context->config.allow_write) {
            ldap_plugin_append(&request, "LDAP: record writes disabled (ALLOW_WRITE=No).");
            return -1;
        }
        const char *arguments = NULL;
        if (!strncmp(input, "add ", 4)) {
            operation.kind = LDAP_WRITE_ADD; arguments = input + 4;
        } else if (!strncmp(input, "modify ", 7)) {
            operation.kind = LDAP_WRITE_MODIFY; arguments = input + 7;
        } else if (!strncmp(input, "delete ", 7) && context->config.allow_delete) {
            operation.kind = LDAP_WRITE_DELETE; arguments = input + 7;
        } else if (!strncmp(input, "rename ", 7) && context->config.allow_rename) {
            operation.kind = LDAP_WRITE_RENAME; arguments = input + 7;
        }
        valid = arguments && parse_operation(&context->config, arguments, &operation);
    }
    if (!valid) {
        ldap_plugin_append(&request, "LDAP: invalid write. Check enabled operations, scope, names and supported attributes/classes; see /ldap_write --help.");
        OPENSSL_cleanse(&operation, sizeof(operation));
        return -1;
    }
    int result = stage(context, &request, &operation, clock_value.tv_sec);
    OPENSSL_cleanse(&operation, sizeof(operation));
    return result;
}
