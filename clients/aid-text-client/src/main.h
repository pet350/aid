// Part of AID the Artificial Intelligence Daemon
// aid-text-client - by Peter Talbott, assisted by OpenAI
#ifndef MAIN_H
#define MAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <signal.h>
#include "aid_client.h"
#include "../../../common/conversation.h"

#ifndef AID_TEXT_CLIENT_VERSION
#define AID_TEXT_CLIENT_VERSION "development"
#endif
#define DEFAULT_HOST "127.0.0.1"
#define DEFAULT_PORT "5555"
#define DEFAULT_TIMEOUT_SECONDS 60
#define MAX_UDP_PAYLOAD AID_CLIENT_MAX_UDP_PAYLOAD
#define MAX_INPUT_SIZE (16U * 1024U * 1024U)
#define HISTORY_LIMIT 100U
#define LDAP_USERNAME_MAX 256U
#define LDAP_PASSWORD_MAX 1024U

typedef enum {
    COLOR_PROMPT, COLOR_INPUT, COLOR_OUTPUT, COLOR_ERROR, COLOR_COUNT
} ColorRole;

typedef enum { COLOR_AUTO, COLOR_ALWAYS, COLOR_NEVER } ColorMode;

typedef struct {
    char value[COLOR_COUNT][32];
    char sequence[COLOR_COUNT][32];
    ColorMode mode;
} ClientColors;

typedef struct {
    const char *host;
    const char *port;
    const char *unix_path;
    struct {
        const char *device;
        int baud, data_bits, stop_bits;
        char parity;
    } serial;
    const char *master_key;
    int timeout_seconds;
    AidClient *client;
    bool encrypted;
    bool allow_legacy_ldap;
} ClientConnection;

typedef struct {
    bool privileged;
    bool disconnected;
} ClientSession;

typedef struct {
    char *history[HISTORY_LIMIT];
    size_t count;
} ClientLineEditor;

#define AID_FACT_MAX 64U
#define AID_FACT_TEXT_MAX 512U
#define AID_FACT_ID_MAX 1000000000U
typedef struct {
    size_t id;
    char text[AID_FACT_TEXT_MAX + 1];
} ClientFact;

typedef struct {
    ClientFact entries[AID_FACT_MAX];
    size_t count, next_id;
} ClientFacts;

#define AID_MEMORY_UUID_SIZE 37
#define AID_MEMORY_TITLE_MAX 128
#define AID_MEMORY_PASSWORD_MAX 1024
typedef struct {
    const char *file_path, *directory, *requested_uuid, *requested_title;
    char *owned_path;
    char uuid[AID_MEMORY_UUID_SIZE], title[AID_MEMORY_TITLE_MAX + 1];
    char password[AID_MEMORY_PASSWORD_MAX + 1];
    int lock_fd;
    bool import_legacy, list_only;
} ClientMemoryStorage;

typedef struct {
    AidConversation history;
    struct {
        char *text;
        bool automatic;
        uint64_t last_attempt_turn;
    } summary;
    ClientFacts facts;
    size_t max_turns, max_bytes, context_bytes;
    bool enabled, negotiated;
    ClientMemoryStorage storage;
} ClientMemory;

typedef struct {
    const char *directory;
    const char *ca_file;
} ClientDownloads;

typedef struct AppContext {
    ClientConnection connection;
    ClientColors colors;
    ClientSession session;
    ClientLineEditor editor;
    ClientMemory memory;
    ClientDownloads downloads;
} AppContext;

extern volatile sig_atomic_t aid_stop_requested;

#endif
