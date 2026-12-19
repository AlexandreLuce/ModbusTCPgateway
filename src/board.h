#pragma once
// Différences entre les cartes prises en charge :
// - Wemos D1 mini Pro (ESP8266) : Wi-Fi, RS485 sur SoftwareSerial (RX = D6/GPIO12, TX = D5/GPIO14)
// - Waveshare ESP32-S3-ETH (ESP32-S3) : Ethernet W5500 et Wi-Fi, RS485 sur l'UART 1 (broches dans platformio.ini)

#include <Arduino.h>

#define BOARD_STR_(x) #x
#define BOARD_STR(x)  BOARD_STR_(x)   // Valeur d'une macro en chaîne : BOARD_STR(RS485_RX_PIN) -> "16"

#if defined(ESP32)
  #include <WiFi.h>
  #include <esp_random.h>
  #include <esp_timer.h>
  #define BOARD_NAME          "ESP32-S3-ETH"
  #define BOARD_HAS_ETHERNET  1
  #define BOARD_OTA_FILES     "esp32s3-eth-firmware.bin"
  #ifndef RS485_RX_PIN
  #define RS485_RX_PIN 16
  #endif
  #ifndef RS485_TX_PIN
  #define RS485_TX_PIN 17
  #endif
  // Microsecondes depuis le démarrage, sur 64 bits
  inline uint64_t boardMicros64()  { return (uint64_t)esp_timer_get_time(); }
  inline uint32_t boardMaxBlock()  { return ESP.getMaxAllocHeap(); }
  // Marge de pile minimale de la tâche loop() depuis son démarrage (en octets sur l'ESP32)
  inline uint32_t boardStackFree() { return uxTaskGetStackHighWaterMark(nullptr); }
  inline uint32_t boardRandom()    { return esp_random(); }
  // 3 derniers octets de l'adresse MAC, comme ESP.getChipId() sur l'ESP8266
  inline uint32_t boardChipId() {
    const uint64_t m = ESP.getEfuseMac();
    return (uint32_t)((m >> 24) & 0xFF) << 16 | (uint32_t)((m >> 32) & 0xFF) << 8 | (uint32_t)((m >> 40) & 0xFF);
  }
#elif defined(ESP8266)
  #include <ESP8266WiFi.h>
  #define BOARD_NAME          "ESP8266"
  #define BOARD_HAS_ETHERNET  0
  #define BOARD_OTA_FILES     "firmware.bin ou firmware.bin.gz"
  #define RS485_RX_PIN 12   // D6
  #define RS485_TX_PIN 14   // D5
  inline uint64_t boardMicros64()  { return micros64(); }
  inline uint32_t boardMaxBlock()  { return ESP.getMaxFreeBlockSize(); }
  inline uint32_t boardStackFree() { return ESP.getFreeContStack(); }
  inline uint32_t boardRandom()    { return ESP.random(); }
  inline uint32_t boardChipId()    { return ESP.getChipId(); }
#else
  #error "Carte non prise en charge : ESP8266 (D1 mini Pro) ou ESP32-S3 (Waveshare ESP32-S3-ETH)"
#endif

// Broches proposées dans la page web pour la commande de direction (DE/RE) d'un module RS485.
// 0 = aucune (module à direction automatique) : GPIO0, le bouton BOOT, n'est jamais proposée.
struct DePinChoice { uint8_t gpio, mark; };   // mark : numéro Dx (ESP8266) ou broche du connecteur (ESP32)
#if defined(ESP32)
// Broches libres du connecteur 40 broches : ni Ethernet (9 à 14), ni carte SD (4 à 7), ni PSRAM (33 à 37), ni USB
// (19, 20), ni LED (21), ni console (43, 44), ni broches de démarrage (0, 3, 45, 46). Les broches 1, 2, 15, 18 et
// 38 à 48 sont aussi celles du connecteur caméra, qui doit rester vide.
static const DePinChoice DE_PINS[] = {{18, 10}, {15, 12}, {2, 15}, {1, 16}, {48, 24}, {47, 25},
                                      {42, 29}, {41, 30}, {40, 31}, {39, 32}, {38, 34}};
#else
// D3 (GPIO0), D4 (GPIO2) et D8 (GPIO15) décident du mode de démarrage : écartées
static const DePinChoice DE_PINS[] = {{5, 1}, {4, 2}, {13, 7}, {16, 0}};
#endif

inline bool boardDePinValid(uint8_t gpio) {
  if (!gpio || gpio == RS485_RX_PIN || gpio == RS485_TX_PIN) return false;
#ifdef RS485_DE_PIN
  if (gpio == RS485_DE_PIN) return true;   // Option de compilation : valeur par défaut du réglage
#endif
  for (const auto& p : DE_PINS)
    if (p.gpio == gpio) return true;
  return false;
}
