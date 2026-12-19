#pragma once
// Différences entre les cartes prises en charge :
// - Wemos D1 mini Pro (ESP8266) : Wi-Fi, RS485 sur SoftwareSerial (RX = D6/GPIO12, TX = D5/GPIO14)
// - Waveshare ESP32-S3-ETH (ESP32-S3) : Ethernet W5500 et Wi-Fi, RS485 sur l'UART 1 (broches dans platformio.ini)

#include <Arduino.h>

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
  inline uint64_t boardMicros64()  { return micros64(); }
  inline uint32_t boardMaxBlock()  { return ESP.getMaxFreeBlockSize(); }
  inline uint32_t boardStackFree() { return ESP.getFreeContStack(); }
  inline uint32_t boardRandom()    { return ESP.random(); }
  inline uint32_t boardChipId()    { return ESP.getChipId(); }
#else
  #error "Carte non prise en charge : ESP8266 (D1 mini Pro) ou ESP32-S3 (Waveshare ESP32-S3-ETH)"
#endif
