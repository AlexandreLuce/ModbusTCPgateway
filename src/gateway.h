#pragma once
// Passerelle Modbus TCP -> RTU : serveur TCP, file d'attente, suivi des équipements et des registres

#include <Arduino.h>
#include "clock.h"

// Version du firmware, affichée sur la page web (à incrémenter à chaque mise à jour)
#define FW_VERSION "0.11.0"

// ---------- Dimensionnement (prévu pour 3 équipements ou plus sur le bus) ----------

#define TCP_PORT          502
#if defined(ESP32)
#define TCP_MAX_CLIENTS   8     // L'ESP32 gère 16 sockets : il en reste pour la page web et le DNS de l'AP
#else
#define TCP_MAX_CLIENTS   4     // L'ESP8266 gère 5 connexions TCP en tout : 1 reste pour la page web
#endif
#define TCP_IDLE_REPLACE_MS 30000 // Toutes les connexions prises : une nouvelle ne remplace qu'une connexion muette
                                  // depuis 30 s (client disparu), sinon elle est refusée (les clients actifs restent)
#define QUEUE_SIZE        8     // Requêtes TCP en attente du bus RS485
#define QUEUE_MAX_WAIT_MS 3000  // Au-delà, le client a abandonné : réponse "occupé" sans interroger le bus
#define BROADCAST_GAP_MS  100   // Silence après une diffusion (temps de traitement des esclaves)
#define RTU_TURNAROUND_US 5000  // Pause entre une réponse et la requête suivante, en plus des 3,5 caractères de la
                                // norme : une PAC LG Therma V ignore une requête qui suit sa réponse de trop près
                                // (1 ms suffit à 9600 bauds ; 5 ms par sécurité, sans effet sur un bus peu chargé)
#define MAX_SLAVES        8     // Équipements suivis (table des équipements, résultats de recherche compris)
#define REG_SLOTS         1024  // Registres mémorisés, partagés entre les équipements : l'un peut en utiliser bien
                                // plus que les autres (8 octets chacun, 8 Ko ; ex. 4 équipements de 250 registres).
                                // Au-delà, le plus anciennement lu est remplacé.
#define REG_PER_RESPONSE  125   // Registres mémorisés au plus par réponse (maximum Modbus pour une lecture)
#define WATCH_MAX_REGS    125   // Registres au plus par lecture demandée depuis la page
#define WATCH_MAX_BITS    128   // Bits (bobines, entrées TOR) au plus par lecture demandée, et mémorisés par réponse
#define WATCH_MAX         8     // Lectures demandées depuis la page (rafraîchies tant que la page est ouverte)
#define TCP_KEEPALIVE_S   60    // Connexion TCP muette depuis 60 s : sondée, puis fermée si le client a disparu
#define REG_AGE_MAX       43200 // Âge des registres plafonné à 12 h (horodatage sur 16 bits, voir regSeconds)
#define WEB_WRITE_MAX_WAIT_MS 10000 // Écriture demandée depuis la page : abandonnée si le bus ne s'est pas libéré
#define WATCH_MAX_GAP_MS  5000  // Silence imposé au plus entre deux requêtes vers un même équipement (lectures de la page)
#define SLAVE_FORGET_S    300   // Adresse qui n'a jamais répondu et que plus personne n'interroge depuis 5 min
                                // (client mal réglé, essai d'un esclave absent) : retirée de la table des équipements

void gatewayBegin();
void gatewayLoop();
uint32_t loopRecentMaxUs();   // Boucle la plus lente sur les 10 à 20 dernières secondes (µs)

// ---------- Compteurs ----------

// Compteurs sur 64 bits : sur 32 bits, ils repasseraient à 0 au bout de 2,7 ans au débit maximal du bus
// (~50 requêtes/s à 9600 bauds) et fausseraient les pourcentages affichés
struct GatewayStats {
  uint64_t requests;   // Requêtes TCP transmises au RTU
  uint64_t responses;  // Réponses RTU renvoyées au client TCP
  uint64_t timeouts;   // Pas de réponse de l'esclave RTU
  uint64_t busy;       // Requêtes refusées : file d'attente pleine ou attente trop longue
  uint64_t errors;     // Adresse invalide, échec d'envoi
  uint64_t broadcasts; // Requêtes de diffusion (esclave 0)
  uint16_t queueMax;   // Plus longue file d'attente observée
  uint32_t loopMaxUs;  // Plus long intervalle entre deux passages de la boucle (µs) : temps pendant lequel
                       // le port série logiciel accumule les fronts reçus sans qu'ils soient décodés
  uint32_t serialOverflows;  // Débordements du port série logiciel (octets perdus)
  uint64_t retries;    // Lectures répétées automatiquement après une réponse abîmée
  uint64_t recovered;  // Dont : réussies à la répétition (le client a reçu la bonne réponse)
  uint32_t connRefused;      // Connexions TCP refusées (4 connexions actives déjà ouvertes)
};

extern GatewayStats stats;
uint8_t tcpClientCount();   // Connexions Modbus TCP ouvertes
uint8_t queueLength();      // Requêtes en attente

// ---------- Équipements du bus RS485 ----------

// SR_TIMEOUT : rien reçu avant le délai ; SR_GARBLED : des octets sont arrivés mais aucune trame valide
// (CRC faux, trame tronquée) : parasites sur le bus, câblage, terminaison ou réception série
enum SlaveResult : uint8_t { SR_NONE = 0, SR_OK, SR_EXCEPTION, SR_TIMEOUT, SR_GARBLED };

// Suivi d'un esclave RTU : rempli par les requêtes des clients TCP, la page et la recherche
struct SlaveStats {
  uint8_t  addr;           // Adresse RTU (0 = emplacement libre)
  uint8_t  lastResult;     // SlaveResult de la dernière requête
  uint8_t  lastException;  // Code de la dernière réponse en exception
  uint16_t lastRttMs;      // Temps de réponse de la dernière réponse (ms)
  uint64_t requests;       // Requêtes envoyées
  uint64_t responses;      // Réponses reçues (exceptions comprises)
  uint64_t exceptions;     // Réponses en exception (l'équipement répond mais refuse la requête)
  uint64_t timeouts;       // Échecs : pas de réponse valide, même après répétition (le client reçoit 0x0B)
  uint64_t garbled;        // Dont : la dernière réponse reçue était abîmée (octets reçus, aucune trame valide)
  uint64_t retries;        // Lectures répétées après une réponse abîmée
  uint64_t recovered;      // Dont : réussies à la répétition
  uint16_t maxGapOkUs;     // Plus long silence entre deux octets dans une réponse valide (µs, diagnostic)
  uint32_t lastSeen;       // uptimeSec() de la dernière réponse
  uint32_t lastUsed;       // uptimeSec() de la dernière activité (le plus ancien est remplacé si la table est pleine)
  uint32_t lastOwnMs;      // nowMs() de la dernière requête de la page (lecture ou écriture), à l'envoi puis à la fin
                           // de la transaction : espacement de ces requêtes (Watch::gapMs). Les requêtes des clients
                           // TCP n'en tiennent pas compte : leur rythme est l'affaire du client.
};

extern SlaveStats slaves[MAX_SLAVES];

// ---------- Diagnostic des réponses abîmées ----------
// Pour chacune des dernières réponses abîmées : la requête, ce qui est arrivé sur le bus et comment.
// "Morceaux" : nombre de blocs que la bibliothèque a traités comme des trames séparées (elle considère
// une trame finie après 3,5 caractères de silence, ~4 ms à 9600 bauds) : 2 ou plus = trame coupée par
// une pause de l'équipement ; 1 morceau de la bonne longueur = octets altérés (parasites, réception série).

#define GARBLED_LOG 8

struct GarbledEvent {
  uint32_t at;         // uptimeSec()
  uint8_t  slave, fn;
  uint16_t start, count;
  uint16_t expected;   // Octets attendus (adresse + PDU + CRC) pour une réponse normale
  uint16_t received;   // Octets reçus pendant l'attente
  uint8_t  chunks;     // Blocs traités séparément par la bibliothèque
  uint32_t maxGapUs;   // Plus long silence observé entre deux octets
};

const GarbledEvent* garbledEvent(uint8_t i);   // i = 0 : la plus récente ; nullptr au-delà

// Recherche des équipements : lecture du registre 0 à chaque adresse de la plage
struct BusScan {
  bool    active;
  uint8_t first, last;  // Plage d'adresses
  uint8_t next;         // Prochaine adresse à interroger
  uint8_t found;        // Équipements ayant répondu
};
extern BusScan busScan;

void busScanStart(uint8_t first, uint8_t last);
void busScanStop();
void busStatsClear();       // Vide la table des équipements, les registres mémorisés et le diagnostic

// ---------- Registres ----------

// Valeur d'un registre (ou d'un bit) lue sur un équipement : par un client TCP (mémorisée au passage,
// sans requête en plus) ou par une lecture demandée depuis la page. Table triée par (esclave, fonction,
// adresse) ; quand elle est pleine, la valeur la plus anciennement lue est remplacée.
struct RegValue {
  uint8_t  slave;    // 0 = emplacement libre (toujours en fin de table)
  uint8_t  fn;       // 1 bobine, 2 entrée TOR, 3 registre de maintien, 4 registre d'entrée
  uint16_t addr;
  uint16_t value;
  uint16_t stamp;    // Seconde de la lecture (regSeconds()) : 8 octets par registre au lieu de 12
};
static_assert(sizeof(RegValue) == 8, "RegValue doit rester compacte");

// Horloge des registres en secondes sur 16 bits (repasse à 0 toutes les 18 h) : l'âge par différence
// est exact tant qu'il reste sous 18 h ; il est plafonné à REG_AGE_MAX (12 h) une fois par minute.
inline uint16_t regSeconds() { return (uint16_t)uptimeSec(); }
inline uint16_t regAge(const RegValue& r) { return (uint16_t)(regSeconds() - r.stamp); }

extern RegValue regs[REG_SLOTS];
extern uint16_t regCount;
uint16_t regIndexAfter(uint8_t slave, uint8_t fn, uint16_t addr);   // Premier registre situé après celui-ci

// Lecture demandée depuis la page : relue tant que la page est ouverte
struct Watch {
  uint8_t  slave;    // 0 = emplacement libre
  uint8_t  fn;
  uint16_t start;
  uint16_t count;
  uint8_t  lastResult;     // SlaveResult de la dernière lecture
  uint8_t  lastException;
  bool     due;            // À relire dès que le bus est libre
  uint16_t gapMs;          // Silence minimal depuis la requête précédente de la page vers cet équipement (0 = aucun) :
                           // le Growatt SPF demande 850 ms entre deux requêtes
};

extern Watch watches[WATCH_MAX];

// Ajoute une lecture ; false si la liste est pleine ou les paramètres invalides
bool watchAdd(uint8_t slave, uint8_t fn, uint16_t start, uint16_t count, uint16_t gapMs = 0);
void watchRemove(uint8_t index);
void watchRefresh();        // Relit les lectures demandées (appelé à chaque actualisation de la page)

// ---------- Écriture demandée depuis la page ----------
// Une à la fois : bobine (fonction 05), registre (06) ou 1 à 2 registres (16). Jamais répétée automatiquement.
// Après la réponse, les lectures demandées de l'équipement sont relues : la page affiche la valeur réellement prise.

enum WriteState : uint8_t { WR_NONE = 0, WR_WAIT, WR_SENT, WR_OK, WR_EXCEPTION, WR_TIMEOUT, WR_GARBLED, WR_FAILED };

struct WebWrite {
  uint16_t id;       // Numéro de l'écriture : la page reconnaît la sienne
  uint8_t  slave, fn;
  uint16_t addr;
  uint8_t  n;        // Valeurs écrites (1, ou 2 avec la fonction 16)
  uint16_t v[2];     // Fonction 05 : 0 ou 1
  uint16_t gapMs;    // Comme Watch::gapMs
  uint8_t  state;    // WriteState
  uint8_t  exc;      // Code d'exception (WR_EXCEPTION)
  uint32_t at;       // nowMs() de la demande
};

extern WebWrite webWrite;
// Demande une écriture ; 0 si une autre est en cours ou si les paramètres sont invalides, sinon son numéro
uint16_t webWriteStart(uint8_t slave, uint8_t fn, uint16_t addr, const uint16_t* v, uint8_t n, uint16_t gapMs);
