#include "auto_chunk.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    DaemonContext dc = {0};
    dc.chunk.enabled = TRUE;
    dc.chunk.max_chunk = 32768;
    dc.chunk.overlap = 1024;
    /* Old overlap logic could rewind to offset zero on this UTF-8 character
     * followed by a newline and a long word, allocating forever. */
    size_t input_length = 65000;
    char *input = malloc(input_length + 1);
    assert(input);
    memset(input, 'x', input_length);
    memcpy(input, "\xc3\xa9\n", 3);
    memcpy(input + input_length - 4, "TAIL", 4);
    input[input_length] = '\0';
    AidChunks *chunks = aid_auto_chunk(&dc, input);
    assert(chunks && chunks->len >= 2 && chunks->len < 10);
    assert(!memcmp(chunks->items[0], input, 3));
    assert(strstr(chunks->items[chunks->len - 1], "TAIL"));
    for (size_t index = 0; index < chunks->len; ++index) {
        assert(strlen(chunks->items[index]) <= dc.chunk.max_chunk);
        assert(((unsigned char)chunks->items[index][0] & 0xc0) != 0x80);
    }
    assert(dc.chunk.complete && dc.chunk.bytes_processed == input_length);
    aid_auto_chunks_free(chunks);

    /* Pathological overlap must also remain bounded. */
    dc.chunk.overlap = SIZE_MAX;
    chunks = aid_auto_chunk(&dc, input);
    assert(chunks && chunks->len < 10);
    aid_auto_chunks_free(chunks);

    dc.chunk.max_chunk = 4;
    chunks = aid_auto_chunk(&dc, input);
    assert(!chunks && !dc.chunk.complete);
    free(input);
    puts("AUTO_CHUNK_FORWARD_PROGRESS=PASS");
    return 0;
}
