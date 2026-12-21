// Somfy RTS gateway: ESP8266 + CC1101 driving several virtual remotes over MQTT.
//
// Command topic   Somfy-<n>            payload: Up | Down | My   (Prog needs ALLOW_PROG)
// Feedback topic  Somfy-<n>/Feedback   echoes the accepted command before sending it
// Status topic    Somfy/status         "online" / "offline" (retained, last will)
// Diagnostics     Somfy/diag           JSON every DIAG_INTERVAL_MS (health, Wi-Fi link, counters)
// Discovery       homeassistant/...    retained Home Assistant MQTT discovery of the gateway
//                                      (one "Somfy" device: status + diagnostics), see HA_DISCOVERY
//
// The remotes are configured at runtime over MQTT, no reflash needed. A slot <n>
// (0..MAX_REMOTES-1) is a topic number; it is bound to a Somfy remote id and a label.
// Nothing about the remotes is stored in the firmware: a freshly flashed ESP has no
// remote until it is provisioned (see docs/configuration.md and tools/somfy-config.sh).
//
// Configuration is authenticated, because anyone who can publish on the broker could
// otherwise rewire the remotes:
//   Somfy/config/nonce     retained one-time value, rotated after every accepted change
//   Somfy/config/<n>/set   payload "<nonce>;<body>;<hmac>", body = "<hex id>[,<label>]",
//                          or empty to clear the slot; hmac = HMAC-SHA256(CONFIG_KEY,
//                          "<n>\n<nonce>\n<body>") in hex
//   Somfy/config/result    "ok" or "error <reason>" after each attempt
//   Somfy/config/<n>       retained JSON of the current slot, published by the ESP
// The configuration is kept in the EEPROM, next to the rolling codes. The rolling code
// of slot n lives at EEPROM address 2 * n and is kept when the slot is renamed,
// cleared or given another id.

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <EEPROMRollingCodeStorage.h>
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <SomfyRemote.h>

#include "ConfigAuth.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy secrets.h.example to secrets.h and fill it in."
#endif

static_assert(sizeof(CONFIG_KEY) > 24, "CONFIG_KEY must hold at least 24 characters (see docs/configuration.md)");

// ---- Configuration ---------------------------------------------------------

constexpr byte EMITTER_GPIO = 5;
constexpr float CC1101_FREQUENCY = 433.42;

constexpr size_t MAX_REMOTES = 16;
constexpr size_t NAME_LENGTH = 24;  // label size including the terminator

struct Slot {
  uint32_t id;  // 24-bit Somfy remote id, 0 = unused slot
  char name[NAME_LENGTH];
};

// EEPROM layout: rolling codes first (2 bytes per slot), then the configuration block.
constexpr int CONFIG_ADDRESS = 2 * MAX_REMOTES;
constexpr uint32_t CONFIG_MAGIC = 0x534D4631;  // "SMF1"

struct StoredConfig {
  uint32_t magic;
  uint16_t checksum;
  uint16_t reserved;
  Slot slots[MAX_REMOTES];
};

constexpr uint32_t MQTT_RETRY_MS = 3000;
constexpr uint32_t RESTART_AFTER_OFFLINE_MS = 120000;
constexpr uint32_t DIAG_INTERVAL_MS = 60000;
constexpr size_t QUEUE_SIZE = 16;

const char TOPIC_PREFIX[] = "Somfy-";
const char TOPIC_STATUS[] = "Somfy/status";
const char TOPIC_DIAG[] = "Somfy/diag";
const char TOPIC_CONFIG_PREFIX[] = "Somfy/config/";
const char TOPIC_CONFIG_FILTER[] = "Somfy/config/+/set";
const char TOPIC_NONCE[] = "Somfy/config/nonce";
const char TOPIC_RESULT[] = "Somfy/config/result";

// Home Assistant MQTT discovery. Define HA_DISCOVERY=0 to turn it off, or
// HA_DISCOVERY_PREFIX when the discovery prefix of Home Assistant is not "homeassistant".
#ifndef HA_DISCOVERY
#define HA_DISCOVERY 1
#endif
#ifndef HA_DISCOVERY_PREFIX
#define HA_DISCOVERY_PREFIX "homeassistant"
#endif

constexpr uint32_t NONCE_LIFETIME_MS = 600000;  // rotate even when nothing changes
constexpr uint32_t AUTH_WINDOW_MS = 60000;
constexpr uint8_t AUTH_MAX_FAILURES = 5;        // per window, then configuration locks
constexpr uint32_t AUTH_LOCKOUT_MS = 60000;

// ---- State -----------------------------------------------------------------

WiFiClient espClient;
PubSubClient client(espClient);

Slot slots[MAX_REMOTES];
EEPROMRollingCodeStorage* storages[MAX_REMOTES];
SomfyRemote* remotes[MAX_REMOTES];  // null while the slot is unused
uint32_t remoteIds[MAX_REMOTES];    // id each remote object was built with
bool saveRequested = false;
uint16_t publishMask = 0;           // slots whose config must be (re)published

char nonce[17];
uint32_t nonceIssuedAt = 0;
bool publishNoncePending = false;
char resultText[40];                // pending Somfy/config/result, empty when none
uint8_t authFailures = 0;
uint32_t authWindowStart = 0;
uint32_t lockedUntil = 0;           // 0 = not locked
uint32_t authFailureTotal = 0;

struct Job {
  uint8_t remote;
  Command command;
};
Job queue[QUEUE_SIZE];
size_t queueHead = 0;
size_t queueCount = 0;

char clientId[24];
uint32_t lastMqttAttempt = 0;
uint32_t offlineSince = 0;
uint32_t lastDiag = 0;
size_t discoveryNext = SIZE_MAX;    // next discovery entity to publish, SIZE_MAX = none
uint32_t mqttReconnects = 0;
uint32_t droppedJobs = 0;
uint32_t rejectedMessages = 0;
uint32_t wifiDrops = 0;             // Wi-Fi disconnections since boot
uint8_t wifiLastReason = 0;         // reason code of the last one (0 = none yet)
WiFiEventHandler wifiDisconnectHandler;
bool otaChecked = false;
bool otaStarted = false;

// ---- Commands --------------------------------------------------------------

// Strict whitelist: anything unknown is rejected (the library would map it to "My").
bool parseCommand(const byte* payload, unsigned int length, Command& out) {
  struct Entry {
    const char* name;
    Command command;
  };
  static const Entry entries[] = {
    { "Up", Command::Up },
    { "Down", Command::Down },
    { "My", Command::My },
#ifdef ALLOW_PROG
    { "Prog", Command::Prog },
#endif
  };
  for (const Entry& entry : entries) {
    if (strlen(entry.name) == length && strncasecmp(entry.name, (const char*)payload, length) == 0) {
      out = entry.command;
      return true;
    }
  }
  return false;
}

const char* commandName(Command command) {
  switch (command) {
    case Command::My: return "My";
    case Command::Up: return "Up";
    case Command::Down: return "Down";
    case Command::Prog: return "Prog";
    default: return "Unknown";
  }
}

// Parses "Somfy-<n>" exactly; rejects Feedback topics and out-of-range numbers.
bool parseRemoteIndex(const char* topic, size_t& index) {
  const size_t prefixLength = sizeof(TOPIC_PREFIX) - 1;
  if (strncmp(topic, TOPIC_PREFIX, prefixLength) != 0) {
    return false;
  }
  const char* digits = topic + prefixLength;
  char* end = nullptr;
  const unsigned long value = strtoul(digits, &end, 10);
  if (end == digits || *end != '\0' || value >= MAX_REMOTES) {
    return false;
  }
  index = value;
  return true;
}

bool enqueue(size_t remote, Command command) {
  if (queueCount == QUEUE_SIZE) {
    return false;
  }
  queue[(queueHead + queueCount) % QUEUE_SIZE] = { (uint8_t)remote, command };
  queueCount++;
  return true;
}

bool dequeue(Job& job) {
  if (queueCount == 0) {
    return false;
  }
  job = queue[queueHead];
  queueHead = (queueHead + 1) % QUEUE_SIZE;
  queueCount--;
  return true;
}

// ---- Runtime configuration -------------------------------------------------

uint16_t slotsChecksum(const Slot* list) {
  const uint8_t* bytes = (const uint8_t*)list;
  uint16_t sum1 = 1;
  uint16_t sum2 = 0;
  for (size_t i = 0; i < sizeof(Slot) * MAX_REMOTES; i++) {
    sum1 = (sum1 + bytes[i]) % 251;
    sum2 = (sum2 + sum1) % 251;
  }
  return (sum2 << 8) | sum1;
}

void saveConfig() {
  StoredConfig stored;
  memset(&stored, 0, sizeof(stored));
  stored.magic = CONFIG_MAGIC;
  memcpy(stored.slots, slots, sizeof(slots));
  stored.checksum = slotsChecksum(stored.slots);
  EEPROM.put(CONFIG_ADDRESS, stored);
  EEPROM.commit();
}

// Loads the stored slots. An ESP with no valid stored configuration starts with every
// slot empty and waits to be provisioned over MQTT.
void loadConfig() {
  StoredConfig stored;
  EEPROM.get(CONFIG_ADDRESS, stored);
  if (stored.magic == CONFIG_MAGIC && stored.checksum == slotsChecksum(stored.slots)) {
    memcpy(slots, stored.slots, sizeof(slots));
    for (Slot& slot : slots) {
      slot.name[NAME_LENGTH - 1] = '\0';
    }
    return;
  }
  Serial.println("No stored configuration: waiting to be provisioned over MQTT");
  memset(slots, 0, sizeof(slots));
}

// Makes the SomfyRemote object of a slot match its configuration.
void applySlot(size_t index) {
  const uint32_t id = slots[index].id;
  if (remotes[index] != nullptr && remoteIds[index] == id) {
    return;
  }
  delete remotes[index];
  remotes[index] = nullptr;
  remoteIds[index] = 0;
  if (id != 0) {
    remotes[index] = new SomfyRemote(EMITTER_GPIO, id, storages[index]);
    remotes[index]->setup();
    remoteIds[index] = id;
  }
}

bool parseConfigIndex(const char* topic, size_t& index) {
  const size_t prefixLength = sizeof(TOPIC_CONFIG_PREFIX) - 1;
  if (strncmp(topic, TOPIC_CONFIG_PREFIX, prefixLength) != 0) {
    return false;
  }
  const char* digits = topic + prefixLength;
  char* end = nullptr;
  const unsigned long value = strtoul(digits, &end, 10);
  if (end == digits || strcmp(end, "/set") != 0 || value >= MAX_REMOTES) {
    return false;
  }
  index = value;
  return true;
}

bool validLabel(const char* label) {
  if (strlen(label) >= NAME_LENGTH) {
    return false;
  }
  for (const char* c = label; *c; c++) {
    if (*c < 0x20 || *c > 0x7E || *c == '"' || *c == '\\' || *c == ';') {
      return false;
    }
  }
  return true;
}

// Body: "<hex id>[,<label>]", or empty to clear the slot.
bool configureSlot(size_t index, const char* body) {
  if (body[0] == '\0') {
    memset(&slots[index], 0, sizeof(Slot));
  } else {
    char text[48];
    if (strlen(body) >= sizeof(text)) {
      return false;
    }
    strcpy(text, body);

    char* label = strchr(text, ',');
    if (label != nullptr) {
      *label++ = '\0';
      while (*label == ' ') {
        label++;
      }
    }
    char* end = nullptr;
    const unsigned long id = strtoul(text, &end, 16);
    if (end == text || *end != '\0' || id == 0 || id > 0xFFFFFFUL) {
      return false;
    }
    if (label != nullptr && !validLabel(label)) {
      return false;
    }
    for (size_t i = 0; i < MAX_REMOTES; i++) {
      if (i != index && slots[i].id == id) {
        return false;  // two slots sharing an id would fork its rolling code
      }
    }
    memset(&slots[index], 0, sizeof(Slot));
    slots[index].id = id;
    if (label != nullptr) {
      strncpy(slots[index].name, label, NAME_LENGTH - 1);
    }
  }
  applySlot(index);
  saveRequested = true;
  publishMask |= 1u << index;
  return true;
}

// ---- Configuration authentication ------------------------------------------

void setResult(const char* text) {
  snprintf(resultText, sizeof(resultText), "%s", text);
}

void newNonce() {
  snprintf(nonce, sizeof(nonce), "%08x%08x", (unsigned)ESP.random(), (unsigned)ESP.random());
  nonceIssuedAt = millis();
  publishNoncePending = true;
}

bool nonceExpired() {
  return millis() - nonceIssuedAt > NONCE_LIFETIME_MS;
}

bool configLocked(uint32_t now) {
  if (lockedUntil == 0) {
    return false;
  }
  if ((int32_t)(now - lockedUntil) >= 0) {
    lockedUntil = 0;
    return false;
  }
  return true;
}

void registerAuthFailure(uint32_t now) {
  authFailureTotal++;
  if (authFailures == 0 || now - authWindowStart > AUTH_WINDOW_MS) {
    authWindowStart = now;
    authFailures = 0;
  }
  if (++authFailures >= AUTH_MAX_FAILURES) {
    lockedUntil = now + AUTH_LOCKOUT_MS;
    if (lockedUntil == 0) {
      lockedUntil = 1;
    }
    authFailures = 0;
    Serial.println("Too many bad configuration messages: configuration locked for a minute");
  }
}

// Payload: "<nonce>;<body>;<hmac>". Returns true when the change was applied.
bool handleConfigMessage(size_t index, const byte* payload, unsigned int length) {
  const uint32_t now = millis();
  if (configLocked(now)) {
    setResult("error locked");
    return false;
  }

  char text[160];
  if (length == 0 || length >= sizeof(text)) {
    registerAuthFailure(now);
    setResult("error format");
    return false;
  }
  memcpy(text, payload, length);
  text[length] = '\0';

  char* firstSeparator = strchr(text, ';');
  char* lastSeparator = strrchr(text, ';');
  if (firstSeparator == nullptr || firstSeparator == lastSeparator) {
    registerAuthFailure(now);
    setResult("error format");
    return false;
  }
  *firstSeparator = '\0';
  *lastSeparator = '\0';
  const char* receivedNonce = text;
  const char* body = firstSeparator + 1;
  const char* mac = lastSeparator + 1;

  if (!configAuthVerify(CONFIG_KEY, index, receivedNonce, body, mac)) {
    registerAuthFailure(now);
    setResult("error auth");
    return false;
  }
  // Authentic but out of date (already used, or expired): not an attack, just retry.
  if (strcmp(receivedNonce, nonce) != 0) {
    setResult("error nonce");
    return false;
  }
  if (!configureSlot(index, body)) {
    setResult("error invalid");
    return false;
  }
  newNonce();
  setResult("ok");
  return true;
}

// Publishing happens from loop(): PubSubClient shares one buffer between
// incoming and outgoing messages, so nothing is published from the callback.
void publishSlot(size_t index) {
  char topic[32];
  snprintf(topic, sizeof(topic), "%s%u", TOPIC_CONFIG_PREFIX, (unsigned)index);
  if (slots[index].id == 0) {
    client.publish(topic, (const uint8_t*)"", 0, true);
    return;
  }
  char json[80];
  snprintf(json, sizeof(json), "{\"id\":\"0x%06lx\",\"name\":\"%s\"}", (unsigned long)slots[index].id, slots[index].name);
  client.publish(topic, json, true);
}

void onMessage(char* topic, byte* payload, unsigned int length) {
  size_t index;
  Command command;
  bool accepted = false;

  if (parseConfigIndex(topic, index)) {
    accepted = handleConfigMessage(index, payload, length);
  } else if (parseRemoteIndex(topic, index) && parseCommand(payload, length, command)) {
    accepted = true;
    if (remotes[index] == nullptr) {
      accepted = false;  // unconfigured slot
    } else if (!enqueue(index, command)) {
      droppedJobs++;
      Serial.println("Queue full: command dropped");
    }
  }
  if (!accepted) {
    rejectedMessages++;
    Serial.printf("Rejected message on %s (%u bytes)\n", topic, length);
  }
}

void sendJob(const Job& job) {
  if (remotes[job.remote] == nullptr) {
    return;  // slot cleared while the command was queued
  }
  char feedbackTopic[24];
  snprintf(feedbackTopic, sizeof(feedbackTopic), "%s%u/Feedback", TOPIC_PREFIX, job.remote);
  client.publish(feedbackTopic, commandName(job.command));

  Serial.printf("Remote %u (%s): %s\n", job.remote, slots[job.remote].name, commandName(job.command));

  // Re-initialise the CC1101 on every send: cheap, and recovers from a lost configuration.
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(CC1101_FREQUENCY);
  ELECHOUSE_cc1101.SetTx();
  remotes[job.remote]->sendCommand(job.command);
  ELECHOUSE_cc1101.setSidle();
}

// ---- Home Assistant discovery ------------------------------------------------

#if HA_DISCOVERY
// One sensor per field of Somfy/diag. The unique ids and entity ids are the ones the
// YAML package of homeassistant/ used, so history survives a move to discovery.
struct DiagEntity {
  const char* key;      // field of the diag JSON, also the suffix of the ids
  const char* name;
  const char* unit;     // may be null
  const char* deviceClass;
  const char* stateClass;
};

const DiagEntity DIAG_ENTITIES[] = {
  {"uptime", "Démarré depuis", "s", "duration", nullptr},
  {"heap", "Mémoire libre", "B", nullptr, "measurement"},
  {"maxblock", "Plus grand bloc libre", "B", nullptr, "measurement"},
  {"rssi", "Signal Wi-Fi", "dBm", "signal_strength", "measurement"},
  {"channel", "Canal Wi-Fi", nullptr, nullptr, nullptr},
  {"bssid", "Point d'accès Wi-Fi", nullptr, nullptr, nullptr},
  {"wifidrops", "Coupures Wi-Fi", nullptr, nullptr, "total_increasing"},
  {"wifireason", "Dernière raison de coupure Wi-Fi", nullptr, nullptr, nullptr},
  {"reconnects", "Reconnexions MQTT", nullptr, nullptr, "total_increasing"},
  {"dropped", "Commandes perdues", nullptr, nullptr, "total_increasing"},
  {"rejected", "Messages rejetés", nullptr, nullptr, "total_increasing"},
  {"authfail", "Tentatives de configuration refusées", nullptr, nullptr, "total_increasing"},
};
constexpr size_t DIAG_ENTITY_COUNT = sizeof(DIAG_ENTITIES) / sizeof(DIAG_ENTITIES[0]);
constexpr size_t DISCOVERY_COUNT = 1 + DIAG_ENTITY_COUNT;  // gateway status + diagnostics

// Entity 0 is the connectivity of the gateway, the others are the diagnostics.
void publishDiscovery(size_t index) {
  static char payload[640];
  char topic[96];
  char device[160];
  snprintf(device, sizeof(device),
    "{\"ids\":[\"%s\"],\"name\":\"Somfy\",\"mf\":\"Somfy RTS\",\"mdl\":\"ESP8266 + CC1101\",\"sw\":\"%s\"}",
    clientId, __DATE__);

  int length;
  if (index == 0) {
    snprintf(topic, sizeof(topic), "%s/binary_sensor/%s/status/config", HA_DISCOVERY_PREFIX, clientId);
    length = snprintf(payload, sizeof(payload),
      "{\"name\":\"Passerelle\",\"uniq_id\":\"somfy_passerelle_en_ligne\","
      "\"default_entity_id\":\"binary_sensor.somfy_passerelle\",\"stat_t\":\"%s\","
      "\"pl_on\":\"online\",\"pl_off\":\"offline\",\"dev_cla\":\"connectivity\",\"dev\":%s}",
      TOPIC_STATUS, device);
  } else {
    const DiagEntity& entity = DIAG_ENTITIES[index - 1];
    char extra[128];
    size_t used = 0;
    extra[0] = '\0';
    if (entity.unit != nullptr) {
      used += snprintf(extra + used, sizeof(extra) - used, ",\"unit_of_meas\":\"%s\"", entity.unit);
    }
    if (entity.deviceClass != nullptr) {
      used += snprintf(extra + used, sizeof(extra) - used, ",\"dev_cla\":\"%s\"", entity.deviceClass);
    }
    if (entity.stateClass != nullptr) {
      used += snprintf(extra + used, sizeof(extra) - used, ",\"stat_cla\":\"%s\"", entity.stateClass);
    }
    snprintf(topic, sizeof(topic), "%s/sensor/%s/%s/config", HA_DISCOVERY_PREFIX, clientId, entity.key);
    length = snprintf(payload, sizeof(payload),
      "{\"name\":\"%s\",\"uniq_id\":\"somfy_%s\",\"default_entity_id\":\"sensor.somfy_%s\","
      "\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.%s }}\",\"avty_t\":\"%s\"%s,"
      "\"ent_cat\":\"diagnostic\",\"dev\":%s}",
      entity.name, entity.key, entity.key, TOPIC_DIAG, entity.key, TOPIC_STATUS, extra, device);
  }
  if (length <= 0 || (size_t)length >= sizeof(payload)) {
    Serial.printf("Discovery message %u too long, skipped\n", (unsigned)index);
    return;
  }
  publishLarge(topic, payload, (size_t)length, true);
}
#endif

// ---- Connectivity ----------------------------------------------------------

// Streams the payload straight to the socket, so it may be bigger than the PubSubClient
// buffer. Retained only when asked: discovery messages are, diagnostics are not.
bool publishLarge(const char* topic, const char* payload, size_t length, bool retained) {
  if (!client.beginPublish(topic, length, retained)) {
    return false;
  }
  client.write((const uint8_t*)payload, length);
  return client.endPublish() != 0;
}

void publishDiag() {
  char json[320];
  const int length = snprintf(json, sizeof(json),
    "{\"uptime\":%lu,\"heap\":%u,\"maxblock\":%u,\"rssi\":%d,\"channel\":%d,\"bssid\":\"%s\","
    "\"wifidrops\":%lu,\"wifireason\":%u,\"reconnects\":%lu,\"dropped\":%lu,\"rejected\":%lu,"
    "\"authfail\":%lu,\"queue\":%u}",
    millis() / 1000UL, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), WiFi.RSSI(),
    WiFi.channel(), WiFi.BSSIDstr().c_str(), (unsigned long)wifiDrops, (unsigned)wifiLastReason,
    (unsigned long)mqttReconnects, (unsigned long)droppedJobs, (unsigned long)rejectedMessages,
    (unsigned long)authFailureTotal, (unsigned)queueCount);
  if (length > 0 && (size_t)length < sizeof(json)) {
    publishLarge(TOPIC_DIAG, json, (size_t)length, false);
  }
}

bool connectMqtt() {
  const char* user = MQTT_USER[0] ? MQTT_USER : nullptr;
  const char* password = MQTT_USER[0] ? MQTT_PASSWORD : nullptr;
  if (!client.connect(clientId, user, password, TOPIC_STATUS, 0, true, "offline")) {
    Serial.printf("MQTT connect failed, rc=%d\n", client.state());
    return false;
  }
  Serial.println("MQTT connected");
  mqttReconnects++;
  for (size_t i = 0; i < MAX_REMOTES; i++) {
    char topic[16];
    snprintf(topic, sizeof(topic), "%s%u", TOPIC_PREFIX, (unsigned)i);
    client.subscribe(topic);
  }
  client.subscribe(TOPIC_CONFIG_FILTER);
  publishMask = (1u << MAX_REMOTES) - 1;
#if HA_DISCOVERY
  discoveryNext = 0;
#endif
  newNonce();
  client.publish(TOPIC_STATUS, "online", true);
  publishDiag();
  return true;
}

// Never blocks: retries are paced by millis(), and a long outage restarts the chip.
void maintainConnection() {
  const uint32_t now = millis();
  const bool online = WiFi.status() == WL_CONNECTED && client.connected();

  if (online) {
    offlineSince = 0;
    return;
  }
  if (offlineSince == 0) {
    offlineSince = now ? now : 1;
  } else if (now - offlineSince > RESTART_AFTER_OFFLINE_MS) {
    Serial.println("Offline too long: restarting");
    ESP.restart();
  }
  if (WiFi.status() == WL_CONNECTED && now - lastMqttAttempt >= MQTT_RETRY_MS) {
    lastMqttAttempt = now;
    connectMqtt();
  }
}

void startOta() {
  if (OTA_PASSWORD[0] == '\0') {
    return;
  }
  ArduinoOTA.setHostname("somfy");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();
  otaStarted = true;
}

// ---- Arduino entry points --------------------------------------------------

void setup() {
  Serial.begin(115200);
  Serial.printf("\nStarting Somfy gateway, reset: %s\n", ESP.getResetReason().c_str());

  EEPROM.begin(CONFIG_ADDRESS + sizeof(StoredConfig));
  loadConfig();
  for (size_t i = 0; i < MAX_REMOTES; i++) {
    storages[i] = new EEPROMRollingCodeStorage(2 * i);
    applySlot(i);
    if (slots[i].id != 0) {
      Serial.printf("Slot %u: 0x%06lx %s\n", (unsigned)i, (unsigned long)slots[i].id, slots[i].name);
    }
  }

  newNonce();
  snprintf(clientId, sizeof(clientId), "somfy-%06x", ESP.getChipId());

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  WiFi.hostname("somfy");
  // Called by the Wi-Fi stack on every disconnection: only note it, publishing happens in loop().
  wifiDisconnectHandler = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected& event) {
    wifiDrops++;
    wifiLastReason = event.reason;
  });
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  espClient.setNoDelay(true);
  client.setServer(MQTT_SERVER, MQTT_PORT);
  client.setCallback(onMessage);
  client.setSocketTimeout(5);
  client.setKeepAlive(15);
}

void loop() {
  maintainConnection();
  client.loop();

  if (!otaChecked && WiFi.status() == WL_CONNECTED) {
    otaChecked = true;
    startOta();
  }
  if (otaStarted) {
    ArduinoOTA.handle();
  }

  if (saveRequested) {
    saveRequested = false;
    saveConfig();
  }
  if (nonceExpired()) {
    newNonce();
  }
  if (client.connected() && publishNoncePending) {
    publishNoncePending = false;
    client.publish(TOPIC_NONCE, nonce, true);
  }
  if (client.connected() && resultText[0] != '\0') {
    client.publish(TOPIC_RESULT, resultText);
    resultText[0] = '\0';
  }
  if (publishMask != 0 && client.connected()) {
    for (size_t i = 0; i < MAX_REMOTES; i++) {
      if (publishMask & (1u << i)) {
        publishSlot(i);
      }
    }
    publishMask = 0;
  }

#if HA_DISCOVERY
  // One discovery message per iteration, so a command is never kept waiting behind them.
  if (client.connected() && discoveryNext < DISCOVERY_COUNT) {
    publishDiscovery(discoveryNext++);
  }
#endif

  // One job per iteration so MQTT keeps being serviced between two (blocking) sends.
  Job job;
  if (dequeue(job)) {
    sendJob(job);
  }

  const uint32_t now = millis();
  if (client.connected() && now - lastDiag >= DIAG_INTERVAL_MS) {
    lastDiag = now;
    publishDiag();
  }
}
