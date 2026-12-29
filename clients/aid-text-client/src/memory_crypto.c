// OpenSSL AES-256-GCM, fresh salt and nonce on every save.
// The format version fixes the KDF parameters; no attacker-selected cost.
#include "memory_crypto.h"
#include <limits.h>
#include <string.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#define MEMORY_KDF_ITERATIONS 600000
#define MEMORY_KEY_SIZE 32

static int derive_key(const char *password, const unsigned char *header,
                      unsigned char key[MEMORY_KEY_SIZE])
{
    size_t length = strlen(password);
    if (!length || length > INT_MAX) return -1;
    return PKCS5_PBKDF2_HMAC(password, (int)length,
                            header + AID_MEMORY_MAGIC_SIZE, AID_MEMORY_SALT_SIZE,
                            MEMORY_KDF_ITERATIONS, EVP_sha256(), MEMORY_KEY_SIZE, key) == 1 ? 0 : -1;
}

int aid_memory_encrypt(unsigned char *payload, size_t length, const char *password,
                       unsigned char header[AID_MEMORY_HEADER_SIZE],
                       unsigned char tag[AID_MEMORY_TAG_SIZE])
{
    unsigned char key[MEMORY_KEY_SIZE] = {0}, final[EVP_MAX_BLOCK_LENGTH];
    EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
    int written = 0, tail = 0, result = -1;
    memcpy(header, AID_MEMORY_MAGIC, AID_MEMORY_MAGIC_SIZE);
    unsigned char *salt = header + AID_MEMORY_MAGIC_SIZE;
    unsigned char *nonce = salt + AID_MEMORY_SALT_SIZE;
    if (context && length <= INT_MAX && RAND_bytes(salt, AID_MEMORY_SALT_SIZE) == 1 &&
        RAND_bytes(nonce, AID_MEMORY_NONCE_SIZE) == 1 && !derive_key(password, header, key) &&
        EVP_EncryptInit_ex(context, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_IVLEN, AID_MEMORY_NONCE_SIZE, NULL) == 1 &&
        EVP_EncryptInit_ex(context, NULL, NULL, key, nonce) == 1 &&
        EVP_EncryptUpdate(context, NULL, &written, header, AID_MEMORY_HEADER_SIZE) == 1 &&
        EVP_EncryptUpdate(context, payload, &written, payload, (int)length) == 1 &&
        written == (int)length && EVP_EncryptFinal_ex(context, final, &tail) == 1 && tail == 0 &&
        EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_GET_TAG, AID_MEMORY_TAG_SIZE, tag) == 1)
        result = 0;
    OPENSSL_cleanse(key, sizeof(key));
    OPENSSL_cleanse(final, sizeof(final));
    EVP_CIPHER_CTX_free(context);
    return result;
}

int aid_memory_decrypt(unsigned char *payload, size_t length, const char *password,
                       const unsigned char header[AID_MEMORY_HEADER_SIZE],
                       const unsigned char tag[AID_MEMORY_TAG_SIZE])
{
    unsigned char key[MEMORY_KEY_SIZE] = {0}, final[EVP_MAX_BLOCK_LENGTH];
    EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
    const unsigned char *nonce = header + AID_MEMORY_MAGIC_SIZE + AID_MEMORY_SALT_SIZE;
    int written = 0, tail = 0, result = -1;
    if (context && length <= INT_MAX && !memcmp(header, AID_MEMORY_MAGIC, AID_MEMORY_MAGIC_SIZE) &&
        !derive_key(password, header, key) &&
        EVP_DecryptInit_ex(context, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1 &&
        EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_IVLEN, AID_MEMORY_NONCE_SIZE, NULL) == 1 &&
        EVP_DecryptInit_ex(context, NULL, NULL, key, nonce) == 1 &&
        EVP_DecryptUpdate(context, NULL, &written, header, AID_MEMORY_HEADER_SIZE) == 1 &&
        EVP_DecryptUpdate(context, payload, &written, payload, (int)length) == 1 &&
        written == (int)length &&
        EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_TAG, AID_MEMORY_TAG_SIZE, (void *)tag) == 1 &&
        EVP_DecryptFinal_ex(context, final, &tail) == 1 && tail == 0)
        result = 0;
    // Never let unauthenticated plaintext reach the parser.
    if (result) OPENSSL_cleanse(payload, length);
    OPENSSL_cleanse(key, sizeof(key));
    OPENSSL_cleanse(final, sizeof(final));
    EVP_CIPHER_CTX_free(context);
    return result;
}
