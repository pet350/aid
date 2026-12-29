#ifndef AID_MEMORY_FILE_H
#define AID_MEMORY_FILE_H
#include "main.h"
int aid_client_memory_storage_open(AppContext *app);
void aid_client_memory_storage_close(AppContext *app);
int aid_client_memory_load(AppContext *app, bool missing_ok);
int aid_client_memory_restore(AppContext *app, const char *selector);
int aid_client_memory_save(AppContext *app);
int aid_client_memory_list(AppContext *app);
bool aid_client_memory_title_valid(const char *title);
#endif
