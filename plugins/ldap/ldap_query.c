/* Read-only directory queries; no LDAP write API is used. */
#include "ldap_plugin.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>

static const char truncated_message[] = "\n[Output limit reached; narrow the query.]\n";

void ldap_plugin_append(LdapRequestContext *request, const char *format, ...)
{
    AIDPluginIO *io = request->io;
    if (request->truncated) return;
    size_t available = io->output_capacity - io->output_length;
    if (available <= sizeof(truncated_message)) {
        request->truncated = true;
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(io->output + io->output_length,
                         available - sizeof(truncated_message), format, arguments);
    va_end(arguments);
    if (count < 0 || (size_t)count >= available - sizeof(truncated_message)) {
        memcpy(io->output + io->output_length, truncated_message, sizeof(truncated_message));
        io->output_length += sizeof(truncated_message) - 1;
        request->truncated = true;
    } else {
        io->output_length += (size_t)count;
    }
}

void ldap_plugin_value(LdapRequestContext *request, const char *value, size_t length)
{
    /* Escape controls, non-ASCII and backslash; directory-supplied text must
     * never inject terminal control sequences, newlines or fake prompts. */
    for (size_t index = 0; index < length && !request->truncated; ++index) {
        unsigned char character = (unsigned char)value[index];
        if (character >= 32 && character <= 126 && character != '\\')
            ldap_plugin_append(request, "%c", character);
        else
            ldap_plugin_append(request, "\\%02X", (unsigned)character);
    }
}

static bool compare_dn_suffix(const char *dn, const char *base, bool strict)
{
    LDAPDN parsed_dn = NULL, parsed_base = NULL;
    bool matches = false;
    if (ldap_str2dn(dn, &parsed_dn, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS ||
        ldap_str2dn(base, &parsed_base, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS ||
        !parsed_dn || !parsed_base) goto done;
    size_t dn_count = 0, base_count = 0;
    while (parsed_dn[dn_count]) ++dn_count;
    while (parsed_base[base_count]) ++base_count;
    if (dn_count < base_count || !base_count || (strict && dn_count == base_count)) goto done;
    matches = true;
    /* Conservatively require identical suffix values after LDAP parsing.
     * Attribute names are case-insensitive; arbitrary DN values need not be.
     * Directory ACLs remain the actual authorization boundary. */
    for (size_t index = 0; index < base_count && matches; ++index) {
        LDAPRDN dn_rdn = parsed_dn[dn_count - base_count + index];
        LDAPRDN base_rdn = parsed_base[index];
        size_t member = 0;
        for (; dn_rdn[member] && base_rdn[member]; ++member) {
            LDAPAVA *left = dn_rdn[member], *right = base_rdn[member];
            if (left->la_attr.bv_len != right->la_attr.bv_len ||
                strncasecmp(left->la_attr.bv_val, right->la_attr.bv_val, left->la_attr.bv_len) ||
                left->la_value.bv_len != right->la_value.bv_len ||
                memcmp(left->la_value.bv_val, right->la_value.bv_val, left->la_value.bv_len)) {
                matches = false;
                break;
            }
        }
        if (dn_rdn[member] || base_rdn[member]) matches = false;
    }
done:
    if (parsed_dn) ldap_dnfree(parsed_dn);
    if (parsed_base) ldap_dnfree(parsed_base);
    return matches;
}

static bool is_under_base(const char *dn, const char *base)
{
    return compare_dn_suffix(dn, base, false);
}

bool ldap_plugin_dn_is_descendant(const char *dn, const char *base)
{
    return compare_dn_suffix(dn, base, true);
}

/* Accept a full DN within the configured suffix, or an unambiguous relative
 * CN/OU/UID path. Never reinterpret an outside domain DN as a relative path. */
static bool resolve_dn(const char *input, const char *base, char *resolved, size_t capacity)
{
    size_t length = strlen(input);
    if (!length || length > LDAP_PLUGIN_MAX_DN) return false;
    if (is_under_base(input, base)) {
        if (length >= capacity) return false;
        memcpy(resolved, input, length + 1);
        return true;
    }
    LDAPDN parsed = NULL;
    if (ldap_str2dn(input, &parsed, LDAP_DN_FORMAT_LDAPV3) != LDAP_SUCCESS || !parsed) {
        if (parsed) ldap_dnfree(parsed);
        return false;
    }
    bool relative = parsed[0] != NULL;
    for (size_t index = 0; parsed[index] && relative; ++index) {
        for (size_t member = 0; parsed[index][member]; ++member) {
            const struct berval *attribute = &parsed[index][member]->la_attr;
            if (!((attribute->bv_len == 2 &&
                   (!strncasecmp(attribute->bv_val, "cn", 2) ||
                    !strncasecmp(attribute->bv_val, "ou", 2))) ||
                  (attribute->bv_len == 3 && !strncasecmp(attribute->bv_val, "uid", 3))))
                relative = false;
        }
    }
    ldap_dnfree(parsed);
    if (!relative || length + strlen(base) + 2 > capacity) return false;
    snprintf(resolved, capacity, "%s,%s", input, base);
    return is_under_base(resolved, base);
}

static char *root_attribute(LDAP *connection, LDAPMessage *result, const char *attribute)
{
    LDAPMessage *entry = ldap_first_entry(connection, result);
    if (!entry) return NULL;
    struct berval **values = ldap_get_values_len(connection, entry, attribute);
    char *copy = NULL;
    if (values && values[0] && !values[1] && values[0]->bv_len <= LDAP_PLUGIN_MAX_DN &&
        !memchr(values[0]->bv_val, 0, values[0]->bv_len)) {
        copy = malloc(values[0]->bv_len + 1);
        if (copy) {
            memcpy(copy, values[0]->bv_val, values[0]->bv_len);
            copy[values[0]->bv_len] = 0;
        }
    }
    if (values) ldap_value_free_len(values);
    return copy;
}

static char *root_attributes[] = {
    "namingContexts", "defaultNamingContext", "schemaNamingContext",
    "subschemaSubentry", "supportedLDAPVersion", "supportedControl",
    "supportedExtension", "vendorName", "vendorVersion", NULL
};

static char *record_attributes[] = {
    "objectClass", "cn", "ou", "uid", "sAMAccountName", "displayName",
    "description", "member", "memberOf", "memberUid", "mail",
    "givenName", "sn", "telephoneNumber", "title", "department", NULL
};

static char *schema_ad_attributes[] = {
    "objectClass", "cn", "lDAPDisplayName", "attributeID", "governsID",
    "attributeSyntax", "oMSyntax", "isSingleValued", "subClassOf",
    "mustContain", "mayContain", "isDefunct", NULL
};

static char *schema_openldap_attributes[] = {"attributeTypes", "objectClasses", NULL};
static char *dn_only[] = {"1.1", NULL};

static int search(const LdapPluginContext *context, LdapRequestContext *request,
                  const char *base, int scope, const char *filter, char **attributes,
                  int limit, LDAPMessage **result)
{
    struct timeval timeout = {.tv_sec = context->config.timeout_seconds};
    return ldap_search_ext_s(request->connection, base, scope, filter, attributes,
                             0, NULL, NULL, &timeout, limit, result);
}

static bool contains_name(const struct berval *value, const char *name)
{
    if (!name || !*name) return true;
    size_t length = strlen(name);
    if (length > value->bv_len) return false;
    for (size_t index = 0; index <= value->bv_len - length; ++index)
        if (!strncasecmp(value->bv_val + index, name, length)) return true;
    return false;
}

static void print_entries(LdapRequestContext *request, LDAPMessage *result,
                          char **attributes, const char *name, int limit)
{
    int count = 0;
    for (LDAPMessage *entry = ldap_first_entry(request->connection, result);
         entry && count < limit && !request->truncated;
         entry = ldap_next_entry(request->connection, entry)) {
        ++count;
        char *dn = ldap_get_dn(request->connection, entry);
        ldap_plugin_append(request, "dn: ");
        if (dn) {
            ldap_plugin_value(request, dn, strlen(dn));
            ldap_memfree(dn);
        }
        ldap_plugin_append(request, "\n");
        for (size_t index = 0; attributes[index] && !request->truncated; ++index) {
            if (!strcmp(attributes[index], "1.1")) continue;
            struct berval **values = ldap_get_values_len(request->connection, entry, attributes[index]);
            if (!values) continue;
            for (size_t value_index = 0; values[value_index] && !request->truncated; ++value_index) {
                if (!contains_name(values[value_index], name)) continue;
                ldap_plugin_append(request, "%s: ", attributes[index]);
                ldap_plugin_value(request, values[value_index]->bv_val, values[value_index]->bv_len);
                ldap_plugin_append(request, "\n");
            }
            ldap_value_free_len(values);
        }
        ldap_plugin_append(request, "\n");
    }
    ldap_plugin_append(request, "Entries shown: %d\n", count);
}

static int report_result(LdapRequestContext *request, LDAPMessage *result, int status,
                         char **attributes, const char *name, int limit)
{
    if (status == LDAP_SUCCESS || status == LDAP_SIZELIMIT_EXCEEDED ||
        status == LDAP_TIMELIMIT_EXCEEDED) {
        if (result) print_entries(request, result, attributes, name, limit);
        if (status != LDAP_SUCCESS)
            ldap_plugin_append(request, "Partial LDAP results: %s; narrow the query.\n", ldap_err2string(status));
    } else {
        ldap_plugin_append(request, "LDAP search failed: %s (%d)\n", ldap_err2string(status), status);
    }
    if (result) ldap_msgfree(result);
    return status == LDAP_SUCCESS || status == LDAP_SIZELIMIT_EXCEEDED ? 0 : -1;
}

static int query_schema(const LdapPluginContext *context, LdapRequestContext *request,
                        const char *name)
{
    LDAPMessage *result = NULL;
    int status = search(context, request, "", LDAP_SCOPE_BASE, "(objectClass=*)",
                        root_attributes, 1, &result);
    if (status != LDAP_SUCCESS || !result)
        return report_result(request, result, status, root_attributes, NULL, 1);
    char *ad_schema = root_attribute(request->connection, result, "schemaNamingContext");
    char *openldap_schema = root_attribute(request->connection, result, "subschemaSubentry");
    ldap_msgfree(result);
    result = NULL;
    int limit = context->config.max_search_results;
    if (ad_schema && *ad_schema) {
        /* Name is restricted to schema identifiers by the caller. */
        char filter[512] = "(|(objectClass=attributeSchema)(objectClass=classSchema))";
        if (*name)
            snprintf(filter, sizeof(filter),
                     "(&(|(objectClass=attributeSchema)(objectClass=classSchema))(|(lDAPDisplayName=%s)(cn=%s)))",
                     name, name);
        ldap_plugin_append(request, "AD-compatible schema\n");
        status = search(context, request, ad_schema, LDAP_SCOPE_ONELEVEL,
                        filter, schema_ad_attributes, limit, &result);
        free(ad_schema);
        free(openldap_schema);
        return report_result(request, result, status, schema_ad_attributes, NULL, limit);
    }
    free(ad_schema);
    if (!openldap_schema || !*openldap_schema) {
        free(openldap_schema);
        ldap_plugin_append(request, "LDAP: server did not advertise a schema location.");
        return -1;
    }
    ldap_plugin_append(request, "LDAP subschema (name filter is a case-insensitive substring)\n");
    status = search(context, request, openldap_schema, LDAP_SCOPE_BASE,
                    "(objectClass=subschema)", schema_openldap_attributes, 1, &result);
    free(openldap_schema);
    return report_result(request, result, status, schema_openldap_attributes, name, 1);
}

int ldap_plugin_query_at(const LdapPluginContext *context, LdapRequestContext *request,
                         const char *command, const char *arguments, const char *search_base)
{
    const LdapPluginConfig *config = &context->config;
    const char *base = config->base_dn;
    char resolved[LDAP_PLUGIN_MAX_DN + 1];
    int scope = config->search_scope;
    const char *filter = "(objectClass=*)";
    char **attributes = dn_only;
    int limit = config->max_search_results;
    bool schema = !strcmp(command, "schema");

    if (!strcmp(command, "get") || !strcmp(command, "tree")) {
        bool get = !strcmp(command, "get");
        if ((get && !*arguments) ||
            (*arguments && !resolve_dn(arguments, config->base_dn, resolved, sizeof(resolved)))) {
            ldap_plugin_append(request, "LDAP: provide a DN within the configured base or a relative CN/OU/UID path.");
            return -1;
        }
        if (*arguments) base = resolved;
        scope = get ? LDAP_SCOPE_BASE : LDAP_SCOPE_ONELEVEL;
        if (get) {
            attributes = record_attributes;
            limit = 1;
        }
    } else if (!strcmp(command, "search")) {
        size_t length = strlen(arguments);
        if (length < 3 || length > LDAP_PLUGIN_MAX_FILTER || arguments[0] != '(' ||
            arguments[length - 1] != ')') {
            ldap_plugin_append(request, "Usage: /ldap search (LDAP-filter)");
            return -1;
        }
        filter = arguments;
        if (search_base && *search_base) {
            if (!resolve_dn(search_base, config->base_dn, resolved, sizeof(resolved))) {
                ldap_plugin_append(request, "LDAP: provide a DN within the configured base or a relative CN/OU/UID path.");
                return -1;
            }
            base = resolved;
        }
    } else if (!strcmp(command, "rootdse")) {
        if (*arguments) goto usage;
        base = "";
        scope = LDAP_SCOPE_BASE;
        limit = 1;
        attributes = root_attributes;
    } else if (schema) {
        if (strlen(arguments) > 128) goto usage;
        for (const unsigned char *character = (const unsigned char *)arguments; *character; ++character)
            if (!isalnum(*character) && *character != '-' && *character != '.' && *character != '_')
                goto usage;
    } else goto usage;

    if (ldap_plugin_connect(context, request)) return -1;
    if (schema) return query_schema(context, request, arguments);
    LDAPMessage *result = NULL;
    int status = search(context, request, base, scope, filter, attributes, limit, &result);
    return report_result(request, result, status, attributes, NULL, limit);
usage:
    ldap_plugin_append(request, "LDAP: invalid arguments; see /ldap --help.");
    return -1;
}

int ldap_plugin_query(const LdapPluginContext *context, LdapRequestContext *request,
                      const char *command, const char *arguments)
{
    return ldap_plugin_query_at(context, request, command, arguments, NULL);
}
