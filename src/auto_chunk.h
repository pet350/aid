// Part of aid the Artificial intelligence Daemon
// auto_chunk.h
// header file for handling large amount of data into chunks of data
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_AUTO_CHUNK_H
#define AID_AUTO_CHUNK_H

#include "daemon_context.h"

typedef struct { 
    char **items; 
    size_t len; 
    size_t cap;
} AidChunks;

// Function prototypes
AidChunks *aid_auto_chunk(DaemonContext *d,const char *payload);
void aid_auto_chunks_free(AidChunks *a);
void aid_auto_chunk_reset(DaemonContext *d);

#endif
