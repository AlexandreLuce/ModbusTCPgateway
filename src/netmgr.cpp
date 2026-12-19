#include "netmgr.h"
#include "config.h"
#include "web.h"
#include "board.h"
#if BOARD_HAS_ETHERNET
#include <ETH.h>
#include <SPI.h>
#endif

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
static bool     staOn = false;      // Connexion au réseau Wi-Fi configuré lancée
static char     apName[20] = "";

// ---------- Ethernet (Waveshare ESP32-S3-ETH) ----------
// W5500 sur le bus SPI. L'Ethernet est prioritaire : câble branché et adresse obtenue, le Wi-Fi est arrêté
// (avec une adresse IP fixe, les deux interfaces la partagent : elles ne doivent pas être actives ensemble).
// Sans Ethernet, le Wi-Fi configuré prend le relais, puis l'AP de secours s'il manque lui aussi.

#if BOARD_HAS_ETHERNET
static const int ETH_CS = 14, ETH_IRQ = 10, ETH_RST = 9, ETH_SCK = 13, ETH_MISO = 12, ETH_MOSI = 11;
static const int ETH_PHY_ADDRESS = 1;
static const uint32_t ETH_WAIT_MS      = 5000;    // Câble débranché : le Wi-Fi est lancé au bout de 5 s
static const uint32_t ETH_DHCP_WAIT_MS = 20000;   // Câble branché mais pas d'adresse (pas de DHCP) : au bout de 20 s
static const uint32_t AP_DELAY_NOSSID_MS = 20000; // Aucun Wi-Fi configuré et pas d'Ethernet : AP de secours au bout de 20 s

static bool     ethStarted = false;
static bool     ethWas = false;
static uint32_t ethDownSince = 0;

static bool ethReady() { return ethStarted && ETH.linkUp() && ETH.hasIP(); }

static void ethBegin() {
  SPI.begin(ETH_SCK, ETH_MISO, ETH_MOSI);
  ethStarted = ETH.begin(ETH_PHY_W5500, ETH_PHY_ADDRESS, ETH_CS, ETH_IRQ, ETH_RST, SPI);
  ethDownSince = millis();
  if (!ethStarted) {
    Serial.println(F("Ethernet : W5500 introuvable"));
    return;
  }
  ETH.setHostname(gatewayHostname().c_str());
  if (!config.dhcp && !ETH.config(IPAddress(config.ip), IPAddress(config.gateway), IPAddress(config.subnet), IPAddress(config.dns)))
    Serial.println(F("Ethernet : échec de la configuration de l'adresse IP fixe"));
}
#endif

bool netEthernet() {
#if BOARD_HAS_ETHERNET
  return ethReady();
#else
  return false;
#endif
}

uint16_t netEthernetSpeed() {
#if BOARD_HAS_ETHERNET
  return ethReady() ? ETH.linkSpeed() : 0;
#else
  return 0;
#endif
}

bool netEthernetFullDuplex() {
#if BOARD_HAS_ETHERNET
  return ethReady() && ETH.fullDuplex();
#else
  return false;
#endif
}

const char* netEthernetState() {
#if BOARD_HAS_ETHERNET
  if (!ethStarted) return "module W5500 introuvable";
  if (!ETH.linkUp()) return "câble débranché";
  if (!ETH.hasIP()) return "en attente d'une adresse (DHCP)";
  return "connecté";
#else
  return nullptr;
#endif
}

bool netWifiConnected() { return WiFi.status() == WL_CONNECTED; }

IPAddress netLocalIP() {
#if BOARD_HAS_ETHERNET
  if (ethReady()) return ETH.localIP();
#endif
  return WiFi.localIP();
}

const char* netApName() {
  if (!apName[0]) snprintf(apName, sizeof(apName), "ModbusGW-%06X", (unsigned)boardChipId());
  return apName;
}

IPAddress netApIP() { return AP_IP; }
bool netApActive()  { return apActive; }
bool netConnected() { return netEthernet() || netWifiConnected(); }

static void startSta() {
  if (!config.ssid[0]) return;
  if (config.dhcp) {
    const IPAddress any((uint32_t)0);   // Adresse 0.0.0.0 : DHCP
    WiFi.config(any, any, any);
  } else if (!WiFi.config(IPAddress(config.ip), IPAddress(config.gateway), IPAddress(config.subnet), IPAddress(config.dns))) {
    Serial.println(F("STATIC Failed to configure"));
  }
  WiFi.begin(config.ssid, config.password);
  staOn = true;
}

static void stopSta() {
  WiFi.disconnect();
  staOn = false;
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

static void printConnected() {
  Serial.printf_P(PSTR("%s connecté, IP : %s\r\n"), netEthernet() ? "Ethernet" : "Wi-Fi", netLocalIP().toString().c_str());
}

#if BOARD_HAS_ETHERNET
// Choix de l'interface, à chaque tour de boucle
static void ethArbitrate() {
  const bool eth = ethReady();
  if (eth != ethWas) {
    ethWas = eth;
    if (!eth) {
      Serial.println(F("Ethernet perdu"));
      ethDownSince = millis();
    }
  }
  if (eth) {
    if (staOn) {
      stopSta();
      Serial.println(F("Ethernet prioritaire : Wi-Fi arrêté"));
    }
    return;
  }
  // En AP de secours, les essais de connexion au Wi-Fi suivent leur propre rythme (netLoop)
  if (staOn || !config.ssid[0] || state == NET_AP) return;
  const uint32_t wait = ethStarted && ETH.linkUp() ? ETH_DHCP_WAIT_MS : ETH_WAIT_MS;
  if (millis() - ethDownSince < wait) return;
  Serial.printf_P(PSTR("Pas d'Ethernet : connexion au Wi-Fi %s...\r\n"), config.ssid);
  startSta();
}
#endif

void netBegin() {
  WiFi.persistent(false);       // Les identifiants sont dans notre config, pas dans la flash du SDK
  WiFi.setAutoReconnect(true);
#if defined(ESP32)
  WiFi.setHostname(gatewayHostname().c_str());   // Tiré du nom de la passerelle (réglages), avant le démarrage du Wi-Fi
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);         // Pas de veille radio : temps de réponse Modbus TCP réduit (consommation un peu plus élevée)
#else
  WiFi.setSleepMode(WIFI_NONE_SLEEP); // Pas de veille radio : temps de réponse Modbus TCP réduit (consommation un peu plus élevée)
  WiFi.hostname(gatewayHostname());   // Tiré du nom de la passerelle (réglages)
  WiFi.mode(WIFI_STA);
#endif

#if BOARD_HAS_ETHERNET
  ethBegin();
  // Le Wi-Fi (ou l'AP de secours) n'est lancé que si l'Ethernet ne donne pas de réseau : voir ethArbitrate()
  if (!config.ssid[0]) Serial.println(F("Aucun SSID configuré"));
  setState(NET_CONNECTING);
#else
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
#endif
}

void netLoop() {
#if BOARD_HAS_ETHERNET
  ethArbitrate();
  const uint32_t apDelay = config.ssid[0] ? AP_DELAY_MS : AP_DELAY_NOSSID_MS;
#else
  const uint32_t apDelay = AP_DELAY_MS;
#endif
  const bool connected = netConnected();

  switch (state) {
    case NET_CONNECTING:
      if (connected) {
        setState(NET_CONNECTED);
        printConnected();
      } else if (millis() - stateSince > apDelay) {
        Serial.println(F("Pas de réseau : AP de secours"));
        if (staOn) stopSta();   // Arrête les tentatives pour que l'AP reste stable (même canal)
        startAp();
        setState(NET_AP);
        retrying = false;
        lastRetry = millis();
      }
      break;

    case NET_CONNECTED:
      if (!connected) {
        Serial.println(F("Réseau perdu, reconnexion..."));
        setState(NET_CONNECTING); // Le SDK se reconnecte automatiquement au Wi-Fi
      } else if (apActive && WiFi.softAPgetStationNum() == 0) {
        stopAp();               // Plus personne sur l'AP de secours : on le coupe
      }
      break;

    case NET_AP:
      if (connected) {
        setState(NET_CONNECTED);
        retrying = false;
        printConnected();
      } else if (retrying) {
        if (millis() - lastRetry > RETRY_DURATION_MS) {
          stopSta();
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
