// AID memory extension v1. One line; encoded context is data, never a command.
#ifndef AID_MEMORY_PROTOCOL_H
#define AID_MEMORY_PROTOCOL_H
#include <stddef.h>
#define AID_MEMORY_CONTEXT_MAX 8192U
#define AID_SUMMARY_CAPABILITY "AID-SUMMARY/1"
#define AID_SUMMARY_QUERY "/memory summary capability"
#define AID_SUMMARY_PREFIX "/memory-summarize-v1 "
#define AID_SUMMARY_OK "AID-SUMMARY/1 OK\n"
#define AID_CLIENT_SUMMARY_MAX 2048U
#define AID_MEMORY_QUERY "/memory capability"
#define AID_MEMORY_CAPABILITY "AID-MEMORY/1"
#define AID_MEMORY_PREFIX "/memory-chat-v1 "
#define AID_MEMORY_OK "AID-MEMORY/1 OK\n"
char *aid_summary_encode(const char *context);
int aid_summary_decode(const char *packet, char **context);
char *aid_memory_encode(const char *context, const char *request);
int aid_memory_decode(const char *packet, char **context, char **request);
#endif
