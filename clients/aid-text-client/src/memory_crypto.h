// AID encrypted conversation envelope v3; independent of the wire protocol.
#ifndef AID_MEMORY_CRYPTO_H
#define AID_MEMORY_CRYPTO_H
#include <stddef.h>
#define AID_MEMORY_MAGIC "AID-MEMORY-ENC 3\n"
#define AID_MEMORY_MAGIC_SIZE (sizeof(AID_MEMORY_MAGIC) - 1)
#define AID_MEMORY_SALT_SIZE 16
#define AID_MEMORY_NONCE_SIZE 12
#define AID_MEMORY_TAG_SIZE 16
#define AID_MEMORY_HEADER_SIZE (AID_MEMORY_MAGIC_SIZE + AID_MEMORY_SALT_SIZE + AID_MEMORY_NONCE_SIZE)
int aid_memory_encrypt(unsigned char *payload, size_t length, const char *password,
                       unsigned char header[AID_MEMORY_HEADER_SIZE],
                       unsigned char tag[AID_MEMORY_TAG_SIZE]);
int aid_memory_decrypt(unsigned char *payload, size_t length, const char *password,
                       const unsigned char header[AID_MEMORY_HEADER_SIZE],
                       const unsigned char tag[AID_MEMORY_TAG_SIZE]);
#endif
