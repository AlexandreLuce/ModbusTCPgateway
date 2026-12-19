// Passerelle Modbus TCP -> Modbus RTU pour Wemos D1 mini Pro (ESP8266) ou Waveshare ESP32-S3-ETH
// D1 mini Pro : RTU sur SoftwareSerial, RX = D6 (GPIO12), TX = D5 (GPIO14)
// ESP32-S3-ETH : RTU sur l'UART 1 (RX = GPIO16, TX = GPIO17 par défaut), Ethernet W5500 prioritaire sur le Wi-Fi
//
// Configuration, état des équipements RS485, registres et mise à jour OTA : page web http://<ip>/
// (utilisateur admin). Si le Wi-Fi est absent ou perdu pendant 2 min, un AP de secours "ModbusGW-XXXXXX"
// s'ouvre (mot de passe = mot de passe admin, par défaut "modbus1234") -> http://192.168.4.1/
// Valeurs par défaut : voir config.cpp. Logique de la passerelle : gateway.cpp

#include <Arduino.h>

#include "config.h"
#include "netmgr.h"
#include "web.h"
#include "gateway.h"
#include "clock.h"
#include "board.h"

// ---------- Mode sans échec ----------
// Une fois installée, la passerelle n'est accessible que par le Wi-Fi : si un firmware plante en boucle,
// il faut pouvoir en réinstaller un autre. Après CRASH_LIMIT redémarrages consécutifs sur plantage,
// la passerelle démarre sans la partie Modbus, avec une page réduite qui permet l'OTA.
// Le compteur est en mémoire RTC (conservé lors d'un redémarrage, effacé à la coupure d'alimentation).

static const uint32_t RTC_MAGIC    = 0x4D425332;  // "MBS2"
static const uint32_t CRASH_LIMIT  = 3;
static const uint32_t STABLE_AFTER = 120;         // Fonctionnement normal pendant 2 min : compteur remis à zéro (s)

// Cause d'un redémarrage voulu par le firmware, notée avant ESP.restart() et affichée au démarrage suivant
enum RestartCause : uint32_t { RC_NONE = 0, RC_LOW_MEMORY };

struct RtcBoot {
  uint32_t magic;
  uint32_t crashes;
  uint32_t cause;
};

static bool safeMode = false;
static bool stable = false;
static char bootInfo[96];

#if defined(ESP32)
// Mémoire RTC non initialisée au démarrage : son contenu après une mise sous tension est quelconque (RTC_MAGIC le repère)
static RTC_NOINIT_ATTR RtcBoot rtcBoot;
static void rtcWrite(uint32_t crashes, uint32_t cause) { rtcBoot = {RTC_MAGIC, crashes, cause}; }
static void rtcRead(RtcBoot& r) { r = rtcBoot; }
#else
// Les 128 premiers octets de la mémoire RTC utilisateur (blocs 0 à 31) contiennent la commande de copie
// laissée par l'OTA au chargeur de démarrage (eboot) : ne pas y écrire, sinon une mise à jour peut être ignorée
static const uint32_t RTC_OFFSET = 32;
static void rtcWrite(uint32_t crashes, uint32_t cause) {
  RtcBoot r = {RTC_MAGIC, crashes, cause};
  ESP.rtcUserMemoryWrite(RTC_OFFSET, (uint32_t*)&r, sizeof(r));
}
static void rtcRead(RtcBoot& r) { ESP.rtcUserMemoryRead(RTC_OFFSET, (uint32_t*)&r, sizeof(r)); }
#endif

static void bootGuard() {
  RtcBoot r;
  rtcRead(r);
  if (r.magic != RTC_MAGIC) r.crashes = r.cause = 0;
  const char* soft = r.cause == RC_LOW_MEMORY ? "redémarrage automatique (mémoire insuffisante)"
                                              : "redémarrage demandé (page, OTA)";
  const char* what;
  const char* detail = "";
#if defined(ESP32)
  const esp_reset_reason_t reason = esp_reset_reason();
  const bool crashed = reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
  switch (reason) {
    case ESP_RST_POWERON:   what = "mise sous tension"; break;
    case ESP_RST_EXT:       what = "bouton reset"; break;
    case ESP_RST_DEEPSLEEP: what = "réveil"; break;
    case ESP_RST_SW:        what = soft; break;
    case ESP_RST_BROWNOUT:  what = "baisse de tension de l'alimentation"; break;
    case ESP_RST_USB:       what = "redémarrage par l'USB"; break;
    case ESP_RST_PANIC:     what = "plantage"; detail = "exception"; break;
    case ESP_RST_INT_WDT:   what = "plantage"; detail = "chien de garde des interruptions"; break;
    case ESP_RST_TASK_WDT:  what = "plantage"; detail = "chien de garde des tâches"; break;
    case ESP_RST_WDT:       what = "plantage"; detail = "chien de garde"; break;
    default:                what = "cause inconnue"; break;
  }
#else
  const uint32_t reason = ESP.getResetInfoPtr()->reason;
  const bool crashed = reason == REASON_EXCEPTION_RST || reason == REASON_SOFT_WDT_RST || reason == REASON_WDT_RST;
  String why;
  switch (reason) {
    case REASON_DEFAULT_RST:      what = "mise sous tension"; break;
    case REASON_EXT_SYS_RST:      what = "bouton reset"; break;
    case REASON_DEEP_SLEEP_AWAKE: what = "réveil"; break;
    case REASON_SOFT_RESTART:     what = soft; break;
    default:                      what = "plantage"; why = ESP.getResetReason(); detail = why.c_str(); break;   // Exception ou chien de garde
  }
#endif
  r.crashes = crashed ? r.crashes + 1 : 0;
  safeMode = r.crashes >= CRASH_LIMIT;
  if (crashed) snprintf(bootInfo, sizeof(bootInfo), "%s (%s, n°%u)", what, detail, (unsigned)r.crashes);
  else strlcpy(bootInfo, what, sizeof(bootInfo));
  rtcWrite(r.crashes, RC_NONE);

  Serial.printf_P(PSTR("Démarrage : %s"), bootInfo);
  if (safeMode) Serial.print(F(" -> MODE SANS ÉCHEC (Modbus désactivé)"));
  Serial.println();
}

// ---------- Filet de sécurité mémoire ----------
// Sur des mois de fonctionnement, la mémoire peut se fragmenter (allocations du Wi-Fi, des pages et des
// trames). Si le plus grand bloc libre reste sous LOW_BLOCK pendant LOW_FOR secondes d'affilée, la passerelle
// redémarre proprement (quelques secondes d'interruption) plutôt que de finir par ne plus répondre.
// En temps normal le plus grand bloc libre fait ~21 Ko sur l'ESP8266, bien plus sur l'ESP32 : ce seuil ne se déclenche pas.

static const uint32_t LOW_BLOCK = 4096;   // octets
static const uint32_t LOW_FOR   = 300;    // s

static void memoryGuard() {
  static uint32_t lastCheck = 0, lowSince = 0;
  static bool low = false;
  const uint32_t t = uptimeSec();
  if (t == lastCheck) return;              // Une vérification par seconde
  lastCheck = t;
  if (boardMaxBlock() >= LOW_BLOCK) { low = false; return; }
  if (!low) { low = true; lowSince = t; return; }
  if (t - lowSince >= LOW_FOR) {
    Serial.println(F("Mémoire insuffisante depuis 5 min : redémarrage"));
    rtcWrite(0, RC_LOW_MEMORY);
    delay(100);
    ESP.restart();
  }
}

void setup() {
  Serial.begin(115200);
#if defined(ESP32) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);        // Port USB non ouvert par un ordinateur : les messages sont perdus sans attendre
#endif
  Serial.println();
  Serial.println(F("Passerelle Modbus v" FW_VERSION " pour " BOARD_NAME " (" __DATE__ " " __TIME__ ")"));
  bootGuard();

  if (!configLoad()) {
    Serial.println(F("Pas de configuration en flash : valeurs par défaut"));
  }

  netBegin();                      // Ethernet (ESP32-S3-ETH), Wi-Fi, AP de secours
  webBegin(safeMode, bootInfo);    // Page de configuration (port 80)
  if (!safeMode) gatewayBegin();   // Modbus TCP (port 502) -> Modbus RTU
}

void loop() {
  netLoop();
  if (!safeMode) gatewayLoop();
  webLoop();
  memoryGuard();
  if (!stable && millis() / 1000 >= STABLE_AFTER) {   // Temps réel (sans décalage de test)
    stable = true;
    rtcWrite(0, RC_NONE);
  }
}
