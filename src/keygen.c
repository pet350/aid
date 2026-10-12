#include "crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--enable-password") == 0) {
        char *hash = aid_password_hash(argv[2]);
        if (!hash) return 1;
        puts(hash);
        free(hash);
        return 0;
    }
    if (argc == 3) {
        char *out = aid_crypt_to_hex(argv[2], argv[1]);
        if (!out) return 1;
        puts(out);
        free(out);
        return 0;
    }
    fprintf(stderr, "Usage: %s MASTER_KEY API_KEY\n", argv[0]);
    fprintf(stderr, "       %s --enable-password PASSWORD\n", argv[0]);
    return 2;
}
