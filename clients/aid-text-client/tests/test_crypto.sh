#!/bin/sh
set -eu

test_dir=$(mktemp -d)
trap 'rm -rf "$test_dir"' EXIT HUP INT TERM

cat > "$test_dir/crypto-test.c" <<'TESTEOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "crypto.h"

int main(void)
{
    const char *message = "hello from the AID encrypted UDP client";
    const char *key = "aid-client-test-key";
    char *wire = aid_transport_encrypt(message, key);
    char *plain;

    if (!wire || strncmp(wire, "AID1:", 5) != 0) return 1;
    plain = aid_transport_decrypt(wire, key);
    if (!plain || strcmp(plain, message) != 0) return 2;

    free(wire);
    free(plain);
    puts("crypto test: PASS");
    return 0;
}
TESTEOF

${CC:-cc} -O2 -Wall -Wextra -Wpedantic -std=c11 -D_GNU_SOURCE -I../libaidclient/src "$test_dir/crypto-test.c" ../libaidclient/src/crypto.c $(pkg-config --cflags --libs openssl) -o "$test_dir/crypto-test"
"$test_dir/crypto-test"
rm -f "$test_dir/crypto-test" "$test_dir/crypto-test.c"
