#ifndef AID_LINE_EDITOR_H
#define AID_LINE_EDITOR_H
#include "main.h"

char *aid_read_line(AppContext *app, const char *prompt, bool history_enabled);
int aid_read_secret(AppContext *app, const char *prompt, char *secret, size_t capacity);
void aid_line_editor_shutdown(AppContext *app);
bool aid_sensitive_command(const char *command);
#endif
