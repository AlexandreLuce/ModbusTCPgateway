#pragma once
// Gestion Wi-Fi : connexion au réseau configuré, AP de secours si échec

#include <Arduino.h>
#include <IPAddress.h>

void        netBegin();
void        netLoop();
bool        netConnected();  // Connecté au réseau Wi-Fi configuré
bool        netApActive();   // AP de secours actif
const char* netApName();     // "ModbusGW-XXXXXX"
IPAddress   netApIP();
