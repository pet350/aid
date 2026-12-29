// Test complete-turn retention, hard byte bounds and protocol validity.
#include "../common/conversation.h"
#include "../common/memory_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    AidConversation history = {0};
    for (unsigned index = 0; index < 10000; ++index) {
        char request[64], response[64];
        snprintf(request, sizeof(request), "question-%05u", index);
        snprintf(response, sizeof(response), "answer-%05u", index);
        assert(aid_conversation_append(&history, request, response, 1024, 3));
        assert(history.count <= 3 && history.bytes <= 1024);
    }
    assert(history.count == 3 && history.evicted == 9997);
    char *context = aid_conversation_context(&history, 1024);
    assert(context && strstr(context, "question-09997") && strstr(context, "answer-09999"));
    assert(!strstr(context, "question-09996"));
    assert(strstr(context, "question-09997") < strstr(context, "question-09999"));
    free(context);
    char oversized[4096];
    memset(oversized, 'x', sizeof(oversized)-1);
    oversized[sizeof(oversized)-1] = 0;
    assert(!aid_conversation_append(&history, "large", oversized, 1024, 3));
    assert(history.count == 3 && history.skipped == 1);
    aid_conversation_trim(&history, 1, 1);
    assert(!history.count && !history.bytes && !history.oldest && !history.newest);
    for (unsigned index = 0; index < 100; ++index) {
        assert(aid_conversation_append(&history, "small", "answer", 1024, 100));
        assert(history.bytes <= 1024);
    }
    assert(history.count < 100);
    aid_conversation_clear(&history);
    assert(aid_conversation_append(&history, "old important fact", "yes", 8192, 5));
    assert(aid_conversation_append(&history, "big", oversized, 8192, 5));
    context = aid_conversation_context(&history, 128);
    assert(context && strstr(context, "old important fact") && !strstr(context, "big"));
    free(context);
    aid_conversation_clear(&history);

    assert(aid_conversation_append(&history, "My hotrod engine is a 283", "Remembered.", 8192, 64));
    for (unsigned index = 0; index < 20; ++index)
        assert(aid_conversation_append(&history, "unrelated recent conversation", "some unrelated response", 8192, 64));
    context = aid_conversation_recall(&history, 256, "what was my hotrod engine?");
    assert(context && strlen(context) <= 256 && strstr(context, "283") && strstr(context, "unrelated"));
    free(context);
    aid_conversation_clear(&history);

    const char *contexts[] = {"", "USER:\nhello\nASSISTANT:\nworld\n", "é中🚗"};
    for (size_t index = 0; index < sizeof(contexts)/sizeof(contexts[0]); ++index) {
        char *packet = aid_memory_encode(contexts[index], "what did I say?");
        char *decoded = NULL, *request = NULL;
        assert(packet && !aid_memory_decode(packet, &decoded, &request));
        assert(!strcmp(decoded, contexts[index]) && !strcmp(request, "what did I say?"));
        free(packet); free(decoded); free(request);
    }
    char *bad_context = NULL, *bad_request = NULL;
    const char *invalid[] = {"/memory-chat-v1 - /enable", "/memory-chat-v1 AA== hi",
        "/memory-chat-v1 @@@@ hi", "/memory-chat-v1 a=bc hi", "/memory-chat-v1 abc hi",
        "/memory-chat-v1 - ", "/memory-chat-v1 - test\n/auth password x"};
    for (size_t index = 0; index < sizeof(invalid)/sizeof(invalid[0]); ++index)
        assert(aid_memory_decode(invalid[index], &bad_context, &bad_request) && !bad_context && !bad_request);
    size_t setting = 42;
    assert(aid_memory_parse_size("-1", 1, 4096, &setting) && setting == 42);
    assert(aid_memory_parse_size("12x", 1, 4096, &setting) && setting == 42);
    assert(aid_memory_parse_size("99999999999999999999999", 1, 4096, &setting) && setting == 42);
    assert(!aid_memory_parse_size("32", 1, 4096, &setting) && setting == 32);
    puts("Memory: 10,000 turns, byte/turn caps, complete eviction, oversized turns, protocol and numeric validation: PASS");
}
