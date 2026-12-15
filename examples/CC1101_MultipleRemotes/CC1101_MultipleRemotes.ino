// Somfy RTS gateway: ESP8266 + CC1101 driving several virtual remotes over MQTT.
//
// Command topic   Somfy-<n>            payload: Up | Down | My   (Prog needs ALLOW_PROG)
// Feedback topic  Somfy-<n>/Feedback   echoes the accepted command before sending it
// Status topic    Somfy/status         "online" / "offline" (retained, last will)
// Diagnostics     Somfy/diag           JSON every DIAG_INTERVAL_MS

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <EEPROMRollingCodeStorage.h>
#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <SomfyRemote.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy secrets.h.example to secrets.h and fill it in."
#endif

// ---- Configuration ---------------------------------------------------------

constexpr byte EMITTER_GPIO = 5;
constexpr float CC1101_FREQUENCY = 433.42;

struct RemoteConfig {
  uint32_t id;
  const char* name;
};

// Order defines the topic number: Somfy-0, Somfy-1, ...
// The rolling code of remote n lives at EEPROM address 2 * n: never reorder
// this list, only append, or the stored rolling codes no longer match.
const RemoteConfig REMOTES[] = {
  { 0x5184c8, "Tous" },
  { 0x65dc01, "Chambre Jordan" },
  { 0x25b5d5, "Chambre" },
  { 0xc6c78f, "Chambre Anne" },
  { 0x59714b, "Salon" },
  { 0x121313, "Cuisine" },
};
constexpr size_t REMOTE_COUNT = sizeof(REMOTES) / sizeof(REMOTES[0]);

constexpr uint32_t MQTT_RETRY_MS = 3000;
constexpr uint32_t RESTART_AFTER_OFFLINE_MS = 120000;
constexpr uint32_t DIAG_INTERVAL_MS = 60000;
constexpr size_t QUEUE_SIZE = 16;

const char TOPIC_PREFIX[] = "Somfy-";
const char TOPIC_STATUS[] = "Somfy/status";
const char TOPIC_DIAG[] = "Somfy/diag";

// ---- State -----------------------------------------------------------------

WiFiClient espClient;
PubSubClient client(espClient);

EEPROMRollingCodeStorage* storages[REMOTE_COUNT];
SomfyRemote* remotes[REMOTE_COUNT];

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
uint32_t mqttReconnects = 0;
uint32_t droppedJobs = 0;
uint32_t rejectedMessages = 0;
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
  if (end == digits || *end != '\0' || value >= REMOTE_COUNT) {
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

void onMessage(char* topic, byte* payload, unsigned int length) {
  size_t index;
  Command command;
  if (!parseRemoteIndex(topic, index) || !parseCommand(payload, length, command)) {
    rejectedMessages++;
    Serial.printf("Rejected message on %s (%u bytes)\n", topic, length);
    return;
  }
  if (!enqueue(index, command)) {
    droppedJobs++;
    Serial.println("Queue full: command dropped");
  }
}

void sendJob(const Job& job) {
  char feedbackTopic[24];
  snprintf(feedbackTopic, sizeof(feedbackTopic), "%s%u/Feedback", TOPIC_PREFIX, job.remote);
  client.publish(feedbackTopic, commandName(job.command));

  Serial.printf("Remote %u (%s): %s\n", job.remote, REMOTES[job.remote].name, commandName(job.command));

  // Re-initialise the CC1101 on every send: cheap, and recovers from a lost configuration.
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(CC1101_FREQUENCY);
  ELECHOUSE_cc1101.SetTx();
  remotes[job.remote]->sendCommand(job.command);
  ELECHOUSE_cc1101.setSidle();
}

// ---- Connectivity ----------------------------------------------------------

void publishDiag() {
  char json[200];
  snprintf(json, sizeof(json),
    "{\"uptime\":%lu,\"heap\":%u,\"maxblock\":%u,\"rssi\":%d,\"reconnects\":%lu,\"dropped\":%lu,\"rejected\":%lu,\"queue\":%u}",
    millis() / 1000UL, ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), WiFi.RSSI(),
    (unsigned long)mqttReconnects, (unsigned long)droppedJobs, (unsigned long)rejectedMessages,
    (unsigned)queueCount);
  client.publish(TOPIC_DIAG, json);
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
  for (size_t i = 0; i < REMOTE_COUNT; i++) {
    char topic[16];
    snprintf(topic, sizeof(topic), "%s%u", TOPIC_PREFIX, (unsigned)i);
    client.subscribe(topic);
  }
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
  Serial.printf("\nStarting Somfy gateway, %u remotes, reset: %s\n", (unsigned)REMOTE_COUNT, ESP.getResetReason().c_str());

  EEPROM.begin(2 * REMOTE_COUNT);
  for (size_t i = 0; i < REMOTE_COUNT; i++) {
    storages[i] = new EEPROMRollingCodeStorage(2 * i);
    remotes[i] = new SomfyRemote(EMITTER_GPIO, REMOTES[i].id, storages[i]);
    remotes[i]->setup();
  }

  snprintf(clientId, sizeof(clientId), "somfy-%06x", ESP.getChipId());

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(true);
  WiFi.hostname("somfy");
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
