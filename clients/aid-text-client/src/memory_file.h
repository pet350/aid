#ifndef AID_MEMORY_FILE_H
#define AID_MEMORY_FILE_H
#include "main.h"
int aid_client_memory_load(AppContext *app, bool missing_ok);
int aid_client_memory_save(AppContext *app);
#endif
