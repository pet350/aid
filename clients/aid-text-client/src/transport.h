#ifndef AID_CLIENT_TRANSPORT_H
#define AID_CLIENT_TRANSPORT_H
#include "main.h"

int aid_connection_open(AppContext *app);
void aid_connection_close(AppContext *app);
int aid_connection_send(AppContext *app, const char *request);
char *aid_receive_response(AppContext *app);
char *aid_exchange(AppContext *app, const char *request);
#endif
