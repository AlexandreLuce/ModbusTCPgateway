// Passerelle Modbus TCP -> Modbus RTU pour Wemos D1 mini Pro (ESP8266)
// RTU sur SoftwareSerial : RX = D6 (GPIO12), TX = D5 (GPIO14)
//
// Configuration, état des équipements RS485, registres et mise à jour OTA : page web http://<ip>/
// (utilisateur admin). Si le Wi-Fi est absent ou perdu pendant 2 min, un AP de secours "ModbusGW-XXXXXX"
// s'ouvre (mot de passe = mot de passe admin, par défaut "modbus1234") -> http://192.168.4.1/
// Valeurs par défaut : voir config.cpp. Logique de la passerelle : gateway.cpp

#include <Arduino.h>

#include "config.h"
#include "network.h"
#include "web.h"
#include "gateway.h"
#include "clock.h"

// ---------- Mode sans échec ----------
// Une fois installée, la passerelle n'est accessible que par le Wi-Fi : si un firmware plante en boucle,
// il faut pouvoir en réinstaller un autre. Après CRASH_LIMIT redémarrages consécutifs sur plantage,
// la passerelle démarre sans la partie Modbus, avec une page réduite qui permet l'OTA.
// Le compteur est en mémoire RTC (conservé lors d'un redémarrage, effacé à la coupure d'alimentation).

// Les 128 premiers octets de la mémoire RTC utilisateur (blocs 0 à 31) contiennent la commande de copie
// laissée par l'OTA au chargeur de démarrage (eboot) : ne pas y écrire, sinon une mise à jour peut être ignorée
static const uint32_t RTC_OFFSET   = 32;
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
static char bootInfo[64];

static void rtcWrite(uint32_t crashes, uint32_t cause) {
  RtcBoot r = {RTC_MAGIC, crashes, cause};
  ESP.rtcUserMemoryWrite(RTC_OFFSET, (uint32_t*)&r, sizeof(r));
}

static void bootGuard() {
  RtcBoot r;
  ESP.rtcUserMemoryRead(RTC_OFFSET, (uint32_t*)&r, sizeof(r));
  if (r.magic != RTC_MAGIC) r.crashes = r.cause = 0;
  const uint32_t reason = ESP.getResetInfoPtr()->reason;
  const bool crashed = reason == REASON_EXCEPTION_RST || reason == REASON_SOFT_WDT_RST || reason == REASON_WDT_RST;
  r.crashes = crashed ? r.crashes + 1 : 0;
  safeMode = r.crashes >= CRASH_LIMIT;

  const char* what;
  switch (reason) {
    case REASON_DEFAULT_RST:      what = "mise sous tension"; break;
    case REASON_EXT_SYS_RST:      what = "bouton reset"; break;
    case REASON_DEEP_SLEEP_AWAKE: what = "réveil"; break;
    case REASON_SOFT_RESTART:     what = r.cause == RC_LOW_MEMORY ? "redémarrage automatique (mémoire insuffisante)"
                                                                  : "redémarrage demandé (page, OTA)"; break;
    default:                      what = "plantage"; break;   // Exception ou chien de garde
  }
  if (crashed) snprintf(bootInfo, sizeof(bootInfo), "%s (%s, n°%u)", what, ESP.getResetReason().c_str(), r.crashes);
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
// En temps normal le plus grand bloc libre fait ~21 Ko : ce seuil ne se déclenche pas.

static const uint32_t LOW_BLOCK = 4096;   // octets
static const uint32_t LOW_FOR   = 300;    // s

static void memoryGuard() {
  static uint32_t lastCheck = 0, lowSince = 0;
  static bool low = false;
  const uint32_t t = uptimeSec();
  if (t == lastCheck) return;              // Une vérification par seconde
  lastCheck = t;
  if (ESP.getMaxFreeBlockSize() >= LOW_BLOCK) { low = false; return; }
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
  Serial.println();
  Serial.println(F("Passerelle Modbus v" FW_VERSION " (" __DATE__ " " __TIME__ ")"));
  bootGuard();

  if (!configLoad()) {
    Serial.println(F("Pas de configuration en flash : valeurs par défaut"));
  }

  netBegin();                      // Wi-Fi + AP de secours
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
