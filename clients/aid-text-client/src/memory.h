#ifndef AID_CLIENT_MEMORY_H
#define AID_CLIENT_MEMORY_H
#include "main.h"
void aid_client_memory_init(AppContext *app);
int aid_client_memory_negotiate(AppContext *app);
int aid_client_memory_command(AppContext *app, const char *command);
char *aid_client_memory_exchange(AppContext *app, const char *request);
void aid_client_memory_shutdown(AppContext *app);
#endif
