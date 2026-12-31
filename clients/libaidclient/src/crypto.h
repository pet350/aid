// Part of AID the Artificial Intelligence Daemon
// libaidclient - Internal AID1 protocol declarations
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026, 12/2026

#ifndef AID_CRYPTO_H
#define AID_CRYPTO_H

// Function Prototype
char *aid_crypt_to_hex(const char *plaintext,const char *master_key);
char *aid_hex_to_decrypt(const char *hex,const char *master_key);
char *aid_transport_encrypt(const char *plaintext,const char *master_key);
char *aid_transport_decrypt(const char *wire,const char *master_key);

#endif
