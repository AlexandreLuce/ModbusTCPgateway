// Passerelle Modbus TCP -> Modbus RTU
//
// Côté TCP : serveur Modbus TCP propre à la passerelle (plusieurs connexions, même depuis une seule IP,
// réponse toujours renvoyée sur la connexion d'origine, file d'attente au lieu de refuser).
// Côté RTU : bibliothèque modbus-esp8266 (maître RTU sur SoftwareSerial pour l'ESP8266, sur l'UART 1 pour l'ESP32).
//
// Une seule requête à la fois sur le bus RS485. Ordre de priorité quand le bus est libre :
// 1. requêtes des clients TCP (dans leur ordre d'arrivée), 2. lectures demandées depuis la page,
// 3. recherche des équipements.

#include "gateway.h"
#include "config.h"
#include "board.h"
#if defined(ESP32)
#include <lwip/sockets.h>
#else
#include <SoftwareSerial.h>
#endif
#include <ModbusRTU.h>

GatewayStats stats = {};
SlaveStats   slaves[MAX_SLAVES] = {};
BusScan      busScan = {};
RegValue     regs[REG_SLOTS] = {};
uint16_t     regCount = 0;
Watch        watches[WATCH_MAX] = {};
WebWrite     webWrite = {};

static GarbledEvent garbledLog[GARBLED_LOG];   // Dernières réponses abîmées (diagnostic)
static uint8_t garbledHead = 0, garbledCount = 0;

#if defined(ESP32)
static HardwareSerial& S = Serial1;
static volatile bool uartOverflow = false;   // Noté par la tâche de l'UART (onReceiveError)
#else
static SoftwareSerial S;
#endif
static ModbusRTU rtu;

// Octets perdus en réception depuis le dernier appel (tampon plein)
static bool serialOverflowed() {
#if defined(ESP32)
  if (!uartOverflow) return false;
  uartOverflow = false;
  return true;
#else
  return S.overflow();
#endif
}

// Exceptions Modbus utilisées par la passerelle
static const uint8_t EXC_ACKNOWLEDGE   = 0x05;  // Diffusion transmise (aucun esclave ne répond)
static const uint8_t EXC_BUSY          = 0x06;  // File d'attente pleine / attente trop longue
static const uint8_t EXC_PATH          = 0x0A;  // Adresse RTU invalide ou envoi impossible
static const uint8_t EXC_NO_RESPONSE   = 0x0B;  // L'esclave RTU n'a pas répondu

// ======================= Serveur Modbus TCP =======================

static WiFiServer server(TCP_PORT);

struct TcpConn {
  WiFiClient client;
  uint16_t   gen;           // Change à chaque nouvelle connexion sur cet emplacement
  uint16_t   rxLen;
  uint32_t   lastActivity;
  uint8_t    rx[7 + 253];   // En-tête MBAP + PDU en cours de réception (trame Modbus TCP maximale)
};
static TcpConn  conns[TCP_MAX_CLIENTS];
static uint16_t connGen = 0;

// Envoie une réponse au client ; abandonnée si la connexion a été fermée ou réutilisée entre-temps
static void tcpSend(uint8_t slot, uint16_t gen, uint16_t tid, uint8_t unit, const uint8_t* pdu, uint8_t len) {
  TcpConn& c = conns[slot];
  if (c.gen != gen || !c.client.connected()) return;
  uint8_t buf[7 + 253];
  if (len > 253) len = 253;
  buf[0] = tid >> 8;
  buf[1] = tid & 0xFF;
  buf[2] = 0;                 // Protocole Modbus
  buf[3] = 0;
  buf[4] = (len + 1) >> 8;    // Longueur : unit ID + PDU
  buf[5] = (len + 1) & 0xFF;
  buf[6] = unit;
  memcpy(buf + 7, pdu, len);
  c.client.write(buf, 7 + len);
}

static void tcpException(uint8_t slot, uint16_t gen, uint16_t tid, uint8_t unit, uint8_t fn, uint8_t code) {
  const uint8_t pdu[2] = {(uint8_t)(fn | 0x80), code};
  tcpSend(slot, gen, tid, unit, pdu, 2);
}

uint8_t tcpClientCount() {
  uint8_t n = 0;
  for (auto& c : conns) n += c.client.connected() ? 1 : 0;
  return n;
}

static void tcpAccept() {
  while (server.hasClient()) {
    WiFiClient nc = server.accept();
    if (!nc) return;
    int8_t slot = -1;
    for (uint8_t i = 0; i < TCP_MAX_CLIENTS && slot < 0; i++)
      if (!conns[i].client.connected()) slot = i;
    if (slot < 0) {   // Toutes les connexions sont prises : la plus longtemps inactive, si elle est muette
      const uint32_t now = nowMs();
      slot = 0;
      for (uint8_t i = 1; i < TCP_MAX_CLIENTS; i++)
        if (now - conns[i].lastActivity > now - conns[slot].lastActivity) slot = i;
      if (now - conns[slot].lastActivity < TCP_IDLE_REPLACE_MS) {
        nc.stop();      // Tous les clients sont actifs : on refuse le nouveau plutôt que d'en déloger un
        stats.connRefused++;
        continue;
      }
    }
    TcpConn& c = conns[slot];
    c.client.stop();
    c.client = nc;
    c.client.setNoDelay(true);   // Réponse envoyée immédiatement (pas d'attente de Nagle)
    // Client disparu sans fermer (coupure de courant, câble) : détecté en ~2 min, l'emplacement se libère
#if defined(ESP32)
    const int on = 1, idle = TCP_KEEPALIVE_S, interval = 10, probes = 6;
    c.client.setSocketOption(SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    c.client.setSocketOption(IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    c.client.setSocketOption(IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    c.client.setSocketOption(IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
    c.client.setConnectionTimeout(200);   // Client qui ne lit plus ses réponses : l'écriture n'attend pas 3 s
#else
    c.client.keepAlive(TCP_KEEPALIVE_S, 10, 6);
    c.client.setTimeout(200);    // Client qui ne lit plus ses réponses : la boucle n'est pas bloquée 1 s
#endif
    c.gen = ++connGen;
    c.rxLen = 0;
    c.lastActivity = nowMs();
  }
}

// ======================= File d'attente =======================

struct QueuedReq {
  uint8_t  slot;
  uint16_t gen;
  uint16_t tid;
  uint8_t  unit;
  uint8_t  len;
  uint32_t at;     // nowMs() d'arrivée
  uint8_t* pdu;    // Copie de la requête (malloc)
};
static QueuedReq queue[QUEUE_SIZE];
static uint8_t   qHead = 0, qCount = 0;

uint8_t queueLength() { return qCount; }

// Trame Modbus TCP complète reçue d'un client
static void handleFrame(uint8_t slot, uint16_t tid, uint8_t unit, const uint8_t* pdu, uint8_t len) {
  const uint16_t gen = conns[slot].gen;
  if (unit > 247) {               // Aucun esclave RTU ne peut avoir cette adresse
    tcpException(slot, gen, tid, unit, pdu[0], EXC_PATH);
    stats.errors++;
    return;
  }
  uint8_t* copy = qCount < QUEUE_SIZE ? (uint8_t*)malloc(len) : nullptr;
  if (!copy) {                    // File pleine (ou plus de mémoire)
    tcpException(slot, gen, tid, unit, pdu[0], EXC_BUSY);
    stats.busy++;
    return;
  }
  memcpy(copy, pdu, len);
  queue[(qHead + qCount) % QUEUE_SIZE] = {slot, gen, tid, unit, len, nowMs(), copy};
  qCount++;
  if (qCount > stats.queueMax) stats.queueMax = qCount;
}

static void tcpPoll() {
  for (uint8_t slot = 0; slot < TCP_MAX_CLIENTS; slot++) {
    TcpConn& c = conns[slot];
    if (!c.client.connected()) { c.rxLen = 0; continue; }
    int avail = c.client.available();
    while (avail > 0) {
      int n = c.client.read(c.rx + c.rxLen, min((size_t)avail, sizeof(c.rx) - c.rxLen));
      if (n <= 0) break;
      c.rxLen += n;
      avail -= n;
      c.lastActivity = nowMs();
      while (c.rxLen >= 7) {      // Traite toutes les trames complètes du tampon
        const uint16_t proto = c.rx[2] << 8 | c.rx[3];
        const uint16_t mlen  = c.rx[4] << 8 | c.rx[5];   // unit ID + PDU
        if (proto != 0 || mlen < 2 || mlen > 254) {     // Pas du Modbus TCP : on ferme
          c.client.stop();
          c.rxLen = 0;
          avail = 0;
          stats.errors++;
          break;
        }
        const uint16_t frame = 6 + mlen;
        if (c.rxLen < frame) break;
        handleFrame(slot, c.rx[0] << 8 | c.rx[1], c.rx[6], c.rx + 7, mlen - 1);
        c.rxLen -= frame;
        memmove(c.rx, c.rx + frame, c.rxLen);
      }
    }
  }
}

// ======================= Équipements et registres =======================

// Statistiques d'un esclave ; si absent et create = true, prend un emplacement libre (ou le plus ancien)
static SlaveStats* slaveStats(uint8_t addr, bool create) {
  const uint32_t now = uptimeSec();
  SlaveStats* freeSlot = nullptr;
  SlaveStats* oldest = nullptr;
  for (auto& s : slaves) {
    if (s.addr == addr) return &s;
    if (!s.addr) { if (!freeSlot) freeSlot = &s; }
    else if (!oldest || now - s.lastUsed > now - oldest->lastUsed) oldest = &s;
  }
  if (!create) return nullptr;
  SlaveStats* s = freeSlot ? freeSlot : oldest;
  memset(s, 0, sizeof(*s));
  s->addr = addr;
  s->lastUsed = now;
  return s;
}

static inline uint32_t regKey(uint8_t slave, uint8_t fn, uint16_t addr) {
  return (uint32_t)slave << 24 | (uint32_t)fn << 16 | addr;
}

// Position de la clé dans la table triée (ou position où l'insérer)
static uint16_t regLowerBound(uint32_t key) {
  uint16_t lo = 0, hi = regCount;
  while (lo < hi) {
    const uint16_t mid = (lo + hi) / 2;
    if (regKey(regs[mid].slave, regs[mid].fn, regs[mid].addr) < key) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

uint16_t regIndexAfter(uint8_t slave, uint8_t fn, uint16_t addr) {
  return regLowerBound(regKey(slave, fn, addr) + 1);   // slave <= 247 : pas de dépassement
}

static bool regWatched(const RegValue& r) {
  for (const auto& w : watches)
    if (w.slave == r.slave && w.fn == r.fn && r.addr >= w.start && r.addr < w.start + w.count) return true;
  return false;
}

static void regPut(uint8_t slave, uint8_t fn, uint16_t addr, uint16_t value, uint16_t now) {
  const uint32_t key = regKey(slave, fn, addr);
  uint16_t i = regLowerBound(key);
  if (i < regCount && regKey(regs[i].slave, regs[i].fn, regs[i].addr) == key) {
    regs[i].value = value;
    regs[i].stamp = now;
    return;
  }
  if (regCount >= REG_SLOTS) {   // Table pleine : on retire la valeur la plus ancienne (hors lectures demandées)
    int32_t old = -1;
    // L'âge est comparé d'abord : la recherche dans les lectures demandées n'est faite que pour un meilleur candidat
    for (uint16_t k = 0; k < regCount; k++)
      if ((old < 0 || (uint16_t)(now - regs[k].stamp) > (uint16_t)(now - regs[old].stamp)) && !regWatched(regs[k])) old = k;
    if (old < 0) return;
    memmove(&regs[old], &regs[old + 1], (regCount - old - 1) * sizeof(RegValue));
    regCount--;
    if (old < i) i--;
  }
  memmove(&regs[i + 1], &regs[i], (regCount - i) * sizeof(RegValue));
  regs[i] = {slave, fn, addr, value, now};
  regCount++;
}

// Mémorise les valeurs d'une réponse de lecture (fonctions 1 à 4)
static void regStore(uint8_t slave, uint8_t fn, uint16_t start, uint16_t count, const uint8_t* data, uint8_t len) {
  if (fn < 1 || fn > 4 || len < 2 || !count) return;
  const uint16_t bytes = min<uint16_t>(data[1], len - 2);
  const uint16_t n = min<uint16_t>(min<uint16_t>(count, fn >= 3 ? bytes / 2 : bytes * 8),
                                   fn >= 3 ? REG_PER_RESPONSE : WATCH_MAX_BITS);
  const uint16_t now = regSeconds();
  for (uint16_t k = 0; k < n && (uint32_t)start + k <= 0xFFFF; k++) {
    const uint16_t v = fn >= 3 ? data[2 + 2 * k] << 8 | data[3 + 2 * k] : (data[2 + k / 8] >> (k % 8)) & 1;
    regPut(slave, fn, start + k, v, now);
  }
}

static Watch* watchFind(uint8_t slave, uint8_t fn, uint16_t start, uint16_t count) {
  for (auto& w : watches)
    if (w.slave && w.slave == slave && w.fn == fn && w.start == start && w.count == count) return &w;
  return nullptr;
}

void busStatsClear() {
  memset(slaves, 0, sizeof(slaves));
  garbledHead = garbledCount = 0;
  stats.loopMaxUs = 0;
  stats.serialOverflows = 0;
  memset(regs, 0, sizeof(regs));
  regCount = 0;
}

// ---------- Lectures demandées depuis la page ----------

bool watchAdd(uint8_t slave, uint8_t fn, uint16_t start, uint16_t count, uint16_t gapMs) {
  const uint16_t maxCount = fn >= 3 ? WATCH_MAX_REGS : WATCH_MAX_BITS;
  if (slave < 1 || slave > 247 || fn < 1 || fn > 4 || count < 1 || count > maxCount || (uint32_t)start + count > 65536)
    return false;
  Watch* w = watchFind(slave, fn, start, count);
  for (auto& f : watches)
    if (!w && !f.slave) w = &f;
  if (!w) return false;
  *w = {slave, fn, start, count, SR_NONE, 0, true, min<uint16_t>(gapMs, WATCH_MAX_GAP_MS)};
  return true;
}

void watchRemove(uint8_t index) {
  if (index < WATCH_MAX) watches[index] = {};
}

void watchRefresh() {
  for (auto& w : watches)
    if (w.slave) w.due = true;
}

// ======================= Bus RS485 =======================

enum Origin : uint8_t { FROM_TCP, FROM_WATCH, FROM_SCAN, FROM_WEB };

// Requête en cours sur le bus
static struct {
  bool     active;
  uint8_t  origin;
  uint8_t  slot;       // Client TCP (FROM_TCP)
  uint16_t gen, tid;
  uint8_t  unit, fn;
  uint16_t start, count;
  uint32_t sentAt;
  bool     gotBytes;   // Des octets sont arrivés sur le bus pendant l'attente de la réponse
  bool     retried;    // Cette requête est déjà une répétition
} pend;

// Lecture à répéter dès que le bus est libre (réponse abîmée) : la bibliothèque ne permet pas de
// renvoyer depuis son rappel de fin de transaction, la répétition passe donc par la boucle
static bool retryNow = false;

// Réception pendant l'attente d'une réponse (diagnostic). Le silence entre deux octets n'est compté que si
// la boucle a tourné sans interruption longue pendant ce temps (sinon c'est la boucle qui a été lente).
static struct {
  uint16_t lastAvail;     // Octets dans le tampon série au dernier passage
  uint32_t lastArrival;   // micros() de la dernière arrivée d'octets
  uint32_t maxLoopUs;     // Plus long intervalle entre deux passages depuis la dernière arrivée
  uint16_t bytes;
  uint8_t  chunks;
  uint32_t maxGapUs;
} rx;
static uint32_t prevLoopUs = 0;

// Boucle la plus lente récemment : deux fenêtres de 10 s (la précédente et l'actuelle), pour voir
// quand les arrêts se produisent, alors que stats.loopMaxUs garde le record depuis le démarrage
static uint32_t loopWinUs[2] = {0, 0};
static uint32_t loopWin = 0;

static void loopWinRoll() {
  const uint32_t w = uptimeSec() / 10;
  if (w == loopWin) return;
  loopWinUs[0] = w == loopWin + 1 ? loopWinUs[1] : 0;
  loopWinUs[1] = 0;
  loopWin = w;
}

uint32_t loopRecentMaxUs() {
  loopWinRoll();
  return max(loopWinUs[0], loopWinUs[1]);
}

const GarbledEvent* garbledEvent(uint8_t i) {
  if (i >= garbledCount) return nullptr;
  return &garbledLog[(garbledHead + GARBLED_LOG - 1 - i) % GARBLED_LOG];
}

// Longueur d'une réponse normale (adresse + PDU + CRC)
static uint16_t expectedLength(uint8_t fn, uint16_t count) {
  switch (fn) {
    case 1: case 2: return 5 + (count + 7) / 8;
    case 3: case 4: return 5 + 2 * count;
    case 5: case 6: case 15: case 16: return 8;
    default: return 0;
  }
}

// Silence après une diffusion. Par différence de temps : l'ancienne comparaison
// (int32_t)(millis() - busFreeAt) < 0 bloquait le bus au bout de 24,8 jours sans diffusion.
static bool     busQuiet = false;
static uint32_t busQuietSince = 0;
static uint32_t busFreeUs = 0;   // Fin de la dernière transaction (réponse reçue ou délai écoulé)

static bool cbRtuTrans(Modbus::ResultCode event, uint16_t transactionId, void* data);

static bool rtuSend(uint8_t unit, uint8_t* pdu, uint8_t len, uint8_t origin, bool retry = false) {
  pend.unit   = unit;
  pend.fn     = pdu[0];
  pend.start  = len >= 3 ? pdu[1] << 8 | pdu[2] : 0;
  pend.count  = len >= 5 ? pdu[3] << 8 | pdu[4] : 0;
  pend.origin = origin;
  pend.sentAt = nowMs();
  pend.gotBytes = false;
  pend.retried = retry;
  pend.active = true;
  rx = {};
  rx.lastAvail = S.available();   // Octets parasites déjà présents : pas comptés
  if (!rtu.rawRequest(unit, pdu, len, cbRtuTrans)) {
    pend.active = false;
    return false;
  }
  // La recherche ne crée pas d'entrée : un équipement trouvé est ajouté quand il répond
  if (SlaveStats* s = slaveStats(unit, origin != FROM_SCAN)) {
    if (retry) s->retries++;
    else s->requests++;
    s->lastUsed = uptimeSec();
    if (origin == FROM_WATCH || origin == FROM_WEB) s->lastOwnMs = nowMs();
  }
  if (retry) stats.retries++;
  return true;
}

// Fin de transaction RTU (appelé par la bibliothèque) : si la requête est encore en cours, pas de réponse
static bool cbRtuTrans(Modbus::ResultCode event, uint16_t, void*) {
  if (!pend.active) return true;
  if (pend.gotBytes) {   // Journal de diagnostic : toutes les réponses abîmées, répétées ou non
    garbledLog[garbledHead] = {uptimeSec(), pend.unit, pend.fn, pend.start, pend.count,
                               expectedLength(pend.fn, pend.count), rx.bytes, rx.chunks, rx.maxGapUs};
    garbledHead = (garbledHead + 1) % GARBLED_LOG;
    if (garbledCount < GARBLED_LOG) garbledCount++;
    // Lecture (fonctions 1 à 4, sans effet sur l'équipement) : l'équipement a répondu mais la trame est
    // arrivée abîmée -> une répétition, transparente pour le client. Jamais pour une écriture.
    if (!pend.retried && pend.fn >= 1 && pend.fn <= 4 && pend.origin != FROM_SCAN) {
      retryNow = true;
      pend.active = false;
      busFreeUs = micros();
      return true;
    }
  }
  const uint8_t result = pend.gotBytes ? SR_GARBLED : SR_TIMEOUT;
  if (SlaveStats* s = slaveStats(pend.unit, false)) {
    s->timeouts++;
    if (pend.gotBytes) s->garbled++;
    s->lastResult = result;
    if (pend.origin == FROM_WATCH || pend.origin == FROM_WEB) s->lastOwnMs = nowMs();
  }
  if (pend.origin == FROM_WEB) {
    webWrite.state = pend.gotBytes ? WR_GARBLED : WR_TIMEOUT;
    Serial.printf_P(PSTR("Écriture de la page : %s de l'esclave %u\r\n"), pend.gotBytes ? "réponse abîmée" : "pas de réponse", pend.unit);
  }
  if (pend.origin == FROM_WATCH)
    if (Watch* w = watchFind(pend.unit, pend.fn, pend.start, pend.count)) w->lastResult = result;
  if (pend.origin == FROM_TCP) {
    // Réponse "l'esclave n'a pas répondu" (0x0B) prévue par la norme, au lieu de laisser le client attendre
    if (event == Modbus::EX_TIMEOUT) stats.timeouts++;
    else stats.errors++;
    tcpException(pend.slot, pend.gen, pend.tid, pend.unit, pend.fn, EXC_NO_RESPONSE);
    Serial.printf_P(PSTR("RTU : %s de l'esclave %u (%02X)\r\n"), pend.gotBytes ? "réponse abîmée" : "pas de réponse", pend.unit, event);
  }
  pend.active = false;
  busFreeUs = micros();
  return true;
}

// Trame reçue sur le bus (appelé par la bibliothèque, CRC déjà vérifié)
static Modbus::ResultCode cbRtuRaw(uint8_t* data, uint8_t len, void* custom) {
  auto src = (Modbus::frame_arg_t*)custom;
  // Réponse tardive (après le délai), d'un autre esclave ou à une autre fonction : ignorée
  if (!len || !pend.active || src->slaveId != pend.unit || (data[0] & 0x7F) != pend.fn)
    return Modbus::EX_PASSTHROUGH;

  // Réponse au client d'abord : le suivi ci-dessous (registres mémorisés) ne la retarde pas
  if (pend.origin == FROM_TCP) {
    tcpSend(pend.slot, pend.gen, pend.tid, pend.unit, data, len);
    stats.responses++;
  }

  // État de l'équipement (une exception prouve aussi qu'il est présent et communique)
  SlaveStats* s = slaveStats(pend.unit, true);
  if (!s->requests) s->requests = 1;   // Nouvel équipement trouvé par la recherche
  s->responses++;
  if (pend.retried) { s->recovered++; stats.recovered++; }
  s->lastSeen = s->lastUsed = uptimeSec();
  if (pend.origin == FROM_WATCH || pend.origin == FROM_WEB) s->lastOwnMs = nowMs();
  s->lastRttMs = (uint16_t)min<uint32_t>(nowMs() - pend.sentAt, 65535);
  if (rx.maxGapUs > s->maxGapOkUs) s->maxGapOkUs = (uint16_t)min<uint32_t>(rx.maxGapUs, 65535);
  if (data[0] & 0x80) {
    s->exceptions++;
    s->lastResult = SR_EXCEPTION;
    s->lastException = len > 1 ? data[1] : 0;
  } else {
    s->lastResult = SR_OK;
    // Valeurs mémorisées : celles lues par les clients TCP (au passage) et par la page
    if (pend.origin != FROM_SCAN) regStore(pend.unit, pend.fn, pend.start, pend.count, data, len);
  }
  if (pend.origin == FROM_WATCH)
    if (Watch* w = watchFind(pend.unit, pend.fn, pend.start, pend.count)) {
      w->lastResult = s->lastResult;
      w->lastException = s->lastException;
    }

  if (pend.origin == FROM_WEB) {
    webWrite.state = (data[0] & 0x80) ? WR_EXCEPTION : WR_OK;
    webWrite.exc = (data[0] & 0x80) && len > 1 ? data[1] : 0;
    for (auto& w : watches)   // Relecture : la page affiche la valeur que l'équipement a réellement prise
      if (w.slave == pend.unit) w.due = true;
    Serial.printf_P(PSTR("Écriture de la page : %s\r\n"), webWrite.state == WR_OK ? "acceptée" : "refusée (exception)");
  }

  if (pend.origin == FROM_SCAN) {
    busScan.found++;
    Serial.printf_P(PSTR("Équipement trouvé à l'adresse %u\r\n"), pend.unit);
  }
  pend.active = false;
  busFreeUs = micros();
  return Modbus::EX_SUCCESS;   // Traitement terminé : la bibliothèque n'a rien d'autre à faire de la trame
}

// Requête suivante de la file d'attente TCP
static void dispatchQueued() {
  QueuedReq q = queue[qHead];
  qHead = (qHead + 1) % QUEUE_SIZE;
  qCount--;
  if (nowMs() - q.at > QUEUE_MAX_WAIT_MS) {         // Le client a déjà abandonné
    tcpException(q.slot, q.gen, q.tid, q.unit, q.pdu[0], EXC_BUSY);
    stats.busy++;
  } else if (!q.unit) {                               // Diffusion : aucun esclave ne répond
    rtu.rawRequest(0, q.pdu, q.len);
    tcpException(q.slot, q.gen, q.tid, 0, q.pdu[0], EXC_ACKNOWLEDGE);
    stats.broadcasts++;
    busQuiet = true;
    busQuietSince = nowMs();
  } else {
    pend.slot = q.slot;
    pend.gen  = q.gen;
    pend.tid  = q.tid;
    if (rtuSend(q.unit, q.pdu, q.len, FROM_TCP)) {
      stats.requests++;
    } else {
      tcpException(q.slot, q.gen, q.tid, q.unit, q.pdu[0], EXC_PATH);
      stats.errors++;
    }
  }
  free(q.pdu);
}

// Millisecondes depuis la dernière requête de la page (ou sa fin) vers cet équipement
static uint32_t sinceLastMs(uint8_t slave) {
  for (const auto& s : slaves)
    if (s.addr == slave) return nowMs() - s.lastOwnMs;
  return UINT32_MAX;
}

// Lectures à tour de rôle, à partir de celle qui suit la dernière envoyée : sinon, avec un espacement, la première
// de la liste (redemandée à chaque actualisation de la page) passerait toujours devant les autres
static bool watchTask() {
  static uint8_t next = 0;
  for (uint8_t k = 0; k < WATCH_MAX; k++) {
    const uint8_t i = (next + k) % WATCH_MAX;
    Watch& w = watches[i];
    if (!w.slave || !w.due) continue;
    if (w.gapMs && sinceLastMs(w.slave) < w.gapMs) continue;   // Reste à relire : équipement à espacer
    w.due = false;
    uint8_t req[] = {w.fn, (uint8_t)(w.start >> 8), (uint8_t)w.start, (uint8_t)(w.count >> 8), (uint8_t)w.count};
    if (rtuSend(w.slave, req, sizeof(req), FROM_WATCH)) {
      next = (i + 1) % WATCH_MAX;
      return true;
    }
  }
  return false;
}

// ---------- Écriture demandée depuis la page ----------

uint16_t webWriteStart(uint8_t slave, uint8_t fn, uint16_t addr, const uint16_t* v, uint8_t n, uint16_t gapMs) {
  static uint16_t seq = 0;
  if (webWrite.state == WR_WAIT || webWrite.state == WR_SENT) return 0;
  if (slave < 1 || slave > 247 || !(fn == 5 || fn == 6 || fn == 16) || n < 1 || n > 2 || (fn != 16 && n != 1) ||
      (fn == 5 && v[0] > 1) || (uint32_t)addr + n > 65536)
    return 0;
  if (++seq == 0) seq = 1;
  webWrite = {seq, slave, fn, addr, n, {v[0], n > 1 ? v[1] : (uint16_t)0}, min<uint16_t>(gapMs, WATCH_MAX_GAP_MS),
              WR_WAIT, 0, nowMs()};
  return seq;
}

// Envoie l'écriture en attente si le bus est libre ; true si elle est partie
static bool webWriteTask() {
  WebWrite& w = webWrite;
  if (w.state != WR_WAIT) return false;
  if (nowMs() - w.at > WEB_WRITE_MAX_WAIT_MS) { w.state = WR_FAILED; return false; }
  if (w.gapMs && sinceLastMs(w.slave) < w.gapMs) return false;
  uint8_t pdu[10] = {w.fn, (uint8_t)(w.addr >> 8), (uint8_t)w.addr};
  uint8_t len;
  if (w.fn == 5) { pdu[3] = w.v[0] ? 0xFF : 0x00; pdu[4] = 0; len = 5; }
  else if (w.fn == 6) { pdu[3] = w.v[0] >> 8; pdu[4] = w.v[0]; len = 5; }
  else {
    pdu[3] = 0; pdu[4] = w.n; pdu[5] = 2 * w.n;
    for (uint8_t k = 0; k < w.n; k++) { pdu[6 + 2 * k] = w.v[k] >> 8; pdu[7 + 2 * k] = w.v[k]; }
    len = 6 + 2 * w.n;
  }
  if (!rtuSend(w.slave, pdu, len, FROM_WEB)) { w.state = WR_FAILED; return false; }
  pend.count = w.n;   // rtuSend a lu la valeur comme un nombre de registres (journal de diagnostic seulement)
  w.state = WR_SENT;
  Serial.printf_P(PSTR("Écriture de la page : esclave %u, fonction %u, adresse %u = %u%s\r\n"), w.slave, w.fn, w.addr,
                  w.v[0], w.n > 1 ? " (+1 registre)" : "");
  return true;
}

// ---------- Recherche des équipements ----------

void busScanStart(uint8_t first, uint8_t last) {
  busScan.first  = constrain(first, 1, 247);
  busScan.last   = constrain(last, busScan.first, 247);
  busScan.next   = busScan.first;
  busScan.found  = 0;
  busScan.active = true;
  Serial.printf_P(PSTR("Recherche des équipements RS485 : adresses %u à %u\r\n"), busScan.first, busScan.last);
}

void busScanStop() {
  busScan.active = false;   // La requête en cours (s'il y en a une) se termine normalement
}

static void scanTask() {
  if (!busScan.active) return;
  if (busScan.next > busScan.last) {
    busScan.active = false;
    Serial.printf_P(PSTR("Recherche terminée : %u équipement(s)\r\n"), busScan.found);
    return;
  }
  uint8_t req[] = {0x03, 0x00, 0x00, 0x00, 0x01};  // Lecture du registre 0 (même une exception prouve la présence)
  rtuSend(busScan.next++, req, sizeof(req), FROM_SCAN);
}

// ======================= Démarrage et boucle =======================

#if defined(ESP32)
static uint32_t serialConfig(uint8_t fmt) {
  switch (fmt) {
    case FMT_8N1: return SERIAL_8N1;
    case FMT_8O1: return SERIAL_8O1;
    case FMT_8N2: return SERIAL_8N2;
    case FMT_8E1:
    default:      return SERIAL_8E1;
  }
}
#else
static EspSoftwareSerial::Config serialConfig(uint8_t fmt) {
  switch (fmt) {
    case FMT_8N1: return SWSERIAL_8N1;
    case FMT_8O1: return SWSERIAL_8O1;
    case FMT_8N2: return SWSERIAL_8N2;
    case FMT_8E1:
    default:      return SWSERIAL_8E1;
  }
}
#endif

void gatewayBegin() {
#if defined(ESP32)
  S.setRxBufferSize(1024);
  S.begin(config.baud, serialConfig(config.serialFormat), RS485_RX_PIN, RS485_TX_PIN);
  // Chaque octet reçu passe aussitôt dans le tampon (sinon par blocs de 120 au-delà de 57 600 bauds) :
  // la bibliothèque repère la fin d'une trame au silence qui la suit, elle ne doit pas la couper en morceaux
  S.setRxFIFOFull(1);
  S.onReceiveError([](hardwareSerial_error_t e) {
    if (e == UART_BUFFER_FULL_ERROR || e == UART_FIFO_OVF_ERROR) uartOverflow = true;
  });
#else
  S.begin(config.baud, serialConfig(config.serialFormat), RS485_RX_PIN, RS485_TX_PIN, false, 256, 0); // RX = D6, TX = D5
#endif
  // Module à commande de direction : la bibliothèque met DE/RE au niveau haut pendant l'émission de chaque trame
  // et le ramène au niveau bas une fois le dernier bit parti. Sans broche : module à direction automatique.
  if (config.rs485De) rtu.begin(&S, config.rs485De);
  else rtu.begin(&S);
  rtu.master();
  rtu.onRaw(cbRtuRaw);
  server.begin();
  Serial.printf_P(PSTR("Modbus RTU : %u bauds %s, DE/RE : %s ; Modbus TCP : port %u\r\n"), (unsigned)config.baud,
                  serialFormatName(config.serialFormat), config.rs485De ? String(config.rs485De).c_str() : "aucune", TCP_PORT);
}

// Une fois par minute :
// - âge des registres plafonné, pour que l'horodatage sur 16 bits (qui repasse à 0 toutes les 18 h) ne fasse
//   jamais paraître récente une valeur lue il y a longtemps ;
// - adresses qui n'ont jamais répondu et que plus personne n'interroge retirées de la table des équipements.
static void regAgeCap() {
  static uint32_t last = 0;
  const uint32_t t = uptimeSec();
  if (t - last < 60) return;
  last = t;
  const uint16_t now = regSeconds();
  for (uint16_t i = 0; i < regCount; i++)
    if (regAge(regs[i]) > REG_AGE_MAX) regs[i].stamp = now - REG_AGE_MAX;
  for (auto& s : slaves)
    if (s.addr && !s.responses && t - s.lastUsed >= SLAVE_FORGET_S && !(pend.active && pend.unit == s.addr))
      memset(&s, 0, sizeof(s));
}

void gatewayLoop() {
  // Avant rtu.task() : les octets reçus restent dans le tampon série jusqu'à la fin de la trame
  const uint32_t us = micros();
  if (prevLoopUs) {
    const uint32_t gap = us - prevLoopUs;
    if (gap > stats.loopMaxUs) stats.loopMaxUs = gap;
    loopWinRoll();
    if (gap > loopWinUs[1]) loopWinUs[1] = gap;
  }
  if (serialOverflowed()) stats.serialOverflows++;
  const bool watching = pend.active;
  if (watching) {
    if (us - prevLoopUs > rx.maxLoopUs) rx.maxLoopUs = us - prevLoopUs;
    const int a = S.available();
    if (a > rx.lastAvail) {
      if (rx.bytes && rx.maxLoopUs < 1500 && us - rx.lastArrival > rx.maxGapUs) rx.maxGapUs = us - rx.lastArrival;
      rx.bytes += a - rx.lastAvail;
      rx.lastAvail = a;
      rx.lastArrival = us;
      rx.maxLoopUs = 0;
      pend.gotBytes = true;
    }
  }
  prevLoopUs = us;
  rtu.task();       // Réponse RTU -> client TCP au plus tôt
  if (watching) {   // Octets retirés du tampon par la bibliothèque : un bloc traité comme une trame
    const int a = S.available();
    if (a < rx.lastAvail) rx.chunks++;
    rx.lastAvail = a;
  }
  tcpAccept();
  tcpPoll();
  regAgeCap();
  if (busQuiet && nowMs() - busQuietSince < BROADCAST_GAP_MS) return;
  busQuiet = false;
  if (pend.active) return;
  if (micros() - busFreeUs < RTU_TURNAROUND_US) return;   // Laisse l'équipement se remettre en écoute
  if (retryNow) {
    retryNow = false;
    uint8_t req[] = {pend.fn, (uint8_t)(pend.start >> 8), (uint8_t)pend.start, (uint8_t)(pend.count >> 8), (uint8_t)pend.count};
    if (rtuSend(pend.unit, req, sizeof(req), pend.origin, true)) return;
    if (pend.origin == FROM_TCP) {   // Envoi impossible : le client reçoit l'exception prévue
      tcpException(pend.slot, pend.gen, pend.tid, pend.unit, pend.fn, EXC_NO_RESPONSE);
      stats.timeouts++;
    }
  }
  if (webWriteTask()) return;   // Demandée par l'utilisateur : avant la file des clients TCP
  if (qCount) dispatchQueued();
  else if (!watchTask()) scanTask();
}
