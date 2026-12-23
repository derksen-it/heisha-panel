#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Opaque Noise-C sessions. No application cryptographic primitives. */
int hn_keypair(uint8_t private_key[32], uint8_t public_key[32]);
int hn_public(const uint8_t private_key[32], uint8_t public_key[32]);
void *hn_new(int initiator, int pairing, const uint8_t private_key[32],
             const uint8_t remote_key[32], const uint8_t psk[32],
             const uint8_t sid[16]);
void hn_free(void *session);
int hn_write(void *session, uint8_t *output, size_t capacity);
int hn_read(void *session, const uint8_t *input, size_t size);
int hn_ready(void *session);
int hn_remote(void *session, uint8_t public_key[32]);
int hn_seal(void *session, uint8_t *buffer, size_t size, size_t capacity);
int hn_open(void *session, uint8_t *buffer, size_t size);
void hn_random(uint8_t *buffer, size_t size);
void hn_zero(void *buffer, size_t size);
#ifdef __cplusplus
}
#endif
