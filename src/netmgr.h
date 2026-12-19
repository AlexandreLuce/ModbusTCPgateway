#pragma once
// Réseau : Ethernet (ESP32-S3-ETH, prioritaire), Wi-Fi configuré, AP de secours si aucun des deux

#include <Arduino.h>
#include <IPAddress.h>

void        netBegin();
void        netLoop();
bool        netConnected();          // Connecté au réseau local (Ethernet ou Wi-Fi configuré)
bool        netEthernet();           // Connecté par l'Ethernet (toujours faux sur l'ESP8266)
uint16_t    netEthernetSpeed();      // Débit de la liaison Ethernet (Mb/s), 0 sans Ethernet
bool        netEthernetFullDuplex();
const char* netEthernetState();     // État de l'Ethernet pour la page (nullptr sur l'ESP8266)
bool        netWifiConnected();      // Connecté au réseau Wi-Fi configuré
IPAddress   netLocalIP();            // Adresse sur le réseau local (Ethernet si connecté, sinon Wi-Fi)
bool        netApActive();           // AP de secours actif
const char* netApName();             // "ModbusGW-XXXXXX"
IPAddress   netApIP();
