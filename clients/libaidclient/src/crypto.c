// Part of AID the Artificial Intelligence Daemon
// libaidclient - AID1 protocol encryption and decryption
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026, 12/2026

#include <openssl/evp.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include "crypto.h"

#define SALT_LEN 16
#define IV_LEN 16
#define KEY_LEN 32

static void hex_encode(const unsigned char *in, size_t length, char *out)
{
    if (!out || (!in && length > 0)) return;
    for (size_t byte_index = 0; byte_index < length; byte_index++) {
        sprintf(out + byte_index * 2, "%02x", in[byte_index]);
    }
    out[length * 2] = '\0';
}

static int hex_value(char character)
{
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

static unsigned char *hex_decode(const char *hex, size_t *decoded_length)
{
    size_t hex_length = strlen(hex);
    if (hex_length % 2) return NULL;
    unsigned char *decoded = malloc(hex_length / 2 ? hex_length / 2 : 1);
    if (!decoded) return NULL;
    for (size_t byte_index = 0; byte_index < hex_length / 2; ++byte_index) {
        int high = hex_value(hex[byte_index * 2]);
        int low = hex_value(hex[byte_index * 2 + 1]);
        if (high < 0 || low < 0) {
            free(decoded);
            return NULL;
        }
        decoded[byte_index] = (unsigned char)((high << 4) | low);
    }
    *decoded_length = hex_length / 2;
    return decoded;
}

static int derive(const char *master, const unsigned char *salt, unsigned char key[KEY_LEN])
{
    if (!master || !salt || !key) return 0;
    size_t master_length = strlen(master);
    if (master_length > INT_MAX) return 0;
    return PKCS5_PBKDF2_HMAC(master, (int)master_length, salt, SALT_LEN, 10000,
                             EVP_sha256(), KEY_LEN, key);
}

char *aid_crypt_to_hex(const char *plaintext, const char *master)
{
    if (!plaintext || !master) return NULL;
    unsigned char salt[SALT_LEN], iv[IV_LEN], key[KEY_LEN] = {0};
    size_t plaintext_length = strlen(plaintext);
    if (plaintext_length > INT_MAX || plaintext_length > SIZE_MAX - EVP_MAX_BLOCK_LENGTH) return NULL;
    if (RAND_bytes(salt, SALT_LEN) != 1 || RAND_bytes(iv, IV_LEN) != 1 || !derive(master, salt, key)) {
        OPENSSL_cleanse(key, sizeof(key));
        return NULL;
    }

    EVP_CIPHER_CTX *cipher_context = EVP_CIPHER_CTX_new();
    if (!cipher_context) { OPENSSL_cleanse(key, sizeof(key)); return NULL; }
    unsigned char *ciphertext = malloc(plaintext_length + EVP_MAX_BLOCK_LENGTH);
    if (!ciphertext) { EVP_CIPHER_CTX_free(cipher_context); OPENSSL_cleanse(key, sizeof(key)); return NULL; }

    int output_length = 0;
    int ciphertext_length = 0;
    int initialized = EVP_EncryptInit_ex(cipher_context, EVP_aes_256_cbc(), NULL, key, iv);
    OPENSSL_cleanse(key, sizeof(key));
    if (initialized != 1 ||
        EVP_EncryptUpdate(cipher_context, ciphertext, &output_length,
                          (const unsigned char *)plaintext, (int)plaintext_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(ciphertext);
        return NULL;
    }
    ciphertext_length = output_length;
    if (EVP_EncryptFinal_ex(cipher_context, ciphertext + ciphertext_length, &output_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(ciphertext);
        return NULL;
    }
    ciphertext_length += output_length;
    EVP_CIPHER_CTX_free(cipher_context);

    size_t total_length = SALT_LEN + IV_LEN + (size_t)ciphertext_length;
    if (total_length > (SIZE_MAX - 1) / 2) { free(ciphertext); return NULL; }
    unsigned char *encrypted_blob = malloc(total_length);
    char *hex_output = malloc(total_length * 2 + 1);
    if (!encrypted_blob || !hex_output) {
        free(encrypted_blob);
        free(hex_output);
        free(ciphertext);
        return NULL;
    }
    memcpy(encrypted_blob, salt, SALT_LEN);
    memcpy(encrypted_blob + SALT_LEN, iv, IV_LEN);
    memcpy(encrypted_blob + SALT_LEN + IV_LEN, ciphertext, (size_t)ciphertext_length);
    hex_encode(encrypted_blob, total_length, hex_output);
    free(encrypted_blob);
    free(ciphertext);
    return hex_output;
}

char *aid_hex_to_decrypt(const char *hex, const char *master)
{
    if (!hex || !master || !*hex) return NULL;

    size_t blob_length = 0;
    unsigned char *encrypted_blob = hex_decode(hex, &blob_length);
    if (!encrypted_blob || blob_length <= SALT_LEN + IV_LEN) {
        free(encrypted_blob);
        return NULL;
    }

    unsigned char key[KEY_LEN] = {0};
    if (!derive(master, encrypted_blob, key)) {
        OPENSSL_cleanse(key, sizeof(key));
        free(encrypted_blob);
        return NULL;
    }

    size_t ciphertext_length = blob_length - SALT_LEN - IV_LEN;
    if (ciphertext_length > INT_MAX || ciphertext_length == SIZE_MAX || ciphertext_length % IV_LEN) {
        OPENSSL_cleanse(key, sizeof(key));
        free(encrypted_blob);
        return NULL;
    }
    unsigned char *plaintext = malloc(ciphertext_length + 1);
    EVP_CIPHER_CTX *cipher_context = EVP_CIPHER_CTX_new();
    if (!plaintext || !cipher_context) {
        OPENSSL_cleanse(key, sizeof(key));
        free(plaintext);
        free(encrypted_blob);
        EVP_CIPHER_CTX_free(cipher_context);
        return NULL;
    }

    int output_length = 0;
    int plaintext_length = 0;
    int initialized = EVP_DecryptInit_ex(cipher_context, EVP_aes_256_cbc(), NULL, key,
                                        encrypted_blob + SALT_LEN);
    OPENSSL_cleanse(key, sizeof(key));
    if (initialized != 1 ||
        EVP_DecryptUpdate(cipher_context, plaintext, &output_length,
                          encrypted_blob + SALT_LEN + IV_LEN, (int)ciphertext_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(encrypted_blob);
        OPENSSL_cleanse(plaintext, ciphertext_length + 1);
        free(plaintext);
        return NULL;
    }
    plaintext_length = output_length;
    if (EVP_DecryptFinal_ex(cipher_context, plaintext + plaintext_length, &output_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(encrypted_blob);
        OPENSSL_cleanse(plaintext, ciphertext_length + 1);
        free(plaintext);
        return NULL;
    }
    plaintext_length += output_length;
    plaintext[plaintext_length] = '\0';
    if (memchr(plaintext, '\0', (size_t)plaintext_length)) {
        OPENSSL_cleanse(plaintext, ciphertext_length + 1);
        EVP_CIPHER_CTX_free(cipher_context);
        free(encrypted_blob);
        free(plaintext);
        return NULL;
    }
    EVP_CIPHER_CTX_free(cipher_context);
    free(encrypted_blob);
    return (char *)plaintext;
}

char *aid_transport_encrypt(const char *plaintext,const char *master_key)
{
    if (!plaintext || !master_key || !*master_key) return NULL;
    char *hex = aid_crypt_to_hex(plaintext, master_key);
    if (!hex) return NULL;
    size_t wire_length = strlen(hex) + 6;
    char *wire = malloc(wire_length);
    if (!wire) { free(hex); return NULL; }
    snprintf(wire, wire_length, "AID1:%s", hex);
    free(hex);
    return wire;
}

char *aid_transport_decrypt(const char *wire,const char *master_key)
{
    if (!wire || !master_key || !*master_key) return NULL;
    if (strncmp(wire,"AID1:",5) != 0) return NULL;
    return aid_hex_to_decrypt(wire + 5, master_key);
}


