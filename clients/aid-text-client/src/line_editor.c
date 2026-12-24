// Interactive line editing and non-echoing password entry.
#include "line_editor.h"
#include "colors.h"

#include <ctype.h>
#include <errno.h>
#include <openssl/crypto.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

bool aid_sensitive_command(const char *command)
{
    while (isspace((unsigned char)*command)) ++command;
    return (!strncmp(command, "/auth", 5) &&
            (!command[5] || isspace((unsigned char)command[5]))) ||
           (!strncmp(command, "/enable", 7) && isspace((unsigned char)command[7]));
}

void aid_line_editor_shutdown(AppContext *app)
{
    for (size_t history_index = 0; history_index < app->editor.count; ++history_index)
        free(app->editor.history[history_index]);
    app->editor.count = 0;
}

static void remember_command(AppContext *app, const char *command)
{
    ClientLineEditor *editor = &app->editor;
    if (!*command || strlen(command) > MAX_UDP_PAYLOAD || aid_sensitive_command(command) ||
        (editor->count && !strcmp(editor->history[editor->count - 1], command))) return;
    char *saved_command = strdup(command);
    if (!saved_command) return;
    if (editor->count == HISTORY_LIMIT) {
        free(editor->history[0]);
        memmove(editor->history, editor->history + 1,
                (HISTORY_LIMIT - 1) * sizeof(*editor->history));
        --editor->count;
    }
    editor->history[editor->count++] = saved_command;
}

static void print_prompt(AppContext *app, const char *prompt)
{
    printf("%s%s%s%s", aid_color_sequence(app, COLOR_PROMPT), prompt,
           aid_color_reset(app, false), aid_color_sequence(app, COLOR_INPUT));
    fflush(stdout);
}

static void redraw_line(AppContext *app, const char *prompt, const char *line,
                        size_t length, size_t cursor)
{
    fputs("\r\033[2K", stdout);
    print_prompt(app, prompt);
    fwrite(line, 1, length, stdout);
    if (length > cursor) printf("\033[%zuD", length - cursor);
    fflush(stdout);
}

static int set_line(char **line, size_t *capacity, size_t *length,
                    size_t *cursor, const char *replacement)
{
    size_t replacement_length = strlen(replacement);
    if (replacement_length > MAX_INPUT_SIZE) return -1;
    if (replacement_length + 1 > *capacity) {
        char *expanded_line = realloc(*line, replacement_length + 1);
        if (!expanded_line) return -1;
        *line = expanded_line;
        *capacity = replacement_length + 1;
    }
    memcpy(*line, replacement, replacement_length + 1);
    *length = *cursor = replacement_length;
    return 0;
}

static int raw_terminal(struct termios *original, bool secret)
{
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, original)) return -1;
    struct termios raw = *original;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO | ECHONL | ISIG | IEXTEN);
    raw.c_iflag &= (tcflag_t)~IXON;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    return tcsetattr(STDIN_FILENO, secret ? TCSAFLUSH : TCSANOW, &raw);
}

static int read_byte(unsigned char *character)
{
    while (!aid_stop_requested) {
        ssize_t count = read(STDIN_FILENO, character, 1);
        if (count == 1) return 1;
        if (count < 0 && errno == EINTR) continue;
        return 0;
    }
    return 0;
}

static bool escape_byte(unsigned char *character)
{
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
    return poll(&input, 1, 80) > 0 && read_byte(character) == 1;
}

static char *read_redirected_line(AppContext *app, const char *prompt)
{
    print_prompt(app, prompt);
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length = getline(&line, &capacity, stdin);
    fputs(aid_color_reset(app, false), stdout);
    if (length < 0 || (size_t)length > MAX_INPUT_SIZE ||
        memchr(line, '\0', (size_t)length)) {
        free(line);
        return NULL;
    }
    while (length && (line[length - 1] == '\n' || line[length - 1] == '\r'))
        line[--length] = '\0';
    return line;
}

char *aid_read_line(AppContext *app, const char *prompt, bool history_enabled)
{
    if (!isatty(STDIN_FILENO)) {
        if (!history_enabled) return NULL;  // credentials require a terminal
        return read_redirected_line(app, prompt);
    }
    // When stdout is redirected, don't emit cursor control sequences there.
    if (!isatty(STDOUT_FILENO)) {
        if (!history_enabled) return NULL;
        return read_redirected_line(app, prompt);
    }

    struct termios original_settings;
    if (raw_terminal(&original_settings, false)) return NULL;
    size_t capacity = 128, length = 0, cursor = 0;
    size_t history_position = app->editor.count;
    char *line = calloc(capacity, 1);
    char *draft = NULL;
    bool completed = false;
    if (!line) goto restore;
    print_prompt(app, prompt);

    unsigned char character;
    while (read_byte(&character)) {
        if (character == '\r' || character == '\n') {
            if (history_enabled) remember_command(app, line);
            completed = true;
            break;
        }
        if (character == 3 || (character == 4 && !length)) break;
        if (character == 8 || character == 127) {
            if (cursor) {
                memmove(line + cursor - 1, line + cursor, length - cursor + 1);
                --cursor;
                --length;
            }
        } else if (character == 27) {
            unsigned char prefix, key;
            if (!escape_byte(&prefix)) {
                if (!history_enabled) break;
                continue;
            }
            if ((prefix != '[' && prefix != 'O') || !escape_byte(&key)) continue;
            if (history_enabled && key == 'A' && history_position > 0) {
                if (history_position == app->editor.count) {
                    free(draft);
                    draft = aid_sensitive_command(line) ? NULL : strdup(line);
                }
                --history_position;
                set_line(&line, &capacity, &length, &cursor, app->editor.history[history_position]);
            } else if (history_enabled && key == 'B' && history_position < app->editor.count) {
                ++history_position;
                set_line(&line, &capacity, &length, &cursor,
                         history_position == app->editor.count ? (draft ? draft : "") :
                         app->editor.history[history_position]);
            } else if (key == 'D' && cursor) --cursor;
            else if (key == 'C' && cursor < length) ++cursor;
            else if (key == 'H') cursor = 0;
            else if (key == 'F') cursor = length;
            else if (key == '3') {
                unsigned char terminator;
                if (escape_byte(&terminator) && terminator == '~' && cursor < length) {
                    memmove(line + cursor, line + cursor + 1, length - cursor);
                    --length;
                }
            }
        } else if (character == 21) {
            OPENSSL_cleanse(line, length);
            length = cursor = 0;
            line[0] = '\0';
        } else if (character >= 32 && character != 127 && length < MAX_INPUT_SIZE) {
            if (length + 2 > capacity) {
                size_t new_capacity = capacity * 2;
                char *expanded_line = realloc(line, new_capacity);
                if (!expanded_line) break;
                line = expanded_line;
                capacity = new_capacity;
            }
            memmove(line + cursor + 1, line + cursor, length - cursor + 1);
            line[cursor++] = (char)character;
            ++length;
        }
        redraw_line(app, prompt, line, length, cursor);
    }
    fputs(aid_color_reset(app, false), stdout);
    fputc('\n', stdout);
    fflush(stdout);
restore:
    tcsetattr(STDIN_FILENO, TCSANOW, &original_settings);
    free(draft);
    if (!completed && line) {
        OPENSSL_cleanse(line, capacity);
        free(line);
        line = NULL;
    }
    return line;
}

int aid_read_secret(AppContext *app, const char *prompt, char *secret, size_t capacity)
{
    if (capacity < 2) return -1;
    OPENSSL_cleanse(secret, capacity);
    struct termios original_settings;
    if (!isatty(STDOUT_FILENO) || raw_terminal(&original_settings, true)) {
        aid_color_error(app, "Password entry requires an interactive terminal.");
        return -1;
    }
    print_prompt(app, prompt);
    size_t length = 0;
    unsigned char character;
    bool completed = false, overflow = false;
    while (read_byte(&character)) {
        if (character == '\r' || character == '\n') {
            completed = !overflow && length > 0;
            break;
        }
        if (character == 3 || character == 4 || character == 27) break;
        if (character == 21) {
            OPENSSL_cleanse(secret, capacity);
            length = 0;
            overflow = false;
        } else if (character == 8 || character == 127) {
            if (length && !overflow) secret[--length] = '\0';
        } else if (character >= 32 && character != 127) {
            if (length + 1 < capacity && !overflow) {
                secret[length++] = (char)character;
                secret[length] = '\0';
            } else overflow = true;
        }
        // No feedback, history, or copies of password characters.
    }
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original_settings);
    printf("%s\n", aid_color_reset(app, false));
    fflush(stdout);
    if (!completed) {
        OPENSSL_cleanse(secret, capacity);
        if (overflow) aid_color_error(app, "Password exceeds the maximum length; authentication cancelled.");
        return -1;
    }
    return 0;
}
