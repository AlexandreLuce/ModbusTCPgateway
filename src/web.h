#pragma once
// Page web de configuration (+ portail captif quand l'AP de secours est actif)

#include <IPAddress.h>

// safeMode : page réduite (OTA et redémarrage seulement) ; bootInfo : cause du dernier démarrage (affichée)
void webBegin(bool safeMode, const char* bootInfo);
void webLoop();
void webStartCaptive(const IPAddress& apIP);
void webStopCaptive();
