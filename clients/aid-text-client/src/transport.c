// Part of AID the Artificial Intelligence Daemon
// aid-text-client - libaidclient transport adapter
// By: Peter Talbott
// Assisted by: OpenAI
// 12/2026

#include "transport.h"
#include "colors.h"

static int cancelled(void *userdata)
{
    (void)userdata;
    return aid_stop_requested != 0;
}

int aid_connection_open(AppContext *app)
{
    AidClientOptions options;
    aid_client_options_init(&options);
    options.transport = app->connection.unix_path ? AID_CLIENT_UNIX :
        app->connection.encrypted ? AID_CLIENT_UDP_AID1 : AID_CLIENT_UDP_PLAIN;
    options.host = app->connection.host;
    options.port = app->connection.port;
    options.unix_path = app->connection.unix_path;
    options.master_key = app->connection.master_key;
    options.timeout_seconds = app->connection.timeout_seconds;
    options.cancelled = cancelled;
    if (app->connection.serial.device) {
        AidClientSerialOptions serial;
        aid_client_serial_options_init(&serial);
        serial.transport = app->connection.encrypted ?
            AID_CLIENT_SERIAL_AID1 : AID_CLIENT_SERIAL_PLAIN;
        serial.device = app->connection.serial.device;
        serial.baud = app->connection.serial.baud;
        serial.data_bits = app->connection.serial.data_bits;
        serial.stop_bits = app->connection.serial.stop_bits;
        serial.parity = app->connection.serial.parity;
        serial.master_key = options.master_key;
        serial.timeout_seconds = options.timeout_seconds;
        serial.cancelled = cancelled;
        app->connection.client = aid_client_create_serial(&serial);
    } else app->connection.client = aid_client_create(&options);
    if (!app->connection.client) {
        aid_color_error(app, "Invalid AID connection options or insufficient memory.");
        return -1;
    }
    if (aid_client_connect(app->connection.client)) {
        aid_color_error(app, aid_client_last_error(app->connection.client));
        aid_connection_close(app);
        return -1;
    }
    app->session.disconnected = false;
    return 0;
}

void aid_connection_close(AppContext *app)
{
    aid_client_destroy(app->connection.client);
    app->connection.client = NULL;
    app->session.disconnected = true;
    app->session.privileged = false;
}

int aid_connection_send(AppContext *app, const char *request)
{
    int result = aid_client_send(app->connection.client, request);
    if (result) aid_color_error(app, aid_client_last_error(app->connection.client));
    return result;
}

char *aid_receive_response(AppContext *app)
{
    char *response = aid_client_receive(app->connection.client);
    if (!response) aid_color_error(app, aid_client_last_error(app->connection.client));
    return response;
}

char *aid_exchange(AppContext *app, const char *request)
{
    return aid_connection_send(app, request) ? NULL : aid_receive_response(app);
}
