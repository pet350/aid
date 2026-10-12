#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/crypto.h"

int main(void)
{
    const char *plain = "AID 0.2 transport test";
    const char *key = "test-master-key";
    char *wire = aid_transport_encrypt(plain, key);
    if (!wire || strncmp(wire, "AID1:", 5) != 0) return 1;

    char *roundtrip = aid_transport_decrypt(wire, key);
    if (!roundtrip || strcmp(roundtrip, plain) != 0) return 2;

    char *wrong = aid_transport_decrypt(wire, "wrong-key");
    if (wrong) return 3;

    free(wire);
    free(roundtrip);
    return 0;
}
