// Part of AID — bounded, complete-turn conversation storage.
// Callers own synchronization. The byte budget includes node allocations.
#ifndef AID_CONVERSATION_H
#define AID_CONVERSATION_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct AidConversationTurn {
    struct AidConversationTurn *next, *previous;
    size_t length;
    bool private_turn; /* Excluded from automatic summarization. */
    char text[];
} AidConversationTurn;

typedef struct {
    AidConversationTurn *oldest, *newest;
    size_t bytes, count;
    uint64_t evicted, skipped;
} AidConversation;

void aid_conversation_clear(AidConversation *history);
void aid_conversation_trim(AidConversation *history, size_t max_bytes, size_t max_turns);
bool aid_conversation_append(AidConversation *history, const char *request,
                             const char *response, size_t max_bytes, size_t max_turns);
bool aid_conversation_import(AidConversation *history, const char *text, size_t length,
                             size_t max_bytes, size_t max_turns);
/* Snapshot a complete oldest prefix, excluding private turns. */
char *aid_conversation_prefix(const AidConversation *history, size_t max_bytes,
                              size_t max_turns, size_t *selected);
void aid_conversation_discard(AidConversation *history, size_t count);
char *aid_conversation_context(const AidConversation *history, size_t max_bytes);
char *aid_conversation_recall(const AidConversation *history, size_t max_bytes, const char *query);
int aid_memory_parse_size(const char *text, size_t minimum, size_t maximum, size_t *result);
#endif
