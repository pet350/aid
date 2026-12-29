// Part of AID — shared bounded conversation storage for daemon and clients.
#include "conversation.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int aid_memory_parse_size(const char *text, size_t minimum, size_t maximum, size_t *result)
{
    if (!text || !result || !isdigit((unsigned char)*text)) return -1;
    errno = 0;
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno || *end || value < minimum || value > maximum) return -1;
    *result = (size_t)value;
    return 0;
}

static void evict_oldest(AidConversation *history)
{
    AidConversationTurn *turn = history->oldest;
    if (!turn) return;
    history->oldest = turn->next;
    if (history->oldest) history->oldest->previous = NULL;
    else history->newest = NULL;
    history->bytes -= sizeof(*turn) + turn->length + 1;
    --history->count;
    ++history->evicted;
    free(turn);
}

void aid_conversation_clear(AidConversation *history)
{
    while (history->oldest) evict_oldest(history);
}

void aid_conversation_trim(AidConversation *history, size_t max_bytes, size_t max_turns)
{
    while (history->count > max_turns || history->bytes > max_bytes)
        evict_oldest(history);
}

static AidConversationTurn *allocate_turn(AidConversation *history, size_t length,
                                           size_t max_bytes, size_t max_turns)
{
    if (!max_turns || max_bytes <= sizeof(AidConversationTurn) ||
        length > max_bytes - sizeof(AidConversationTurn) - 1) {
        ++history->skipped;
        return NULL;
    }
    size_t allocated = sizeof(AidConversationTurn) + length + 1;
    aid_conversation_trim(history, max_bytes - allocated, max_turns - 1);
    AidConversationTurn *turn = malloc(allocated);
    if (!turn) {
        ++history->skipped;
        return NULL;
    }
    turn->length = length;
    turn->private_turn = false;
    turn->next = NULL;
    turn->previous = history->newest;
    if (history->newest) history->newest->next = turn;
    else history->oldest = turn;
    history->newest = turn;
    history->bytes += allocated;
    ++history->count;
    return turn;
}

bool aid_conversation_import(AidConversation *history, const char *text, size_t length,
                             size_t max_bytes, size_t max_turns)
{
    if (!length || memchr(text, '\0', length)) return false;
    AidConversationTurn *turn = allocate_turn(history, length, max_bytes, max_turns);
    if (!turn) return false;
    memcpy(turn->text, text, length);
    turn->text[length] = '\0';
    return true;
}

bool aid_conversation_append(AidConversation *history, const char *request,
                             const char *response, size_t max_bytes, size_t max_turns)
{
    static const char user_label[] = "USER:\n";
    static const char assistant_label[] = "\nASSISTANT:\n";
    const size_t overhead = sizeof(AidConversationTurn) + sizeof(user_label) - 1
        + sizeof(assistant_label) - 1 + 2;
    size_t request_length = strlen(request), response_length = strlen(response);
    if (!max_turns || max_bytes < overhead || request_length > max_bytes - overhead ||
        response_length > max_bytes - overhead - request_length) {
        ++history->skipped;
        return false;
    }
    size_t length = overhead + request_length + response_length - sizeof(AidConversationTurn) - 1;
    AidConversationTurn *turn = allocate_turn(history, length, max_bytes, max_turns);
    if (!turn) return false;
    snprintf(turn->text, turn->length + 1, "%s%s%s%s\n",
             user_label, request, assistant_label, response);
    return true;
}

void aid_conversation_discard(AidConversation *history, size_t count)
{
    while (count-- && history->oldest) evict_oldest(history);
}

char *aid_conversation_prefix(const AidConversation *history, size_t max_bytes,
                              size_t max_turns, size_t *selected)
{
    *selected = 0;
    size_t length = 0;
    for (const AidConversationTurn *turn = history->oldest; turn && *selected < max_turns; turn = turn->next) {
        if (turn->private_turn || turn->length > max_bytes - length) break;
        length += turn->length;
        ++*selected;
    }
    char *text = malloc(length + 1);
    if (!text) { *selected = 0; return NULL; }
    size_t offset = 0;
    const AidConversationTurn *turn = history->oldest;
    for (size_t index = 0; index < *selected; ++index, turn = turn->next) {
        memcpy(text + offset, turn->text, turn->length);
        offset += turn->length;
    }
    text[offset] = 0;
    return text;
}

char *aid_conversation_context(const AidConversation *history, size_t max_bytes)
{
    size_t length = 0;
    for (const AidConversationTurn *turn = history->newest; turn; turn = turn->previous)
        if (turn->length <= max_bytes - length) length += turn->length;
    char *context = malloc(length + 1);
    if (!context) return NULL;
    size_t offset = length;
    context[offset] = '\0';
    size_t remaining = max_bytes;
    for (const AidConversationTurn *turn = history->newest; turn; turn = turn->previous) {
        if (turn->length > remaining) continue;
        remaining -= turn->length;
        offset -= turn->length;
        memcpy(context + offset, turn->text, turn->length);
    }
    return context;
}

// Client recall: reserve recent conversational context, then spend remaining
// space on older turns sharing words with the current question. No extra AI calls.
#define RECALL_WORDS 16U
#define RECALL_WORD_LENGTH 32U
typedef struct {
    char text[RECALL_WORD_LENGTH + 1];
    size_t length;
} RecallWord;

static bool word_char(unsigned char value)
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
           (value >= '0' && value <= '9');
}

static bool word_equals(const char *text, size_t length, const RecallWord *word)
{
    if (length != word->length) return false;
    for (size_t index = 0; index < length; ++index)
        if (tolower((unsigned char)text[index]) != (unsigned char)word->text[index]) return false;
    return true;
}

static bool common_word(const char *word)
{
    static const char *const stop_words[] = {
        "the", "and", "for", "you", "your", "that", "this", "with", "what",
        "was", "were", "are", "have", "had", "can", "could", "would", "should",
        "how", "when", "where", "which", "about", "tell", "please", "from", "did",
        "does", "not", "but", "our", "has", "will", "been", "remember", "said",
        "user", "assistant", "reply", "just", "some", "more"
    };
    for (size_t index = 0; index < sizeof(stop_words)/sizeof(stop_words[0]); ++index)
        if (!strcmp(word, stop_words[index])) return true;
    return false;
}

static size_t recall_words(const char *query, RecallWord words[RECALL_WORDS])
{
    size_t count = 0;
    // Only a bounded sample of the new request is used to rank older context.
    size_t length = strnlen(query, 2048);
    for (size_t offset = 0; offset < length && count < RECALL_WORDS;) {
        if (!word_char((unsigned char)query[offset])) { ++offset; continue; }
        size_t start = offset;
        while (offset < length && word_char((unsigned char)query[offset])) ++offset;
        size_t span = offset - start;
        if (span < 3 || span > RECALL_WORD_LENGTH) continue;
        RecallWord candidate = {.length = span};
        for (size_t index = 0; index < span; ++index)
            candidate.text[index] = (char)tolower((unsigned char)query[start + index]);
        if (common_word(candidate.text)) continue;
        bool duplicate = false;
        for (size_t index = 0; index < count; ++index)
            if (!strcmp(candidate.text, words[index].text)) duplicate = true;
        if (!duplicate) words[count++] = candidate;
    }
    return count;
}

static unsigned recall_score(const AidConversationTurn *turn, const RecallWord *words, size_t count)
{
    unsigned score = 0;
    unsigned found = 0;
    for (size_t offset = 0; offset < turn->length && score < count;) {
        if (!word_char((unsigned char)turn->text[offset])) { ++offset; continue; }
        size_t start = offset;
        while (offset < turn->length && word_char((unsigned char)turn->text[offset])) ++offset;
        for (size_t index = 0; index < count; ++index)
            if (!(found & (1u << index)) &&
                word_equals(turn->text + start, offset - start, &words[index])) {
                found |= 1u << index;
                ++score;
            }
    }
    return score;
}

typedef struct {
    const AidConversationTurn *turn;
    unsigned score;
    bool selected;
} RecallCandidate;

char *aid_conversation_recall(const AidConversation *history, size_t max_bytes, const char *query)
{
    RecallWord words[RECALL_WORDS] = {0};
    size_t word_count = recall_words(query, words);
    if (!word_count || !max_bytes || !history->count) return aid_conversation_context(history, max_bytes);
    if (history->count > 4096) return aid_conversation_context(history, max_bytes);
    RecallCandidate *candidates = calloc(history->count, sizeof(*candidates));
    if (!candidates) return aid_conversation_context(history, max_bytes);
    size_t count = 0, retained = 0;
    for (const AidConversationTurn *turn = history->newest; turn; turn = turn->previous) {
        if (turn->length > max_bytes) continue;
        RecallCandidate *candidate = &candidates[count++];
        candidate->turn = turn;
        // Half of the context for recent turns, always include the newest
        // fitting turn even when it alone exceeds the recent quota.
        if (!retained || (retained <= max_bytes / 2 && turn->length <= max_bytes / 2 - retained)) {
            candidate->selected = true;
            retained += turn->length;
        } else candidate->score = recall_score(turn, words, word_count);
    }
    for (;;) {
        size_t best = count;
        for (size_t index = 0; index < count; ++index)
            if (!candidates[index].selected && candidates[index].turn->length <= max_bytes - retained &&
                (best == count || candidates[index].score > candidates[best].score))
                best = index;
        if (best == count) break;
        candidates[best].selected = true;
        retained += candidates[best].turn->length;
    }
    char *context = malloc(retained + 1);
    if (context) {
        size_t offset = retained;
        context[offset] = 0;
        // Candidates were collected newest-first; render chronologically.
        for (size_t index = 0; index < count; ++index) {
            if (!candidates[index].selected) continue;
            offset -= candidates[index].turn->length;
            memcpy(context + offset, candidates[index].turn->text, candidates[index].turn->length);
        }
    }
    free(candidates);
    return context;
}
