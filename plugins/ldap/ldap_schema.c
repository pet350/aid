/* Confirmed, additive custom schema administration. No raw LDIF or schema
 * deletion/replacement. Generated attributes are previewed before commit. */
#define _POSIX_C_SOURCE 200809L
#include "ldap_plugin.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>

#define SCHEMA_NAME_MAX 64
#define SCHEMA_MAY_MAX 6
#define SCHEMA_INPUT_MAX 4096

static bool valid_identifier(const char *name)
{
    if (!name || !isalpha((unsigned char)name[0]) || strlen(name) > SCHEMA_NAME_MAX)
        return false;
    for (const unsigned char *character = (const unsigned char *)name; *character; ++character)
        if (*character > 127 || (!isalnum(*character) && *character != '-')) return false;
    return true;
}

static bool valid_oid(const char *oid)
{
    if (!oid || strlen(oid) > 128 || oid[0] < '0' || oid[0] > '2' || oid[1] != '.')
        return false;
    size_t arcs = 0;
    unsigned second = 0;
    const char *cursor = oid;
    while (*cursor) {
        if (!isdigit((unsigned char)*cursor) ||
            (*cursor == '0' && isdigit((unsigned char)cursor[1]))) return false;
        size_t digits = 0;
        while (isdigit((unsigned char)*cursor)) {
            if (++digits > 10) return false;
            if (arcs == 1 && second <= 39) second = second * 10 + (unsigned)(*cursor - '0');
            ++cursor;
        }
        ++arcs;
        if (!*cursor) break;
        if (*cursor++ != '.' || !*cursor) return false;
    }
    return arcs >= 3 && (oid[0] == '2' || second <= 39);
}

static bool parsed_dn(const char *dn)
{
    LDAPDN parsed = NULL;
    bool valid = dn && *dn && ldap_str2dn(dn, &parsed, LDAP_DN_FORMAT_LDAPV3) == LDAP_SUCCESS &&
                 parsed && parsed[0];
    if (parsed) ldap_dnfree(parsed);
    return valid;
}

static bool printable(const char *text)
{
    if (!text) return false;
    for (const unsigned char *character = (const unsigned char *)text; *character; ++character)
        if (*character < 32 || *character > 126) return false;
    return true;
}

static bool owned_name(const LdapSchemaConfig *schema, const char *name)
{
    size_t prefix_length = strlen(schema->name_prefix);
    return valid_identifier(name) && strlen(name) > prefix_length &&
           !strncasecmp(name, schema->name_prefix, prefix_length);
}

static bool owned_oid(const LdapSchemaConfig *schema, const char *oid)
{
    size_t prefix_length = strlen(schema->oid_prefix);
    return valid_oid(oid) && strlen(oid) > prefix_length + 1 &&
           !strncmp(oid, schema->oid_prefix, prefix_length) && oid[prefix_length] == '.';
}

bool ldap_plugin_schema_config_valid(const LdapPluginConfig *config)
{
    const LdapSchemaConfig *schema = &config->schema;
    if (!schema->enabled || (schema->format != LDAP_SCHEMA_AD && schema->format != LDAP_SCHEMA_OPENLDAP) ||
        !parsed_dn(schema->base_dn) || !printable(schema->base_dn) ||
        !parsed_dn(schema->bind_dn) || !schema->password || !*schema->password ||
        !strcasecmp(schema->bind_dn, config->lookup_bind_dn) ||
        (config->write_bind_dn && !strcasecmp(schema->bind_dn, config->write_bind_dn)) ||
        !valid_oid(schema->oid_prefix) || !valid_identifier(schema->name_prefix) ||
        strlen(schema->name_prefix) < 3 || strlen(schema->name_prefix) > 40)
        return false;
    if (schema->format == LDAP_SCHEMA_OPENLDAP &&
        strcasecmp(schema->base_dn, "cn=schema,cn=config")) return false;
    /* The AD base is verified against the actual server's RootDSE at commit.
     * Do not allow record writes into/above a separately enabled schema base. */
    if (config->allow_write &&
        (!strcasecmp(config->write_base_dn, schema->base_dn) ||
         ldap_plugin_dn_is_descendant(config->write_base_dn, schema->base_dn) ||
         ldap_plugin_dn_is_descendant(schema->base_dn, config->write_base_dn)))
        return false;
    return true;
}

static char *trim(char *text)
{
    while (*text == ' ') ++text;
    char *end = text + strlen(text);
    while (end > text && end[-1] == ' ') *--end = 0;
    return text;
}

static bool add_field(LdapWriteOperation *operation, const char *attribute, const char *value)
{
    if (operation->field_count >= LDAP_WRITE_MAX_FIELDS ||
        strlen(attribute) >= sizeof(operation->fields[0].attribute) ||
        strlen(value) > LDAP_WRITE_MAX_VALUE || !*value) return false;
    LdapWriteField *field = &operation->fields[operation->field_count++];
    strcpy(field->attribute, attribute);
    strcpy(field->value, value);
    return true;
}

typedef struct {
    const char *ad_syntax;
    const char *ad_om;
    const char *open_syntax;
    const char *open_equality;
    const char *name;
} AttributeSyntax;

static const AttributeSyntax syntaxes[] = {
    {"2.5.5.12", "64", "1.3.6.1.4.1.1466.115.121.1.15", "caseIgnoreMatch", "string"},
    {"2.5.5.9", "2", "1.3.6.1.4.1.1466.115.121.1.27", "integerMatch", "integer"},
    {"2.5.5.8", "1", "1.3.6.1.4.1.1466.115.121.1.7", "booleanMatch", "boolean"}
};

bool ldap_plugin_schema_prepare(const LdapPluginConfig *config, const char *input,
                                bool attribute, LdapWriteOperation *operation)
{
    const LdapSchemaConfig *schema = &config->schema;
    if (!schema->enabled || !printable(input) || strlen(input) > SCHEMA_INPUT_MAX) return false;
    char buffer[SCHEMA_INPUT_MAX + 1];
    strcpy(buffer, input);
    char *option = strchr(buffer, '|');
    if (!option) return false;
    *option++ = 0;
    const char *name = trim(buffer);
    if (!owned_name(schema, name)) return false;
    const char *oid = NULL, *description = NULL, *single = NULL;
    const AttributeSyntax *syntax = NULL;
    const char *may[SCHEMA_MAY_MAX] = {0};
    size_t may_count = 0;
    while (option) {
        char *next = strchr(option, '|');
        if (next) *next++ = 0;
        char *separator = strchr(option, '=');
        if (!separator) return false;
        *separator++ = 0;
        const char *key = trim(option), *value = trim(separator);
        if (!*value) return false;
        if (!strcasecmp(key, "oid") && !oid && owned_oid(schema, value)) oid = value;
        else if (!strcasecmp(key, "description") && !description &&
                 strlen(value) <= 96 && !strchr(value, '\'') && !strchr(value, '\\')) description = value;
        else if (attribute && !strcasecmp(key, "type") && !syntax) {
            for (size_t index = 0; index < sizeof(syntaxes)/sizeof(syntaxes[0]); ++index)
                if (!strcasecmp(value, syntaxes[index].name)) syntax = &syntaxes[index];
            if (!syntax) return false;
        } else if (attribute && !strcasecmp(key, "single") && !single) {
            if (!strcasecmp(value, "yes")) single = "TRUE";
            else if (!strcasecmp(value, "no")) single = "FALSE";
            else return false;
        } else if (!attribute && !strcasecmp(key, "may") && may_count < SCHEMA_MAY_MAX &&
                   owned_name(schema, value)) {
            for (size_t index = 0; index < may_count; ++index)
                if (!strcasecmp(may[index], value)) return false;
            may[may_count++] = value;
        } else return false;
        option = next;
    }
    if (!oid || (attribute ? !syntax || !single : !may_count)) return false;
    int length = snprintf(operation->dn, sizeof(operation->dn), "CN=%s,%s", name, schema->base_dn);
    if (length < 0 || (size_t)length >= sizeof(operation->dn)) return false;
    operation->kind = LDAP_WRITE_SCHEMA_ADD;
    if (schema->format == LDAP_SCHEMA_AD) {
        if (!add_field(operation, "objectClass", attribute ? "attributeSchema" : "classSchema") ||
            !add_field(operation, "cn", name) || !add_field(operation, "lDAPDisplayName", name) ||
            !add_field(operation, "adminDisplayName", name) ||
            !add_field(operation, attribute ? "attributeID" : "governsID", oid)) return false;
        if (description && !add_field(operation, "description", description)) return false;
        if (attribute)
            return add_field(operation, "attributeSyntax", syntax->ad_syntax) &&
                   add_field(operation, "oMSyntax", syntax->ad_om) &&
                   add_field(operation, "isSingleValued", single) &&
                   add_field(operation, "searchFlags", "0") &&
                   add_field(operation, "isMemberOfPartialAttributeSet", "FALSE");
        if (!add_field(operation, "subClassOf", "top") ||
            !add_field(operation, "objectClassCategory", "3")) return false;
        for (size_t index = 0; index < may_count; ++index)
            if (!add_field(operation, "mayContain", may[index])) return false;
        return true;
    }

    char definition[LDAP_WRITE_MAX_VALUE + 1];
    length = snprintf(definition, sizeof(definition), "( %s NAME '%s'%s%s%s", oid, name,
                      description ? " DESC '" : "", description ? description : "", description ? "'" : "");
    if (length < 0 || (size_t)length >= sizeof(definition)) return false;
    size_t used = (size_t)length;
    if (attribute) {
        length = snprintf(definition + used, sizeof(definition) - used, " EQUALITY %s SYNTAX %s%s )",
                          syntax->open_equality, syntax->open_syntax,
                          !strcmp(single, "TRUE") ? " SINGLE-VALUE" : "");
        if (length < 0 || (size_t)length >= sizeof(definition) - used) return false;
    } else {
        length = snprintf(definition + used, sizeof(definition) - used, " SUP top AUXILIARY MAY (");
        if (length < 0 || (size_t)length >= sizeof(definition) - used) return false;
        used += (size_t)length;
        for (size_t index = 0; index < may_count; ++index) {
            length = snprintf(definition + used, sizeof(definition) - used, "%s %s", index ? " $" : "", may[index]);
            if (length < 0 || (size_t)length >= sizeof(definition) - used) return false;
            used += (size_t)length;
        }
        length = snprintf(definition + used, sizeof(definition) - used, " ) )");
        if (length < 0 || (size_t)length >= sizeof(definition) - used) return false;
    }
    return add_field(operation, "objectClass", "olcSchemaConfig") &&
           add_field(operation, "cn", name) &&
           add_field(operation, attribute ? "olcAttributeTypes" : "olcObjectClasses", definition);
}

bool ldap_plugin_schema_verify(const LdapPluginContext *context, LdapRequestContext *request)
{
    const LdapSchemaConfig *schema = &context->config.schema;
    bool active_directory = schema->format == LDAP_SCHEMA_AD;
    char *attributes[] = {active_directory ? "schemaNamingContext" : "objectClass", NULL};
    LDAPMessage *result = NULL;
    struct timeval timeout = {.tv_sec = context->config.timeout_seconds};
    int status = ldap_search_ext_s(request->connection,
                                   active_directory ? "" : schema->base_dn,
                                   LDAP_SCOPE_BASE, active_directory ? "(objectClass=*)" : "(objectClass=olcSchemaConfig)",
                                   attributes, 0, NULL, NULL, &timeout, 1, &result);
    bool verified = false;
    if (status == LDAP_SUCCESS && result && ldap_count_entries(request->connection, result) == 1) {
        LDAPMessage *entry = ldap_first_entry(request->connection, result);
        struct berval **values = ldap_get_values_len(request->connection, entry, attributes[0]);
        const char *expected = active_directory ? schema->base_dn : "olcSchemaConfig";
        for (size_t index = 0; values && values[index]; ++index)
            if (values[index]->bv_len == strlen(expected) &&
                !strncasecmp(values[index]->bv_val, expected, values[index]->bv_len))
                verified = true;
        if (values) ldap_value_free_len(values);
    }
    if (result) ldap_msgfree(result);
    if (!verified)
        ldap_plugin_append(request, "LDAP: configured schema base could not be verified against server; no write performed.\n");
    return verified;
}
