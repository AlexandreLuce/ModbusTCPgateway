"""Essais de robustesse de la passerelle : charge Modbus TCP, charge web, abus, endurance.

Phases (durée des phases de charge réglable avec --minutes) :
  1. référence      : observation seule (1 min)
  2. charge Modbus  : 2 clients en parallèle + 1 client qui enchaîne 4 requêtes sans attendre (file d'attente)
  3. charge web     : page complète et /data en boucle, avec un client Modbus
  4. abus           : connexions en trop, trame non Modbus, unit ID invalide, trame en deux morceaux,
                      client qui ne lit jamais ses réponses, puis charge Modbus
  5. endurance      : charge réaliste (page ouverte + 1 client à ~2 requêtes/s), tendance de la mémoire
  6. récupération   : observation seule (1 min)
L'essai utilise au plus 3 connexions Modbus : la passerelle en accepte 4, une reste à vos autres clients.
Pendant tout l'essai : mémoire, pile, boucle la plus lente, débordements série, répétitions, redémarrages.

Uniquement des LECTURES sur le bus (fonction 03) : aucun effet sur les équipements. Les autres clients Modbus
reçoivent des réponses plus lentes, voire « occupé » (0x06), pendant les phases 2 à 4.
Exemple : python tools/stress_test.py 192.168.1.71 --unit 4 --start 20482 --count 8 --json resultats.json
"""
import json, os, random, socket, struct, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gwtest import Gateway, parser, mb_send, mb_recv, firmware_version

p = parser(__doc__.splitlines()[0])
p.add_argument("--unit", type=int, required=True, help="équipement RTU branché à interroger (lecture seule)")
p.add_argument("--start", type=int, default=0, help="premier registre de maintien lisible sur cet équipement")
p.add_argument("--count", type=int, default=8, help="registres lus par requête (le plus grand bloc lisible)")
p.add_argument("--minutes", type=float, default=3, help="durée des phases 2 à 4")
p.add_argument("--endurance", type=float, default=10, help="durée de la phase d'endurance (minutes, 0 = sans)")
p.add_argument("--json", help="fichier où enregistrer tous les résultats")
a = p.parse_args()
gw = Gateway(a.ip, a.password)

lock = threading.Lock()
phase = ["référence"]
KEYS = ("ok", "busy", "noresp", "exc", "reset", "mismatch")
cnt = {}                       # Par phase : résultats des requêtes de l'essai + latences des réussites
incidents = []                 # Connexions Modbus de l'essai perdues : heure, phase, nature, détail
INCIDENT_KINDS = {
    "fermee": "fermée par la passerelle",          # FIN reçu : la passerelle a fermé la connexion
    "rst": "réinitialisée",                         # RST reçu (passerelle ou réseau)
    "sans_reponse": "pas de réponse en 8 s",        # Requête envoyée, rien reçu : réponse ou requête perdue
    "connexion": "connexion impossible",            # Échec de connexion (refus, délai)
}


def note(key, lat=None):
    with lock:
        c = cnt.setdefault(phase[0], dict({k: 0 for k in KEYS}, lat=[], web=0, web_err=0, web_lat=[]))
        c[key] += 1
        if lat is not None: c["lat"].append(lat)


def note_web(ok, lat):
    with lock:
        c = cnt.setdefault(phase[0], dict({k: 0 for k in KEYS}, lat=[], web=0, web_err=0, web_lat=[]))
        c["web" if ok else "web_err"] += 1
        if ok: c["web_lat"].append(lat)


def classify(pdu):
    if pdu[0] & 0x80:
        return {0x06: "busy", 0x0B: "noresp"}.get(pdu[1], "exc")
    return "ok"


def read_pdu(count=None):
    n = count or random.randint(1, a.count)
    return struct.pack(">BHH", 3, a.start + random.randint(0, a.count - n), n)


def modbus_client(ev, pipeline=1, pause=0.0):
    tid = random.randint(0, 60000)
    s = None
    while not ev.is_set():
        try:
            if s is None: s = gw.modbus()
            sent = {}
            for _ in range(pipeline):
                tid = (tid + 1) & 0xFFFF
                mb_send(s, tid, a.unit, read_pdu())
                sent[tid] = time.time()
            for _ in range(pipeline):
                rtid, _, unit, pdu = mb_recv(s, timeout=8)
                if rtid not in sent or unit != a.unit:
                    note("mismatch"); continue      # Réponse qui ne correspond à aucune requête : grave
                k = classify(pdu)
                note(k, time.time() - sent.pop(rtid) if k == "ok" else None)
                if k == "busy": time.sleep(0.05)
            if pause: ev.wait(pause)
        except Exception as e:
            note("reset")                           # Connexion perdue : nature précisée dans incidents
            if s is None: kind = "connexion"
            elif isinstance(e, (socket.timeout, TimeoutError)): kind = "sans_reponse"
            elif isinstance(e, (ConnectionResetError, ConnectionAbortedError)): kind = "rst"
            elif isinstance(e, ConnectionError): kind = "fermee"
            else: kind = "connexion"
            with lock: incidents.append(dict(t=round(time.time(), 1), phase=phase[0], kind=kind, detail="%s: %s" % (type(e).__name__, e)))
            try: s and s.close()
            except Exception: pass
            s = None
            ev.wait(0.5)
    if s: s.close()


def web_client(ev, paths=("/", "/data", "/data?r=0", "/a.js?v=1"), pause=0.0):
    while not ev.is_set():
        t0 = time.time()
        try:
            st = gw.http(random.choice(paths), timeout=15)[0]
            note_web(st == 200, time.time() - t0)
        except Exception:
            note_web(False, 0)
        if pause: ev.wait(pause)


def abuse():
    """Série d'abus ; chaque cas vérifie que la passerelle réagit comme prévu."""
    res = []
    # 1. Connexions en trop : un client actif n'est jamais délogé, les connexions en trop sont refusées
    ev = threading.Event(); errs = []
    def active():
        try:
            s = gw.modbus(); i = 0
            while not ev.is_set():
                i += 1; mb_send(s, i, a.unit, read_pdu(1)); _, _, _, pdu = mb_recv(s, timeout=8)
                if classify(pdu) not in ("ok", "busy"): errs.append(pdu.hex())
                ev.wait(0.3)
            s.close()
        except Exception as e:
            errs.append(repr(e))
    th = threading.Thread(target=active); th.start(); time.sleep(1)
    extra, closed = [], 0
    for _ in range(5):
        try: extra.append(gw.modbus())
        except Exception: closed += 1
        time.sleep(0.3)
    for s in extra:
        s.settimeout(3)
        try:
            if s.recv(10) == b"": closed += 1
        except socket.timeout: pass
        except Exception: closed += 1
    time.sleep(2); ev.set(); th.join(15)
    for s in extra: s.close()
    res.append(("Connexions en trop : le client actif n'est pas délogé", not errs, "%d erreur(s)" % len(errs)))
    res.append(("Connexions en trop : refusées proprement", closed >= 1, "%d/5 refusées" % closed))
    # 2. Pas du Modbus : la passerelle ferme la connexion
    try:
        s = gw.modbus(); s.sendall(b"GET / HTTP/1.0\r\n\r\n"); s.settimeout(5)
        res.append(("Trame non Modbus : connexion fermée", s.recv(10) == b"", ""))
        s.close()
    except Exception as e:
        res.append(("Trame non Modbus : connexion fermée", isinstance(e, ConnectionError), repr(e)))
    # 3. Unit ID invalide (250) : exception 0x0A, sans passer sur le bus
    try:
        s = gw.modbus(); mb_send(s, 7, 250, read_pdu(1)); _, _, _, pdu = mb_recv(s)
        res.append(("Unit ID 250 : exception 0x0A", pdu[0] == 0x83 and pdu[1] == 0x0A, pdu.hex())); s.close()
    except Exception as e:
        res.append(("Unit ID 250 : exception 0x0A", False, repr(e)))
    # 4. Trame incomplète puis silence : la connexion reste utilisable une fois la trame complétée
    try:
        s = gw.modbus(); fr = struct.pack(">HHHB", 9, 0, 6, a.unit) + read_pdu(1)
        s.sendall(fr[:5]); time.sleep(2); s.sendall(fr[5:]); _, _, _, pdu = mb_recv(s, timeout=8)
        res.append(("Trame en deux morceaux espacés de 2 s", classify(pdu) in ("ok", "busy"), classify(pdu))); s.close()
    except Exception as e:
        res.append(("Trame en deux morceaux espacés de 2 s", False, repr(e)))
    # 5. Client qui envoie 30 requêtes et ne lit jamais : les autres restent servis
    try:
        bad = gw.modbus()
        for i in range(30): mb_send(bad, 100 + i, a.unit, read_pdu())
        t0 = time.time(); ok = 0
        s = gw.modbus()
        for i in range(10):
            mb_send(s, 200 + i, a.unit, read_pdu(1)); _, _, _, pdu = mb_recv(s, timeout=8)
            ok += classify(pdu) == "ok"
        res.append(("Client qui ne lit pas ses réponses : un autre est servi", ok >= 8, "%d/10 en %.1f s" % (ok, time.time() - t0)))
        bad.close(); s.close()
    except Exception as e:
        res.append(("Client qui ne lit pas ses réponses : un autre est servi", False, repr(e)))
    return res


samples = []
mon_ev = threading.Event()
def monitor():
    while not mon_ev.is_set():
        t = time.time()
        try:
            d = json.loads(gw.http("/data?r=0", timeout=15)[2])
            st = d["st"]; dev = {v[0]: v for v in d["dev"]}.get(a.unit) or [0] * 12
            samples.append(dict(t=round(t, 1), phase=phase[0], up=d["up"], heap=d["hp"], block=d["mb"],
                                loop_max_ms=round(st[11] / 1000, 1), overflows=st[12], requests=st[0], responses=st[1],
                                timeouts=st[2], busy=st[3], retries=st[13], recovered=st[14], refused=st[15],
                                dev_requests=dev[4], dev_responses=dev[3], dev_failed=dev[7], dev_garbled=dev[8],
                                dev_retries=dev[10], dev_recovered=dev[11], conns=st[8],
                                # Depuis 0.9.1 : marge de pile minimale et boucle la plus lente des 10 à 20 dernières s
                                stack=d.get("sk"), loop_recent_ms=round(d["lr"] / 1000, 1) if "lr" in d else None))
        except Exception:
            samples.append(dict(t=round(t, 1), phase=phase[0], up=None))
        mon_ev.wait(10)


phase_times = []
def run_phase(name, minutes, workers=()):
    """workers : liste de (fonction, paramètres) ; chaque fonction reçoit d'abord l'événement d'arrêt."""
    phase[0] = name
    t0 = time.time()
    print("== %s (%.0f min)" % (name, minutes), flush=True)
    ev = threading.Event()
    ths = [threading.Thread(target=f, args=(ev,) + args, daemon=True) for f, args in workers]
    for t in ths: t.start()
    time.sleep(minutes * 60)
    ev.set()
    for t in ths: t.join(12)
    phase_times.append((name, t0, time.time()))


# Version installée sur la carte (pas celle du code source, qui a pu changer depuis)
fw = (gw.page().get("firmware") or "").strip().lstrip("v").split(" ")[0] or firmware_version()
started = time.time()
th_mon = threading.Thread(target=monitor, daemon=True); th_mon.start()
up0 = gw.data()["up"]
run_phase("référence", 1)
run_phase("charge Modbus", a.minutes, [(modbus_client, (1,))] * 2 + [(modbus_client, (4,))])
run_phase("charge web", a.minutes, [(web_client, ())] * 2 + [(modbus_client, (1,))])
phase[0] = "abus"; t_ab = time.time()
print("== abus", flush=True)
abuse_res = abuse()
run_phase("abus", max(a.minutes - 1, 1), [(modbus_client, (1,))] * 2)
phase_times[-1] = ("abus", t_ab, phase_times[-1][2])
if a.endurance > 0:
    run_phase("endurance", a.endurance, [(web_client, (("/data?r=0",), 2.5)), (modbus_client, (1, 0.5))])
run_phase("récupération", 1)
mon_ev.set(); th_mon.join(15)
ended = time.time()

# ---------- Bilan ----------
def pct(lat, q):
    return round(1000 * lat[min(len(lat) - 1, int(q * len(lat)))]) if lat else None

phases = []
good = [s for s in samples if s.get("up") is not None]
print("\n=== Résultats par phase ===")
for name, t0, t1 in phase_times:
    c = cnt.get(name, dict({k: 0 for k in KEYS}, lat=[], web=0, web_err=0, web_lat=[]))
    lat = sorted(c["lat"]); wl = sorted(c["web_lat"])
    tot = sum(c[k] for k in KEYS)
    ss = [s for s in good if s["phase"] == name]
    first = [s for s in good if s["t"] <= t0]; first = first[-1] if first else (ss[0] if ss else None)
    last = ss[-1] if ss else None
    delta = lambda k: (last[k] - first[k]) if first and last else None
    row = dict(phase=name, minutes=round((t1 - t0) / 60, 1), requests=tot, ok=c["ok"], busy=c["busy"], noresp=c["noresp"],
               exc=c["exc"], reset=c["reset"], mismatch=c["mismatch"],
               success_pct=round(100 * c["ok"] / tot, 2) if tot else None, rate=round(tot / (t1 - t0), 1),
               lat_p50=pct(lat, .5), lat_p95=pct(lat, .95), lat_p99=pct(lat, .99), lat_max=round(1000 * lat[-1]) if lat else None,
               web=c["web"], web_err=c["web_err"], web_p50=pct(wl, .5), web_p95=pct(wl, .95),
               heap_min=min(s["heap"] for s in ss) if ss else None, block_min=min(s["block"] for s in ss) if ss else None,
               # Boucle la plus lente de la phase (firmware >= 0.9.1), sinon record depuis le démarrage
               loop_max_ms=(max(s["loop_recent_ms"] for s in ss) if ss[0].get("loop_recent_ms") is not None
                            else max(s["loop_max_ms"] for s in ss)) if ss else None,
               stack_min=min(s["stack"] for s in ss) if ss and ss[0].get("stack") is not None else None,
               overflows=delta("overflows"), bus_requests=delta("dev_requests"), bus_failed=delta("dev_failed"),
               bus_garbled=delta("dev_garbled"), retries=delta("dev_retries"), recovered=delta("dev_recovered"),
               refused=delta("refused"), gw_busy=delta("busy"))
    phases.append(row)
    print("%-13s %5d req (%4.1f/s) : %5.2f %% ok, %d occupé, %d sans réponse, %d coupure, %d mélangée ; latence p50 %s ms, p99 %s ms ; "
          "bus : %s lectures, %s répétées, %s récupérées, %s échecs ; mémoire min %s, bloc min %s, boucle max %s ms" % (
          name, tot, row["rate"], row["success_pct"] or 0, c["busy"], c["noresp"], c["reset"], c["mismatch"], row["lat_p50"],
          row["lat_p99"], row["bus_requests"], row["retries"], row["recovered"], row["bus_failed"], row["heap_min"],
          row["block_min"], row["loop_max_ms"]))

# Tendance de la mémoire pendant l'endurance (moindres carrés, octets par heure)
trend = None
end = [s for s in good if s["phase"] == "endurance"]
if len(end) >= 5:
    xs = [s["t"] for s in end]; ys = [s["heap"] for s in end]; mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
    trend = round(3600 * sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs))

print("\n=== Vérifications ===")
checks = []
def check(name, ok, detail=""):
    checks.append(dict(name=name, ok=bool(ok), detail=str(detail)))
    gw.check(name, ok, detail)

ups = [s["up"] for s in good]
check("Aucun redémarrage pendant l'essai", all(b >= x for x, b in zip(ups, ups[1:])) and ups[0] >= up0, "en marche depuis %d s" % ups[-1])
check("Passerelle toujours joignable (page web)", len(good) >= len(samples) - 1, "%d/%d relevés" % (len(good), len(samples)))
check("Mémoire : plus grand bloc libre toujours > 8 Ko", min(s["block"] for s in good) > 8192, "%d octets au plus bas" % min(s["block"] for s in good))
check("Aucune réponse Modbus mélangée (ID de transaction)", sum(r["mismatch"] for r in phases) == 0, "%d" % sum(r["mismatch"] for r in phases))
by_kind = {k: [i for i in incidents if i["kind"] == k] for k in INCIDENT_KINDS}
def when(lst): return ", ".join("%s à %.1f min" % (i["phase"], (i["t"] - started) / 60) for i in lst[:5])
gw_side = by_kind["fermee"] + by_kind["rst"]
check("Aucune connexion de l'essai fermée ou réinitialisée", not gw_side, "%d (%s)" % (len(gw_side), when(gw_side)) if gw_side else "0")
lost = by_kind["sans_reponse"] + by_kind["connexion"]
check("Requêtes sans aucune réponse (8 s) ou connexion impossible : 2 au plus", len(lost) <= 2,
      "%d (%s)" % (len(lost), when(lost)) if lost else "0")
for r in abuse_res: check(r[0], r[1], r[2])
last = [s for s in good if s["phase"] == "récupération"]
if len(last) >= 2:
    req = last[-1]["dev_requests"] - last[0]["dev_requests"]; miss = last[-1]["dev_failed"] - last[0]["dev_failed"]
    check("Récupération : équipement %d servi normalement" % a.unit, req > 0 and miss <= max(2, req // 100), "%d requêtes, %d échec(s)" % (req, miss))
stacks = [s["stack"] for s in good if s.get("stack") is not None]
if stacks:
    check("Pile : marge toujours > 1 Ko", min(stacks) > 1024, "%d octets au plus bas" % min(stacks))
recent = [s["loop_recent_ms"] for s in good if s.get("loop_recent_ms") is not None]
if recent:   # Au-delà du délai RTU (1 s), un client Modbus TCP risque d'abandonner une requête
    check("Boucle : aucun arrêt de plus d'1 s", max(recent) < 1000, "%.1f ms au plus long" % max(recent))
check("Débordements du port série", max(s["overflows"] for s in good) == 0, "%d" % max(s["overflows"] for s in good))
if trend is not None:
    check("Endurance : mémoire stable", abs(trend) < 2000, "%+d octets/heure" % trend)
code = gw.summary()

if a.json:
    out = dict(firmware=fw, ip=a.ip, unit=a.unit, registers="%d-%d" % (a.start, a.start + a.count - 1),
               started=time.strftime("%Y-%m-%dT%H:%M:%S%z", time.localtime(started)), duration_min=round((ended - started) / 60, 1),
               phases=phases, checks=checks, samples=samples, heap_trend_per_hour=trend,
               incidents=[dict(i, label=INCIDENT_KINDS[i["kind"]]) for i in incidents])
    with open(a.json, "w", encoding="utf-8") as f: json.dump(out, f, ensure_ascii=False, indent=1)
    print("Résultats enregistrés :", a.json)
sys.exit(code)
