// Part of aid the Artificial intelligence Daemon
// auto_chunk.c
// functions handling large amount of data into chunks of data
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "auto_chunk.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static size_t safe_boundary(const char *payload, size_t start_offset, size_t candidate_offset)
{
    while (candidate_offset > start_offset &&
           ((unsigned char)payload[candidate_offset] & 0xc0) == 0x80) {
        candidate_offset--;
    }
    return candidate_offset;
}

static size_t natural_boundary(const char *payload, size_t start_offset, size_t limit_offset)
{
    size_t best_offset = limit_offset;

    for (size_t character_index = limit_offset; character_index > start_offset; character_index--) {
        char current_character = payload[character_index - 1];
        if (current_character == '\n' || current_character == '\r') {
            best_offset = character_index;
            break;
        }
    }

    if (best_offset == limit_offset) {
        for (size_t character_index = limit_offset; character_index > start_offset; character_index--) {
            if (isspace((unsigned char)payload[character_index - 1])) {
                best_offset = character_index;
                break;
            }
        }
    }

    return safe_boundary(payload, start_offset, best_offset);
}

void aid_auto_chunk_reset(DaemonContext *daemon_context)
{
    daemon_context->chunk.original_size = 0;
    daemon_context->chunk.chunk_count = 0;
    daemon_context->chunk.current_chunk = 0;
    daemon_context->chunk.current_chunk_size = 0;
    daemon_context->chunk.was_chunked = FALSE;
    daemon_context->chunk.processing = FALSE;
    daemon_context->chunk.complete = FALSE;
    daemon_context->chunk.total_bytes = 0;
    daemon_context->chunk.bytes_processed = 0;
}

static gboolean add_chunk(AidChunks *chunks, char *chunk_data)
{
    if (!chunks || !chunk_data || chunks->len >= 4096) {
        free(chunk_data);
        return FALSE;
    }
    if (chunks->len == chunks->cap) {
        size_t new_capacity = chunks->cap ? chunks->cap * 2 : 8;
        if (new_capacity < chunks->cap || new_capacity > SIZE_MAX / sizeof(char *)) {
            free(chunk_data);
            return FALSE;
        }
        char **new_items = realloc(chunks->items, new_capacity * sizeof(char *));
        if (!new_items) {
            free(chunk_data);
            return FALSE;
        }
        chunks->items = new_items;
        chunks->cap = new_capacity;
    }
    chunks->items[chunks->len++] = chunk_data;
    return TRUE;
}

AidChunks *aid_auto_chunk(DaemonContext *daemon_context, const char *payload)
{
    aid_auto_chunk_reset(daemon_context);
    AidChunks *chunks = calloc(1, sizeof(*chunks));
    if (!chunks || !payload) return chunks;

    size_t payload_length = strlen(payload);
    daemon_context->chunk.original_size = payload_length;
    daemon_context->chunk.total_bytes = payload_length;

    size_t maximum_chunk_size = daemon_context->chunk.max_chunk
                              ? daemon_context->chunk.max_chunk : 32768;
    /* Up to four bytes are required for a UTF-8 codepoint. */
    if (maximum_chunk_size < 4) maximum_chunk_size = 4;
    if (!daemon_context->chunk.enabled || payload_length <= maximum_chunk_size) {
        if (!add_chunk(chunks, strdup(payload))) {
            aid_auto_chunks_free(chunks);
            return NULL;
        }
        daemon_context->chunk.chunk_count = 1;
        daemon_context->chunk.current_chunk_size = payload_length;
        daemon_context->chunk.bytes_processed = payload_length;
        daemon_context->chunk.complete = TRUE;
        return chunks;
    }

    daemon_context->chunk.processing = TRUE;
    size_t start_offset = 0;

    while (start_offset < payload_length) {
        size_t chunk_start_offset = start_offset;
        size_t remaining_length = payload_length - start_offset;
        size_t limit_offset = remaining_length <= maximum_chunk_size
                            ? payload_length : start_offset + maximum_chunk_size;

        size_t end_offset = limit_offset;
        if (limit_offset != payload_length) {
            end_offset = natural_boundary(payload, start_offset, limit_offset);
            /* Do not select a stale newline/space deep in the overlap. */
            if (end_offset - start_offset < maximum_chunk_size / 2)
                end_offset = safe_boundary(payload, start_offset, limit_offset);
            if (end_offset <= start_offset)
                end_offset = limit_offset;
        }

        if (!add_chunk(chunks, strndup(payload + start_offset, end_offset - start_offset))) {
            aid_auto_chunks_free(chunks);
            daemon_context->chunk.processing = FALSE;
            daemon_context->chunk.complete = FALSE;
            return NULL;
        }
        daemon_context->chunk.bytes_processed = end_offset;
        start_offset = end_offset;

        if (start_offset < payload_length && daemon_context->chunk.overlap) {
            size_t chunk_span = end_offset - chunk_start_offset;
            size_t overlap_bytes = daemon_context->chunk.overlap;
            /* Retain overlap without repeatedly copying almost the same chunk. */
            if (overlap_bytes > chunk_span / 2)
                overlap_bytes = chunk_span / 2;
            start_offset = end_offset - overlap_bytes;
            while (start_offset > chunk_start_offset &&
                   ((unsigned char)payload[start_offset] & 0xc0) == 0x80) {
                start_offset--;
            }
            /* A UTF-8 rewind must never keep or move behind the old start. */
            if (start_offset <= chunk_start_offset)
                start_offset = end_offset;
        }
    }

    daemon_context->chunk.chunk_count = chunks->len;
    daemon_context->chunk.was_chunked = chunks->len > 1;
    daemon_context->chunk.current_chunk_size =
        chunks->len ? strlen(chunks->items[chunks->len - 1]) : 0;
    daemon_context->chunk.processing = FALSE;
    daemon_context->chunk.complete = TRUE;

    return chunks;
}

void aid_auto_chunks_free(AidChunks *chunks)
{
    if (!chunks) return;
    for (size_t chunk_index = 0; chunk_index < chunks->len; chunk_index++) {
        free(chunks->items[chunk_index]);
    }
    free(chunks->items);
    free(chunks);
}
