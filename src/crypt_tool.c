/* AID crypto diagnostics. Reuses the daemon's crypto implementation. */
#include "crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <termios.h>

static char *read_secret(const char *prompt) {
    FILE *terminal = fopen("/dev/tty", "r+");
    if (!terminal) return NULL;
    struct termios original, hidden;
    if (tcgetattr(fileno(terminal), &original)) { fclose(terminal); return NULL; }
    hidden = original;
    hidden.c_lflag &= ~(ECHO);
    fprintf(terminal, "%s", prompt);
    fflush(terminal);
    if (tcsetattr(fileno(terminal), TCSAFLUSH, &hidden)) { fclose(terminal); return NULL; }
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length = getline(&line, &capacity, terminal);
    tcsetattr(fileno(terminal), TCSAFLUSH, &original);
    fprintf(terminal, "\n");
    fclose(terminal);
    if (length < 0) { free(line); return NULL; }
    while (length && (line[length-1] == '\n' || line[length-1] == '\r')) line[--length] = 0;
    return line;
}
static void wipe_free(char *s) {
    if (!s) return;
    volatile char *p = s;
    size_t n = strlen(s);
    while (n--) *p++ = 0;
    free(s);
}
static int self_test(void) {
    const char *sample = "AID crypto diagnostic round trip";
    const char *master = "diagnostic-only-not-a-real-key";
    char *encoded = aid_crypt_to_hex(sample, master);
    char *decoded = encoded ? aid_hex_to_decrypt(encoded, master) : NULL;
    int key_ok = decoded && strcmp(decoded, sample) == 0;
    printf("Stored-key AES round trip: %s\n", key_ok ? "PASS" : "FAIL");
    free(encoded); wipe_free(decoded);
    char *packet = aid_transport_encrypt(sample, master);
    char *unpacked = packet ? aid_transport_decrypt(packet, master) : NULL;
    int udp_ok = unpacked && strcmp(unpacked, sample) == 0;
    printf("UDP transport round trip: %s\n", udp_ok ? "PASS" : "FAIL");
    free(packet); wipe_free(unpacked);
    return key_ok && udp_ok ? 0 : 1;
}
static int verify_key(const char *config_path) {
    FILE *f = fopen(config_path, "r");
    if (!f) { perror("opening config"); return 1; }
    char *line = NULL, *cipher = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) >= 0) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "api_key_encrypted=", 18) == 0) {
            p += 18;
            p[strcspn(p, "\r\n")] = 0;
            free(cipher);
            cipher = strdup(p);
        }
    }
    free(line); fclose(f);
    if (!cipher || !*cipher) {
        fprintf(stderr, "No api_key_encrypted entry found in %s\n", config_path);
        free(cipher); return 2;
    }
    char *master = read_secret("Master key (hidden): ");
    if (!master) { fprintf(stderr, "Unable to read master key from terminal\n"); free(cipher); return 2; }
    char *plain = aid_hex_to_decrypt(cipher, master);
    printf("Stored API key decryption: %s\n", plain && *plain ? "SUCCESS" : "FAILED");
    if (plain) printf("Decrypted key length: %zu bytes\n", strlen(plain));
    puts("Note: Decryption does not verify acceptance by the API provider.");
    int success = plain && *plain;
    free(cipher); wipe_free(master); wipe_free(plain);
    return success ? 0 : 1;
}
int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) return self_test();
    if (argc == 4 && strcmp(argv[1], "--verify-key") == 0 && strcmp(argv[2], "-c") == 0) return verify_key(argv[3]);
    fprintf(stderr, "Usage: %s --self-test\n       %s --verify-key -c /etc/aid/aid.conf\n", argv[0], argv[0]);
    return 2;
}
