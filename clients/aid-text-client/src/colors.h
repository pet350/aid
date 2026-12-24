#ifndef AID_CLIENT_COLORS_H
#define AID_CLIENT_COLORS_H

#include "main.h"

void aid_colors_init(AppContext *app);
int aid_color_set(AppContext *app, ColorRole role, const char *value);
int aid_color_mode_set(AppContext *app, const char *value);
int aid_colors_environment(AppContext *app);
const char *aid_color_sequence(const AppContext *app, ColorRole role);
const char *aid_color_reset(const AppContext *app, bool error_stream);
void aid_color_error(AppContext *app, const char *message);
void aid_colors_list(void);
bool aid_colors_command(AppContext *app, const char *command);
#endif
