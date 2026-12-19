#include "network.h"
#include "config.h"
#include "web.h"
#include <ESP8266WiFi.h>

// Wi-Fi absent au démarrage ou perdu : le SDK essaie de se reconnecter pendant 2 min avant que l'AP
// de secours s'ouvre (une coupure courte ou un redémarrage de la box ne l'ouvre pas)
static const uint32_t AP_DELAY_MS        = 120000;
// En AP de secours : nouvel essai de connexion au réseau configuré toutes les 2 min, pendant 20 s
// (uniquement si personne n'est connecté à l'AP : l'essai peut changer le canal de l'AP)
static const uint32_t RETRY_INTERVAL_MS  = 120000;
static const uint32_t RETRY_DURATION_MS  = 20000;

static const IPAddress AP_IP(192, 168, 4, 1);
static const IPAddress AP_MASK(255, 255, 255, 0);

enum NetState { NET_CONNECTING, NET_CONNECTED, NET_AP };

static NetState state = NET_CONNECTING;
static uint32_t stateSince = 0;
static uint32_t lastRetry = 0;
static bool     retrying = false;
static bool     apActive = false;
static char     apName[20] = "";

const char* netApName() {
  if (!apName[0]) snprintf(apName, sizeof(apName), "ModbusGW-%06X", ESP.getChipId());
  return apName;
}

IPAddress netApIP() { return AP_IP; }
bool netApActive()  { return apActive; }
bool netConnected() { return WiFi.status() == WL_CONNECTED; }

static void startSta() {
  if (!config.ssid[0]) return;
  if (config.dhcp) {
    WiFi.config(INADDR_ANY, INADDR_ANY, INADDR_ANY);
  } else if (!WiFi.config(IPAddress(config.ip), IPAddress(config.gateway), IPAddress(config.subnet), IPAddress(config.dns))) {
    Serial.println(F("STATIC Failed to configure"));
  }
  WiFi.begin(config.ssid, config.password);
}

static void startAp() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(AP_IP, AP_IP, AP_MASK);
  // Le mot de passe admin fait au moins 8 caractères (vérifié au chargement et à l'enregistrement)
  if (!WiFi.softAP(netApName(), config.adminPassword)) {
    Serial.println(F("Échec du démarrage de l'AP de secours"));
  }
  webStartCaptive(AP_IP);
  apActive = true;
  Serial.printf_P(PSTR("AP de secours actif : %s  ->  http://%s/\r\n"), netApName(), AP_IP.toString().c_str());
}

static void stopAp() {
  if (!apActive) return;
  webStopCaptive();
  WiFi.softAPdisconnect(true);
  apActive = false;
  Serial.println(F("AP de secours arrêté"));
}

static void setState(NetState s) {
  state = s;
  stateSince = millis();
}

void netBegin() {
  WiFi.persistent(false);       // Les identifiants sont dans notre config, pas dans la flash du SDK
  WiFi.setAutoReconnect(true);
  WiFi.setSleepMode(WIFI_NONE_SLEEP); // Pas de veille radio : temps de réponse Modbus TCP réduit (consommation un peu plus élevée)
  WiFi.hostname("modbus-gw");
  WiFi.mode(WIFI_STA);

  if (!config.ssid[0]) {
    Serial.println(F("Aucun SSID configuré"));
    startAp();
    setState(NET_AP);
    lastRetry = millis();
  } else {
    Serial.printf_P(PSTR("Connexion à %s...\r\n"), config.ssid);
    startSta();
    setState(NET_CONNECTING);
  }
}

void netLoop() {
  const bool connected = netConnected();

  switch (state) {
    case NET_CONNECTING:
      if (connected) {
        setState(NET_CONNECTED);
        Serial.print(F("Wi-Fi connecté, IP : "));
        Serial.println(WiFi.localIP());
      } else if (millis() - stateSince > AP_DELAY_MS) {
        Serial.println(F("Pas de Wi-Fi depuis 2 min : AP de secours"));
        WiFi.disconnect();      // Arrête les tentatives pour que l'AP reste stable (même canal)
        startAp();
        setState(NET_AP);
        retrying = false;
        lastRetry = millis();
      }
      break;

    case NET_CONNECTED:
      if (!connected) {
        Serial.println(F("Wi-Fi perdu, reconnexion..."));
        setState(NET_CONNECTING); // Le SDK se reconnecte automatiquement
      } else if (apActive && WiFi.softAPgetStationNum() == 0) {
        stopAp();               // Plus personne sur l'AP de secours : on le coupe
      }
      break;

    case NET_AP:
      if (connected) {
        setState(NET_CONNECTED);
        retrying = false;
        Serial.print(F("Wi-Fi connecté, IP : "));
        Serial.println(WiFi.localIP());
      } else if (retrying) {
        if (millis() - lastRetry > RETRY_DURATION_MS) {
          WiFi.disconnect();
          retrying = false;
          lastRetry = millis();
        }
      } else if (config.ssid[0] && WiFi.softAPgetStationNum() == 0 && millis() - lastRetry > RETRY_INTERVAL_MS) {
        Serial.printf_P(PSTR("Nouvel essai de connexion à %s...\r\n"), config.ssid);
        startSta();
        retrying = true;
        lastRetry = millis();
      }
      break;
  }
}
