#include "heisha_noise.h"
#include <noise/protocol.h>
#include <sodium.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_random.h"
#include <pthread.h>
static pthread_once_t rng_once = PTHREAD_ONCE_INIT;
static const char *rng_name(void) { return "esp_fill_random"; }
static uint32_t rng_random(void) { return esp_random(); }
static void rng_buffer(void *buffer, size_t size) {
  esp_fill_random(buffer, size);
}
static randombytes_implementation hardware_rng = {
    .implementation_name = rng_name, .random = rng_random, .buf = rng_buffer};
static void select_rng(void) { randombytes_set_implementation(&hardware_rng); }
#endif
static int initialize(void) {
#ifdef ESP_PLATFORM
  pthread_once(&rng_once, select_rng);
#endif
  return sodium_init();
}

typedef struct {
  NoiseHandshakeState *handshake;
  NoiseCipherState *send, *receive;
  uint8_t remote[32], expected[32];
  int initiator, pairing;
} session_t;

void hn_random(uint8_t *buffer, size_t size) {
  if (initialize() < 0)
    sodium_misuse();
  randombytes_buf(buffer, size);
}
void hn_zero(void *buffer, size_t size) { sodium_memzero(buffer, size); }
int hn_keypair(uint8_t private_key[32], uint8_t public_key[32]) {
  if (initialize() < 0)
    return -1;
  NoiseDHState *dh = NULL;
  int result = noise_dhstate_new_by_name(&dh, "25519");
  if (!result)
    result = noise_dhstate_generate_keypair(dh);
  if (!result)
    result = noise_dhstate_get_keypair(dh, private_key, 32, public_key, 32);
  noise_dhstate_free(dh);
  return result ? -1 : 0;
}
int hn_public(const uint8_t private_key[32], uint8_t public_key[32]) {
  if (initialize() < 0)
    return -1;
  NoiseDHState *dh = NULL;
  int result = noise_dhstate_new_by_name(&dh, "25519");
  if (!result)
    result = noise_dhstate_set_keypair_private(dh, private_key, 32);
  if (!result)
    result = noise_dhstate_get_public_key(dh, public_key, 32);
  noise_dhstate_free(dh);
  return result ? -1 : 0;
}
void hn_free(void *opaque) {
  session_t *session = opaque;
  if (!session)
    return;
  noise_handshakestate_free(session->handshake);
  noise_cipherstate_free(session->send);
  noise_cipherstate_free(session->receive);
  hn_zero(session, sizeof(*session));
  free(session);
}
void *hn_new(int initiator, int pairing, const uint8_t private_key[32],
             const uint8_t remote_key[32], const uint8_t psk[32],
             const uint8_t sid[16]) {
  if (initialize() < 0 || !private_key || !sid || (initiator && !remote_key) ||
      (pairing && !psk))
    return NULL;
  session_t *session = calloc(1, sizeof(*session));
  if (!session)
    return NULL;
  session->initiator = initiator;
  session->pairing = pairing;
  if (remote_key)
    memcpy(session->expected, remote_key, 32);
  const char *name = pairing ? "Noise_XXpsk3_25519_ChaChaPoly_SHA256"
                             : "Noise_IK_25519_ChaChaPoly_SHA256";
  int result = noise_handshakestate_new_by_name(
      &session->handshake, name,
      initiator ? NOISE_ROLE_INITIATOR : NOISE_ROLE_RESPONDER);
  if (!result)
    result = noise_dhstate_set_keypair_private(
        noise_handshakestate_get_local_keypair_dh(session->handshake),
        private_key, 32);
  if (!result && !pairing && initiator)
    result = noise_dhstate_set_public_key(
        noise_handshakestate_get_remote_public_key_dh(session->handshake),
        remote_key, 32);
  if (!result && pairing)
    result =
        noise_handshakestate_set_pre_shared_key(session->handshake, psk, 32);
  uint8_t prologue[33] = "heisha-panel/v2/";
  prologue[15] = pairing ? 1 : 0;
  memcpy(prologue + 16, sid, 16);
  if (!result)
    result =
        noise_handshakestate_set_prologue(session->handshake, prologue, 32);
  if (!result)
    result = noise_handshakestate_start(session->handshake);
  if (result) {
    hn_free(session);
    return NULL;
  }
  return session;
}
static int finish(session_t *session) {
  NoiseDHState *remote =
      noise_handshakestate_get_remote_public_key_dh(session->handshake);
  if (noise_dhstate_has_public_key(remote)) {
    if (noise_dhstate_get_public_key(remote, session->remote, 32))
      return -1;
    if (session->initiator &&
        sodium_memcmp(session->remote, session->expected, 32))
      return -1;
  }
  if (noise_handshakestate_get_action(session->handshake) ==
      NOISE_ACTION_SPLIT) {
    if (noise_handshakestate_split(session->handshake, &session->send,
                                   &session->receive))
      return -1;
    noise_handshakestate_free(session->handshake);
    session->handshake = NULL;
  }
  return 0;
}
int hn_write(void *opaque, uint8_t *output, size_t capacity) {
  session_t *session = opaque;
  if (!session || !session->handshake)
    return -1;
  NoiseBuffer message;
  noise_buffer_set_output(message, output, capacity);
  if (noise_handshakestate_write_message(session->handshake, &message, NULL) ||
      finish(session))
    return -1;
  return (int)message.size;
}
int hn_read(void *opaque, const uint8_t *input, size_t size) {
  session_t *session = opaque;
  if (!session || !session->handshake || size > 512)
    return -1;
  uint8_t data[512];
  memcpy(data, input, size);
  NoiseBuffer message;
  noise_buffer_set_input(message, data, size);
  int result =
      noise_handshakestate_read_message(session->handshake, &message, NULL);
  hn_zero(data, sizeof(data));
  return result || finish(session) ? -1 : 0;
}
int hn_ready(void *opaque) {
  session_t *s = opaque;
  return s && s->send && s->receive;
}
int hn_remote(void *opaque, uint8_t public_key[32]) {
  session_t *s = opaque;
  if (!s)
    return -1;
  memcpy(public_key, s->remote, 32);
  return 0;
}
int hn_seal(void *opaque, uint8_t *data, size_t size, size_t capacity) {
  session_t *s = opaque;
  if (!hn_ready(s) || size > 2048 || capacity < size + 16)
    return -1;
  NoiseBuffer buffer;
  noise_buffer_set_inout(buffer, data, size, capacity);
  return noise_cipherstate_encrypt(s->send, &buffer) ? -1 : (int)buffer.size;
}
int hn_open(void *opaque, uint8_t *data, size_t size) {
  session_t *s = opaque;
  if (!hn_ready(s) || size > 2064)
    return -1;
  NoiseBuffer buffer;
  noise_buffer_set_input(buffer, data, size);
  return noise_cipherstate_decrypt(s->receive, &buffer) ? -1 : (int)buffer.size;
}
