// Part of aid the Artificial intelligence Daemon
// config.h
// header file for handling configuration file
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_CONFIG_H
#define AID_CONFIG_H

#include "daemon_context.h"

// Function Prototype
int aid_config_load(DaemonContext *dc,const char *path);
int aid_config_finalize(DaemonContext *dc);
void aid_config_dump(const DaemonContext *dc);

#endif
