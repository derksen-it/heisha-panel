#include "panel_remote.h"
#include "cJSON.h"
#include "heisha_noise.h"
#include "panel_time.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

bool panel_relay_snapshot(uint64_t now, char *out, size_t size);
enum { PAIR1 = 1, PAIR2, PAIR3, CONNECT1, CONNECT2, DATA };
typedef struct {
  bool enabled;
  char server[256], channel[65];
  uint8_t private_key[32], phones[PANEL_REMOTE_PHONES][32];
} settings_t;
typedef struct {
  void *noise;
  uint8_t sid[16], remote[32], output[512];
  size_t output_size;
  unsigned output_type, expect;
  int phone;
  bool pairing, ready_sent, pending;
  uint64_t deadline, received, next_send, invitation_id;
} peer_t;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static settings_t settings;
static bool loaded, connected;
#define REMOTE_PEERS (PANEL_REMOTE_PHONES + 1)
/* One bounded handshake slot lets a known phone replace a lost connection. */
static peer_t peers[REMOTE_PEERS];
static uint8_t invitation[32], ticket[16];
static uint64_t invitation_until, invitation_id;
static const char hex[] = "0123456789abcdef";
static bool nonzero(const uint8_t *key) {
  uint8_t value = 0;
  for (int i = 0; i < 32; ++i)
    value |= key[i];
  return value != 0;
}
static void encode(const uint8_t *data, size_t size, char *out) {
  for (size_t i = 0; i < size; ++i) {
    out[2 * i] = hex[data[i] >> 4];
    out[2 * i + 1] = hex[data[i] & 15];
  }
  out[2 * size] = 0;
}
static bool decode(const char *text, uint8_t *data, size_t size) {
  if (!text || strlen(text) != size * 2)
    return false;
  for (size_t i = 0; i < size; ++i) {
    const char *a = strchr(hex, text[2 * i]), *b = strchr(hex, text[2 * i + 1]);
    if (!a || !b)
      return false;
    data[i] = (uint8_t)((a - hex) * 16 + b - hex);
  }
  return true;
}
static bool server_valid(const char *server) {
  if (!server || strncmp(server, "wss://", 6) || strlen(server) < 7 ||
      strlen(server) > 255)
    return false;
  const char *host = server + 6, *colon = strchr(host, ':');
  size_t length = colon ? (size_t)(colon - host) : strlen(host);
  if (!length ||
      strspn(
          host,
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") !=
          length)
    return false;
  if (colon) {
    unsigned port = 0;
    for (const char *p = colon + 1; *p; ++p) {
      if (*p < '0' || *p > '9' || port > 6553)
        return false;
      port = port * 10 + (unsigned)(*p - '0');
    }
    if (!port || port > 65535)
      return false;
  }
  return true;
}
static void clear_peer(peer_t *peer) {
  hn_free(peer->noise);
  hn_zero(peer, sizeof(*peer));
}
static void clear_all(void) {
  for (int i = 0; i < REMOTE_PEERS; ++i)
    clear_peer(&peers[i]);
}
static void cancel_invitation(void) {
  invitation_until = 0;
  hn_zero(invitation, sizeof(invitation));
  hn_zero(ticket, sizeof(ticket));
}
static bool needs_connection(void) {
  if (!loaded || !settings.enabled)
    return false;
  uint64_t now = panel_now_ms();
  if (invitation_until && now >= invitation_until)
    cancel_invitation();
  if (invitation_until)
    return true;
  for (int i = 0; i < PANEL_REMOTE_PHONES; ++i)
    if (nonzero(settings.phones[i]))
      return true;
  for (int i = 0; i < REMOTE_PEERS; ++i)
    if (peers[i].pending && now < peers[i].deadline)
      return true;
  return false;
}
bool panel_remote_start_if_needed(void) {
  pthread_mutex_lock(&mutex);
  bool needed = needs_connection();
  pthread_mutex_unlock(&mutex);
  return !needed || panel_remote_platform_start();
}
static bool save(void) {
  char json[1536], key[65];
  cJSON *root = cJSON_CreateObject();
  if (!root)
    return false;
  encode(settings.private_key, 32, key);
  bool ok = cJSON_AddNumberToObject(root, "version", 2) &&
            cJSON_AddBoolToObject(root, "enabled", settings.enabled) &&
            cJSON_AddStringToObject(root, "server", settings.server) &&
            cJSON_AddStringToObject(root, "channel", settings.channel) &&
            cJSON_AddStringToObject(root, "private", key);
  for (int i = 0; i < PANEL_REMOTE_PHONES && ok; ++i) {
    char name[8];
    snprintf(name, sizeof(name), "phone%d", i + 1);
    encode(settings.phones[i], 32, key);
    ok = cJSON_AddStringToObject(root, name, key) != NULL;
  }
  ok = ok && cJSON_PrintPreallocated(root, json, sizeof(json), false);
  cJSON_Delete(root);
  if (ok)
    ok = panel_settings_relay_save(json);
  hn_zero(json, sizeof(json));
  hn_zero(key, sizeof(key));
  return ok;
}
void panel_remote_init(void) {
  pthread_mutex_lock(&mutex);
  char json[1536];
  if (panel_settings_relay_load(json, sizeof(json)) && json[0]) {
    cJSON *root = cJSON_Parse(json);
    cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version"),
          *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled"),
          *server = cJSON_GetObjectItemCaseSensitive(root, "server"),
          *channel = cJSON_GetObjectItemCaseSensitive(root, "channel"),
          *key = cJSON_GetObjectItemCaseSensitive(root, "private");
    loaded = cJSON_IsNumber(version) && version->valuedouble == 2 &&
             cJSON_IsBool(enabled) && cJSON_IsString(server) &&
             server_valid(server->valuestring) && cJSON_IsString(channel) &&
             strlen(channel->valuestring) == 64 &&
             strspn(channel->valuestring, hex) == 64 && cJSON_IsString(key) &&
             decode(key->valuestring, settings.private_key, 32) &&
             nonzero(settings.private_key);
    if (loaded) {
      strcpy(settings.server, server->valuestring);
      strcpy(settings.channel, channel->valuestring);
      settings.enabled = cJSON_IsTrue(enabled);
    }
    for (int i = 0; i < PANEL_REMOTE_PHONES && loaded; ++i) {
      char name[8];
      snprintf(name, sizeof(name), "phone%d", i + 1);
      cJSON *p = cJSON_GetObjectItemCaseSensitive(root, name);
      loaded =
          cJSON_IsString(p) && decode(p->valuestring, settings.phones[i], 32);
    }
    cJSON_Delete(root);
    if (!loaded) {
      hn_zero(&settings, sizeof(settings));
      fprintf(stderr, "Remote access configuration invalid; disabled\n");
    }
  }
  hn_zero(json, sizeof(json));
  pthread_mutex_unlock(&mutex);
}
bool panel_remote_enable(const char *server) {
  if (!server_valid(server)) {
    fprintf(stderr, "Remote access: invalid WSS server\n");
    return false;
  }
  pthread_mutex_lock(&mutex);
  if (loaded && settings.enabled && !strcmp(server, settings.server)) {
    pthread_mutex_unlock(&mutex);
    return panel_remote_start_if_needed();
  }
  settings_t before = settings;
  if (!loaded) {
    uint8_t public_key[32], channel[32];
    if (hn_keypair(settings.private_key, public_key)) {
      fprintf(stderr, "Remote access: device identity initialization failed\n");
      pthread_mutex_unlock(&mutex);
      return false;
    }
    hn_random(channel, 32);
    encode(channel, 32, settings.channel);
    hn_zero(channel, 32);
  }
  strcpy(settings.server, server);
  settings.enabled = true;
  bool ok = save();
  if (ok) {
    loaded = true;
    cancel_invitation();
    clear_all();
  } else
    settings = before;
  hn_zero(&before, sizeof(before));
  pthread_mutex_unlock(&mutex);
  if (!ok) {
    fprintf(stderr, "Remote access: cannot save private configuration\n");
    return false;
  }
  return panel_remote_start_if_needed();
}
bool panel_remote_disable(void) {
  pthread_mutex_lock(&mutex);
  if (!settings.enabled) {
    pthread_mutex_unlock(&mutex);
    return true;
  }
  settings.enabled = false;
  if (!save()) {
    settings.enabled = true;
    fprintf(stderr, "Remote access disable could not be saved\n");
  } else {
    clear_all();
    cancel_invitation();
  }
  bool disabled = !settings.enabled;
  pthread_mutex_unlock(&mutex);
  return disabled;
}
bool panel_remote_pair(char *qr, size_t capacity) {
  pthread_mutex_lock(&mutex);
  int count = 0;
  for (int i = 0; i < PANEL_REMOTE_PHONES; ++i)
    count += nonzero(settings.phones[i]);
  bool ok = settings.enabled && count < PANEL_REMOTE_PHONES;
  for (int i = 0; i < REMOTE_PEERS; ++i)
    if (peers[i].pending && panel_now_ms() < peers[i].deadline)
      ok = false;
  if (ok) {
    ++invitation_id;
    hn_random(invitation, 32);
    hn_random(ticket, 16);
    invitation_until = panel_now_ms() + 300000;
    uint8_t public_key[32] = {0};
    char pub[65], secret[65], id[33];
    ok = !hn_public(settings.private_key, public_key);
    encode(public_key, 32, pub);
    encode(invitation, 32, secret);
    encode(ticket, 16, id);
    cJSON *root = cJSON_CreateObject();
    ok = ok && root && cJSON_AddNumberToObject(root, "v", 2) &&
         cJSON_AddStringToObject(root, "server", settings.server) &&
         cJSON_AddStringToObject(root, "channel", settings.channel) &&
         cJSON_AddStringToObject(root, "key", pub) &&
         cJSON_AddStringToObject(root, "ticket", id) &&
         cJSON_AddStringToObject(root, "secret", secret) &&
         cJSON_AddNumberToObject(root, "expires", (double)time(NULL) + 300) &&
         cJSON_PrintPreallocated(root, qr, (int)capacity, false);
    cJSON_Delete(root);
    hn_zero(secret, sizeof(secret));
  }
  if (!ok) {
    cancel_invitation();
    if (capacity)
      qr[0] = 0;
  }
  pthread_mutex_unlock(&mutex);
  if (ok && !panel_remote_platform_start()) {
    pthread_mutex_lock(&mutex);
    cancel_invitation();
    pthread_mutex_unlock(&mutex);
    hn_zero(qr, capacity);
    return false;
  }
  return ok;
}
bool panel_remote_approve(unsigned phone) {
  if (phone >= PANEL_REMOTE_PHONES)
    return false;
  pthread_mutex_lock(&mutex);
  bool ok = false;
  for (int i = 0; i < REMOTE_PEERS; ++i) {
    peer_t *p = &peers[i];
    if (p->noise && p->pending && p->phone == (int)phone &&
        panel_now_ms() < p->deadline) {
      memcpy(settings.phones[phone], p->remote, 32);
      ok = save();
      if (ok) {
        p->pending = false;
        p->deadline = panel_now_ms() + 15000;
        p->received = panel_now_ms();
      } else
        hn_zero(settings.phones[phone], 32);
      break;
    }
  }
  pthread_mutex_unlock(&mutex);
  return ok;
}
bool panel_remote_remove(unsigned phone) {
  if (phone >= PANEL_REMOTE_PHONES)
    return false;
  pthread_mutex_lock(&mutex);
  if (!nonzero(settings.phones[phone])) {
    pthread_mutex_unlock(&mutex);
    return false;
  }
  uint8_t key[32];
  memcpy(key, settings.phones[phone], 32);
  hn_zero(settings.phones[phone], 32);
  bool ok = save();
  if (!ok)
    memcpy(settings.phones[phone], key, 32);
  else
    for (int i = 0; i < REMOTE_PEERS; ++i)
      if (peers[i].phone == (int)phone)
        clear_peer(&peers[i]);
  hn_zero(key, 32);
  pthread_mutex_unlock(&mutex);
  return ok;
}
void panel_remote_view(panel_remote_view_t *view) {
  pthread_mutex_lock(&mutex);
  memset(view, 0, sizeof(*view));
  view->enabled = settings.enabled;
  view->active = needs_connection();
  view->connected = connected && view->active;
  strcpy(view->server, settings.server);
  for (int i = 0; i < PANEL_REMOTE_PHONES; ++i)
    view->paired[i] = nonzero(settings.phones[i]);
  for (int i = 0; i < REMOTE_PEERS; ++i) {
    peer_t *p = &peers[i];
    if (p->noise) {
      if (p->pending && p->phone >= 0 && panel_now_ms() < p->deadline)
        view->pending[p->phone] = true;
      else if (p->ready_sent)
        ++view->sessions;
    }
  }
  pthread_mutex_unlock(&mutex);
}
bool panel_remote_endpoint(char *url, size_t capacity) {
  pthread_mutex_lock(&mutex);
  bool ok = needs_connection();
  if (ok) {
    int n = snprintf(url, capacity, "%s/%s", settings.server, settings.channel);
    ok = n > 0 && (size_t)n < capacity;
  }
  pthread_mutex_unlock(&mutex);
  return ok;
}
void panel_remote_connected(bool online) {
  pthread_mutex_lock(&mutex);
  connected = online;
  if (!online)
    clear_all();
  pthread_mutex_unlock(&mutex);
}
static int phone_for(const uint8_t *key) {
  for (int i = 0; i < PANEL_REMOTE_PHONES; ++i)
    if (nonzero(settings.phones[i]) && !memcmp(key, settings.phones[i], 32))
      return i;
  return -1;
}
void panel_remote_receive(const uint8_t *packet, size_t size) {
  if (size < 20 || size > PANEL_REMOTE_PACKET || memcmp(packet, "HP\2", 3))
    return;
  unsigned type = packet[3];
  const uint8_t *sid = packet + 4, *message = packet + 20;
  size_t length = size - 20;
  pthread_mutex_lock(&mutex);
  if (!needs_connection()) {
    pthread_mutex_unlock(&mutex);
    return;
  }
  uint64_t now = panel_now_ms();
  peer_t *peer = NULL;
  for (int i = 0; i < REMOTE_PEERS; ++i)
    if (peers[i].noise && !memcmp(peers[i].sid, sid, 16)) {
      peer = &peers[i];
      break;
    }
  if (type == PAIR1 || type == CONNECT1) {
    if (peer)
      goto done;
    if (type == PAIR1 &&
        (now >= invitation_until || length < 16 || memcmp(message, ticket, 16)))
      goto done;
    for (int i = 0; i < REMOTE_PEERS; ++i)
      if (!peers[i].noise) {
        peer = &peers[i];
        break;
      }
    if (!peer)
      goto done;
    peer->pairing = type == PAIR1;
    peer->phone = -1;
    peer->invitation_id = invitation_id;
    memcpy(peer->sid, sid, 16);
    peer->deadline = now + 15000;
    peer->noise = hn_new(0, peer->pairing, settings.private_key, NULL,
                         peer->pairing ? invitation : NULL, sid);
    if (!peer->noise)
      goto failed;
    if (peer->pairing) {
      message += 16;
      length -= 16;
    }
    if (hn_read(peer->noise, message, length))
      goto failed;
    if (!peer->pairing) {
      hn_remote(peer->noise, peer->remote);
      peer->phone = phone_for(peer->remote);
      if (peer->phone < 0)
        goto failed;
      for (int i = 0; i < REMOTE_PEERS; ++i)
        if (&peers[i] != peer && peers[i].noise &&
            peers[i].phone == peer->phone)
          clear_peer(&peers[i]);
    }
    int n = hn_write(peer->noise, peer->output, sizeof(peer->output));
    if (n < 0)
      goto failed;
    peer->output_size = (size_t)n;
    peer->output_type = peer->pairing ? PAIR2 : CONNECT2;
    peer->expect = peer->pairing ? PAIR3 : DATA;
    peer->received = now;
  } else if (peer && type == PAIR3 && peer->expect == PAIR3 &&
             now < peer->deadline && now < invitation_until &&
             peer->invitation_id == invitation_id) {
    if (hn_read(peer->noise, message, length) || !hn_ready(peer->noise))
      goto failed;
    hn_remote(peer->noise, peer->remote);
    if (phone_for(peer->remote) >= 0)
      goto failed;
    for (int i = 0; i < PANEL_REMOTE_PHONES; ++i) {
      bool occupied = nonzero(settings.phones[i]);
      for (int j = 0; j < REMOTE_PEERS; ++j)
        if (&peers[j] != peer && peers[j].noise && peers[j].phone == i)
          occupied = true;
      if (!occupied) {
        peer->phone = i;
        break;
      }
    }
    if (peer->phone < 0)
      goto failed;
    peer->pending = true;
    peer->expect = DATA;
    peer->deadline = now + 60000;
    cancel_invitation();
    fprintf(stderr, "Remote access: phone %d awaiting local approval\n",
            peer->phone + 1);
  } else if (peer && type == DATA && peer->expect == DATA && peer->ready_sent) {
    uint8_t data[2064];
    if (length > sizeof(data))
      goto failed;
    memcpy(data, message, length);
    int n = hn_open(peer->noise, data, length);
    bool ping = n == 4 && !memcmp(data, "ping", 4);
    hn_zero(data, sizeof(data));
    if (!ping)
      goto failed;
    peer->received = now;
  }
  goto done;
failed:
  if (peer)
    clear_peer(peer);
done:
  pthread_mutex_unlock(&mutex);
}
size_t panel_remote_next(uint8_t *packet, size_t capacity) {
  if (capacity < PANEL_REMOTE_PACKET)
    return 0;
  pthread_mutex_lock(&mutex);
  size_t size = 0;
  uint64_t now = panel_now_ms();
  for (int i = 0; i < REMOTE_PEERS; ++i) {
    peer_t *p = &peers[i];
    if (!p->noise)
      continue;
    if ((!p->ready_sent && now > p->deadline) ||
        (p->ready_sent && now - p->received > 35000)) {
      clear_peer(p);
      continue;
    }
    unsigned type = p->output_type;
    if (p->output_size) {
      size = p->output_size;
      memcpy(packet + 20, p->output, size);
      hn_zero(p->output, sizeof(p->output));
      p->output_size = 0;
    } else if (hn_ready(p->noise) && !p->pending && p->phone >= 0 &&
               nonzero(settings.phones[p->phone])) {
      if (p->ready_sent && now < p->next_send)
        continue;
      char *data = (char *)packet + 20;
      if (!p->ready_sent) {
        memcpy(data, "ready", 5);
        size = 5;
      } else {
        if (!panel_relay_snapshot(now, data, 2048))
          continue;
        size = strlen(data);
      }
      int n = hn_seal(p->noise, packet + 20, size, capacity - 20);
      if (n < 0) {
        clear_peer(p);
        continue;
      }
      size = (size_t)n;
      type = DATA;
      p->ready_sent = true;
      p->next_send = now + 2000;
    } else
      continue;
    memcpy(packet, "HP\2", 3);
    packet[3] = (uint8_t)type;
    memcpy(packet + 4, p->sid, 16);
    size += 20;
    break;
  }
  pthread_mutex_unlock(&mutex);
  return size;
}
