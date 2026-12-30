#ifndef AID_CLIENT_FILE_DOWNLOAD_H
#define AID_CLIENT_FILE_DOWNLOAD_H
#include "main.h"
bool aid_client_download_requested(const char *command);
bool aid_client_download_ready(AppContext *app);
void aid_client_download_receive(AppContext *app, const char *offer);
#endif
