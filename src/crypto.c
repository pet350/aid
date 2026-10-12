// Part of aid the Artificial intelligence Daemon
// cxrypto.c
// functions encrypting / decrypting data
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <openssl/evp.h>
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

static int hexval(char c) { 
    if (c >= '0' && c <= '9') {
        return c-'0'; 
    }

    if (c >= 'a' && c <= 'f') {
       return c-'a'+10; 
    }

    if (c >= 'A' && c <= 'F') {
       return c-'A'+10;
    }

    return -1;
}

static unsigned char *hex_decode(const char *s,size_t *n) {
    size_t l=strlen(s); 
    if (l%2) {
       return NULL;
    }

    unsigned char *p = malloc(l/2 ? l/2 : 1);
    if (!p) return NULL;
    for (size_t i =0; i < l/2; i++) {
        int a = hexval(s[i*2]);
	int b = hexval(s[i*2+1]);
	if (a < 0 || b < 0) {
            free(p);
            return NULL;
        }

       p[i] = (a << 4) | b;
    }

    *n=l/2;
    return p;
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
    unsigned char salt[SALT_LEN], iv[IV_LEN], key[KEY_LEN];
    size_t plaintext_length = strlen(plaintext);
    if (plaintext_length > INT_MAX || plaintext_length > SIZE_MAX - EVP_MAX_BLOCK_LENGTH) return NULL;
    if (RAND_bytes(salt, SALT_LEN) != 1 || RAND_bytes(iv, IV_LEN) != 1 || !derive(master, salt, key)) return NULL;

    EVP_CIPHER_CTX *cipher_context = EVP_CIPHER_CTX_new();
    if (!cipher_context) return NULL;
    unsigned char *ciphertext = malloc(plaintext_length + EVP_MAX_BLOCK_LENGTH);
    if (!ciphertext) { EVP_CIPHER_CTX_free(cipher_context); return NULL; }

    int output_length = 0;
    int ciphertext_length = 0;
    if (EVP_EncryptInit_ex(cipher_context, EVP_aes_256_cbc(), NULL, key, iv) != 1 ||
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
    if (!hex || !master || !*hex) return strdup("");

    size_t blob_length = 0;
    unsigned char *encrypted_blob = hex_decode(hex, &blob_length);
    if (!encrypted_blob || blob_length <= SALT_LEN + IV_LEN) {
        free(encrypted_blob);
        return NULL;
    }

    unsigned char key[KEY_LEN];
    if (!derive(master, encrypted_blob, key)) {
        free(encrypted_blob);
        return NULL;
    }

    size_t ciphertext_length = blob_length - SALT_LEN - IV_LEN;
    if (ciphertext_length > INT_MAX || ciphertext_length == SIZE_MAX) {
        free(encrypted_blob);
        return NULL;
    }
    unsigned char *plaintext = malloc(ciphertext_length + 1);
    EVP_CIPHER_CTX *cipher_context = EVP_CIPHER_CTX_new();
    if (!plaintext || !cipher_context) {
        free(plaintext);
        free(encrypted_blob);
        EVP_CIPHER_CTX_free(cipher_context);
        return NULL;
    }

    int output_length = 0;
    int plaintext_length = 0;
    if (EVP_DecryptInit_ex(cipher_context, EVP_aes_256_cbc(), NULL, key,
                           encrypted_blob + SALT_LEN) != 1 ||
        EVP_DecryptUpdate(cipher_context, plaintext, &output_length,
                          encrypted_blob + SALT_LEN + IV_LEN, (int)ciphertext_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(encrypted_blob);
        free(plaintext);
        return NULL;
    }
    plaintext_length = output_length;
    if (EVP_DecryptFinal_ex(cipher_context, plaintext + plaintext_length, &output_length) != 1) {
        EVP_CIPHER_CTX_free(cipher_context);
        free(encrypted_blob);
        free(plaintext);
        return NULL;
    }
    plaintext_length += output_length;
    plaintext[plaintext_length] = '\0';
    EVP_CIPHER_CTX_free(cipher_context);
    free(encrypted_blob);
    return (char *)plaintext;
}

char *aid_transport_encrypt(const char *plaintext,const char *master_key)
{
    if (!plaintext || !master_key || !*master_key) return NULL;
    char *hex = aid_crypt_to_hex(plaintext, master_key);
    if (!hex) return NULL;
    size_t n = strlen(hex) + 6;
    char *wire = malloc(n);
    if (!wire) { free(hex); return NULL; }
    snprintf(wire, n, "AID1:%s", hex);
    free(hex);
    return wire;
}

char *aid_transport_decrypt(const char *wire,const char *master_key)
{
    if (!wire || !master_key || !*master_key) return NULL;
    if (strncmp(wire,"AID1:",5) != 0) return NULL;
    return aid_hex_to_decrypt(wire + 5, master_key);
}


#define PASSWORD_ITERATIONS 100000
#define PASSWORD_SALT_LEN 16
#define PASSWORD_HASH_LEN 32

char *aid_password_hash(const char *password)
{
    if (!password) return NULL;
    unsigned char salt[PASSWORD_SALT_LEN];
    unsigned char digest[PASSWORD_HASH_LEN];
    if (RAND_bytes(salt, sizeof(salt)) != 1) return NULL;
    if (PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt, sizeof(salt),
                          PASSWORD_ITERATIONS, EVP_sha256(), sizeof(digest), digest) != 1) return NULL;
    char salt_hex[PASSWORD_SALT_LEN * 2 + 1];
    char digest_hex[PASSWORD_HASH_LEN * 2 + 1];
    hex_encode(salt, sizeof(salt), salt_hex);
    hex_encode(digest, sizeof(digest), digest_hex);
    size_t length = strlen("pbkdf2-sha256$100000$$") + strlen(salt_hex) + strlen(digest_hex) + 1;
    char *result = malloc(length);
    if (!result) return NULL;
    snprintf(result, length, "pbkdf2-sha256$%d$%s$%s", PASSWORD_ITERATIONS, salt_hex, digest_hex);
    return result;
}

int aid_password_verify(const char *password, const char *stored_hash)
{
    if (!password || !stored_hash) return 0;
    char *copy = strdup(stored_hash);
    if (!copy) return 0;
    char *save = NULL;
    char *algorithm = strtok_r(copy, "$", &save);
    char *iterations_text = strtok_r(NULL, "$", &save);
    char *salt_hex = strtok_r(NULL, "$", &save);
    char *digest_hex = strtok_r(NULL, "$", &save);
    int valid = 0;
    if (algorithm && iterations_text && salt_hex && digest_hex &&
        strcmp(algorithm, "pbkdf2-sha256") == 0) {
        char *end = NULL;
        long iterations = strtol(iterations_text, &end, 10);
        size_t salt_len = 0, expected_len = 0;
        unsigned char *salt = hex_decode(salt_hex, &salt_len);
        unsigned char *expected = hex_decode(digest_hex, &expected_len);
        if (end && *end == '\0' && iterations > 0 && iterations <= 10000000 &&
            salt && expected && expected_len == PASSWORD_HASH_LEN) {
            unsigned char actual[PASSWORD_HASH_LEN];
            if (PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt, (int)salt_len,
                                  (int)iterations, EVP_sha256(), sizeof(actual), actual) == 1) {
                unsigned char difference = 0;
                for (size_t index = 0; index < sizeof(actual); index++)
                    difference |= actual[index] ^ expected[index];
                valid = (difference == 0);
            }
        }
        free(salt);
        free(expected);
    }
    free(copy);
    return valid;
}
