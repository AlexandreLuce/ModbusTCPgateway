#include "config.h"
#include "board.h"
#include <EEPROM.h>
#include <stddef.h>
#include <IPAddress.h>

// Identifiants par défaut : include/secrets.h (non versionné), sinon le modèle sans identifiants
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

GatewayConfig config;

const uint32_t BAUD_RATES[] = {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200};
const size_t   BAUD_RATES_COUNT = sizeof(BAUD_RATES) / sizeof(BAUD_RATES[0]);

static const size_t EEPROM_SIZE = 512;
static_assert(sizeof(GatewayConfig) <= EEPROM_SIZE, "GatewayConfig trop grande pour l'EEPROM");
// Disposition de la version 2 (firmware 0.10.0) : rs485De occupe son octet de bourrage, crc ne bouge pas
static_assert(offsetof(GatewayConfig, name) == 161 && offsetof(GatewayConfig, rs485De) == 194 &&
              offsetof(GatewayConfig, crc) == 196, "Disposition de GatewayConfig incompatible avec la version 2");

/// VALEURS PAR DÉFAUT (utilisées au premier démarrage et après réinitialisation) ///
void configDefaults(GatewayConfig& c) {
  memset(&c, 0, sizeof(c));
  c.magic   = CONFIG_MAGIC;
  c.version = CONFIG_VERSION;
  strlcpy(c.ssid,          DEFAULT_WIFI_SSID,     sizeof(c.ssid));
  strlcpy(c.password,      DEFAULT_WIFI_PASSWORD, sizeof(c.password));
  strlcpy(c.adminPassword, DEFAULT_ADMIN_PASSWORD,sizeof(c.adminPassword));
  c.dhcp    = 1;
  c.ip      = (uint32_t)IPAddress(192, 168, 1, 2);
  c.gateway = (uint32_t)IPAddress(192, 168, 1, 1);
  c.subnet  = (uint32_t)IPAddress(255, 255, 255, 0);
  c.dns     = (uint32_t)IPAddress(192, 168, 1, 1);
  c.baud    = 9600;
  c.serialFormat = FMT_8E1;
#ifdef RS485_DE_PIN
  c.rs485De = RS485_DE_PIN;   // Option de compilation : seulement la valeur par défaut, modifiable dans la page web
#endif
}
/// FIN DES VALEURS PAR DÉFAUT ///

// FNV-1a sur les len premiers octets (toute la structure sauf le champ crc)
static uint32_t fnv(const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  uint32_t h = 2166136261UL;
  for (size_t i = 0; i < len; i++) {
    h ^= p[i];
    h *= 16777619UL;
  }
  return h;
}
static uint32_t configCrc(const GatewayConfig& c) { return fnv(&c, offsetof(GatewayConfig, crc)); }

// Configuration version 1 (firmware jusqu'à 0.9.4) : même disposition, sans le nom. Reprise à la mise à jour,
// pour que l'OTA conserve le Wi-Fi et les réglages.
struct GatewayConfigV1 {
  uint32_t magic;
  uint16_t version;
  char     ssid[33];
  char     password[65];
  char     adminPassword[33];
  uint8_t  dhcp;
  uint32_t ip, gateway, subnet, dns;
  uint32_t baud;
  uint8_t  serialFormat;
  uint32_t crc;
};

static bool loadV1(GatewayConfig& c) {
  GatewayConfigV1 v;
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.get(0, v);
  EEPROM.end();
  if (v.magic != CONFIG_MAGIC || v.version != 1 || v.crc != fnv(&v, offsetof(GatewayConfigV1, crc))) return false;
  configDefaults(c);
  memcpy(c.ssid, v.ssid, sizeof(c.ssid));
  memcpy(c.password, v.password, sizeof(c.password));
  memcpy(c.adminPassword, v.adminPassword, sizeof(c.adminPassword));
  c.dhcp = v.dhcp;
  c.ip = v.ip; c.gateway = v.gateway; c.subnet = v.subnet; c.dns = v.dns;
  c.baud = v.baud;
  c.serialFormat = v.serialFormat;
  return true;   // Enregistrée en version 2 au prochain « Enregistrer »
}

bool configLoad() {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.get(0, config);
  EEPROM.end();

  if (config.magic != CONFIG_MAGIC || config.version != CONFIG_VERSION || config.crc != configCrc(config)) {
    if (!loadV1(config)) {
      configDefaults(config);
      return false;
    }
    Serial.println(F("Configuration version 1 reprise"));
  }
  // Sécurité : chaînes toujours terminées, valeurs dans les bornes
  config.ssid[sizeof(config.ssid) - 1] = 0;
  config.password[sizeof(config.password) - 1] = 0;
  config.adminPassword[sizeof(config.adminPassword) - 1] = 0;
  config.name[sizeof(config.name) - 1] = 0;
  if (strlen(config.adminPassword) < 8) {   // Sinon l'AP de secours refuserait de démarrer
    GatewayConfig d;
    configDefaults(d);
    strlcpy(config.adminPassword, d.adminPassword, sizeof(config.adminPassword));
  }
  if (!isValidBaud(config.baud)) config.baud = 9600;
  if (config.serialFormat >= FMT_COUNT) config.serialFormat = FMT_8E1;
  if (config.rs485De && !boardDePinValid(config.rs485De)) config.rs485De = 0;   // Octet inconnu : direction automatique
  return true;
}

bool configSave() {
  config.magic   = CONFIG_MAGIC;
  config.version = CONFIG_VERSION;
  config.crc     = configCrc(config);
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.put(0, config);
  bool ok = EEPROM.commit();
  EEPROM.end();
  return ok;
}

const char* serialFormatName(uint8_t fmt) {
  switch (fmt) {
    case FMT_8N1: return "8N1";
    case FMT_8E1: return "8E1";
    case FMT_8O1: return "8O1";
    case FMT_8N2: return "8N2";
    default:      return "?";
  }
}

bool isValidBaud(uint32_t baud) {
  for (size_t i = 0; i < BAUD_RATES_COUNT; i++)
    if (BAUD_RATES[i] == baud) return true;
  return false;
}

const char* gatewayName() { return config.name[0] ? config.name : "Passerelle Modbus"; }

String gatewayHostname() {
  String h;
  for (const char* p = config.name; *p && h.length() < 24; p++) {
    const char c = *p;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) h += c;
    else if (c >= 'A' && c <= 'Z') h += (char)(c - 'A' + 'a');
    else if ((uint8_t)c < 0x80 && h.length() && h[h.length() - 1] != '-') h += '-';   // Espace, ponctuation
  }                                                                                    // (accents : ignorés)
  while (h.length() && h[h.length() - 1] == '-') h.remove(h.length() - 1);
  return h.length() ? h : String(F("modbus-gw"));
}
