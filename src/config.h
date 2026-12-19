#pragma once
// Configuration persistante (EEPROM émulée en flash)

#include <Arduino.h>

#define CONFIG_MAGIC   0x4D424757UL // "MBGW"
#define CONFIG_VERSION 2   // 2 : nom de la passerelle (une configuration 1 est reprise telle quelle)

enum SerialFormat : uint8_t { FMT_8N1 = 0, FMT_8E1, FMT_8O1, FMT_8N2, FMT_COUNT };

struct GatewayConfig {
  uint32_t magic;
  uint16_t version;
  char     ssid[33];          // SSID du réseau Wi-Fi (vide = AP seul)
  char     password[65];      // Mot de passe Wi-Fi
  char     adminPassword[33]; // Mot de passe de l'AP de secours et de la page web (8 car. min)
  uint8_t  dhcp;              // 1 = DHCP, 0 = IP statique
  uint32_t ip, gateway, subnet, dns;
  uint32_t baud;              // Vitesse Modbus RTU
  uint8_t  serialFormat;      // SerialFormat
  char     name[33];          // Nom de la passerelle (vide = « Passerelle Modbus »)
  // Ajouté en 0.10.1 dans un octet de bourrage de la version 2 : la taille et le CRC ne changent pas, et un firmware
  // 0.10.0 relit la configuration sans perte (il ignore cet octet). Un octet de bourrage reste libre avant crc.
  uint8_t  rs485De;           // GPIO de la broche DE/RE du module RS485 (0 = aucune : direction automatique)
  uint32_t crc;               // Doit rester le dernier champ
};

extern GatewayConfig config;

void configDefaults(GatewayConfig& c);
bool configLoad();            // false si la flash est vide/corrompue (valeurs par défaut chargées)
bool configSave();
const char* serialFormatName(uint8_t fmt);
bool isValidBaud(uint32_t baud);
const char* gatewayName();    // Nom affiché : celui des réglages, sinon « Passerelle Modbus »
String gatewayHostname();     // Nom d'hôte DHCP tiré du nom (lettres, chiffres, tirets), sinon « modbus-gw »

extern const uint32_t BAUD_RATES[];
extern const size_t   BAUD_RATES_COUNT;
