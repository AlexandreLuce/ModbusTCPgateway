"""Tests de base de la passerelle : page web, recherche Wi-Fi, Modbus TCP.

Ne modifie rien sur la carte (aucun enregistrement, redémarrage ni mise à jour).
Les tests "esclave absent" utilisent un numéro d'esclave sans équipement (--absent, défaut 247).
Teste aussi la liste des équipements RS485 et une recherche sur une petite plage (--scan, lecture seule).
Avec un équipement RS485 branché, --unit N ajoute une vraie lecture de registres sur l'esclave N.
--broadcast ajoute le test de diffusion, qui ÉCRIT 0x1234 dans le registre 1 de TOUS les esclaves :
à n'utiliser que sans équipement branché (ou si ce registre est sans danger).

Exemples : python tools/test_gateway.py 192.168.1.71 --broadcast   (sans équipement)
           python tools/test_gateway.py 192.168.1.71 --unit 1      (équipement n°1 branché)
"""
import json, re, time, urllib.parse
from gwtest import Gateway, parser, mb_send, mb_recv, firmware_version

p = parser(__doc__.splitlines()[0])
p.add_argument("--absent", type=int, default=247, help="numéro d'esclave sans équipement (défaut 247)")
p.add_argument("--unit", type=int, help="numéro d'un esclave RTU réellement branché (test de lecture)")
p.add_argument("--broadcast", action="store_true", help="test de diffusion (écrit le registre 1 de tous les esclaves !)")
p.add_argument("--scan", default="245-247", help="plage de la recherche d'équipements testée (défaut 245-247, 'non' pour l'ignorer)")
p.add_argument("--register", type=int, default=0, help="registre lu sur --unit (défaut 0)")
args = p.parse_args()
gw = Gateway(args.ip, args.password)
A = args.absent

READ_HR = bytes([0x03, 0x00, 0x00, 0x00, 0x02])    # Lecture de 2 registres à partir de 0
WRITE_SR = bytes([0x06, 0x00, 0x01, 0x12, 0x34])   # Écriture registre 1 = 0x1234 (diffusion)
busy = 0

def req(sock, tid, unit, pdu, tries=40):
    """Requête Modbus ; nouvel essai si la passerelle répond "occupé" (0x06), par ex. à cause d'un autre client."""
    global busy
    for _ in range(tries):
        t0 = time.time(); mb_send(sock, tid, unit, pdu); r = mb_recv(sock); dt = time.time() - t0
        if len(r[3]) == 2 and r[3][0] & 0x80 and r[3][1] == 0x06:
            busy += 1
            gw.check("Réponse 'occupé' avec ID de transaction et unit ID corrects", r[0] == tid and r[2] == unit) if busy == 1 else None
            time.sleep(0.15); continue
        return r + (dt,)
    raise RuntimeError("passerelle toujours occupée")

print("=== Page web ===")
st, _, _ = gw.http("/", auth=False)
gw.check("Page / sans mot de passe -> 401", st == 401, st)
st, h, body = gw.http("/")
gw.check("Page / avec mot de passe -> 200", st == 200, st)
version = firmware_version()
gw.check("Version %s affichée" % version, ("v" + version).encode() in body)
gw.check("Page non mise en cache", h.get("Cache-Control") == "no-store")
m = re.search(rb'/s\.css\?v=([0-9a-f]{8})', body)
st, h, css = gw.http("/s.css?v=" + m.group(1).decode(), auth=False) if m else (0, {}, b"")
gw.check("CSS servi avec cache long", st == 200 and "immutable" in h.get("Cache-Control", "") and len(css) > 500, "%d, %d octets" % (st, len(css)))
st, _, js = gw.http("/a.js?v=x", auth=False)
gw.check("JS servi", st == 200 and b"function scan" in js)
st, _, _ = gw.http("/introuvable")
gw.check("Page inconnue -> 404", st == 404, st)
st, _, _ = gw.http("/save")
gw.check("GET /save sans effet", st in (404, 405), st)

print("=== Recherche Wi-Fi ===")
gw.http("/scan?start=1")
t0 = time.time(); nets = None
while time.time() - t0 < 15:
    st, _, body = gw.http("/scan")
    if st == 200: nets = json.loads(body); break
    time.sleep(0.7)
gw.check("Recherche terminée", nets is not None, "%d réseau(x) en %.1f s" % (len(nets or []), time.time() - t0))
if nets: gw.check("Liste sans doublon", len({n["ssid"] for n in nets}) == len(nets), ", ".join(n["ssid"] for n in nets[:6]))

print("=== Trafic d'autres clients Modbus (10 s sans test) ===")
a = gw.page(); time.sleep(10); before = gw.page()
print("Requêtes reçues d'autres clients en 10 s :", before["Requêtes transmises"] - a["Requêtes transmises"])

print("=== Modbus TCP ===")
s = gw.modbus()
tid, proto, unit, pdu, dt = req(s, 0x1234, A, READ_HR)
gw.check("Esclave %d absent -> exception 0x0B" % A, pdu == bytes([0x83, 0x0B]), pdu.hex())
gw.check("  ID de transaction recopié", tid == 0x1234, hex(tid))
gw.check("  Unit ID recopié (pas 255)", unit == A, unit)
gw.check("  Protocole 0", proto == 0)
gw.check("  Délai ~1 s (timeout RTU)", 0.9 < dt < 1.8, "%.2f s" % dt)

tid, _, unit, pdu, dt = req(s, 0, A, READ_HR)
gw.check("ID de transaction 0 conservé", tid == 0 and unit == A and pdu == bytes([0x83, 0x0B]), "tid=%d %s" % (tid, pdu.hex()))

tid, _, unit, pdu, dt = req(s, 0x4242, 250, READ_HR)
gw.check("Unit ID 250 invalide -> exception 0x0A immédiate", pdu == bytes([0x83, 0x0A]) and tid == 0x4242 and unit == 250 and dt < 0.5, "%s %.3f s" % (pdu.hex(), dt))

bus_devices = [str(d[0]) for d in gw.data()["dev"] if d[1] in (1, 2)]
if args.broadcast and bus_devices:
  print("Test de diffusion IGNORÉ : équipement(s) présent(s) sur le bus (adresses %s), l'écriture les atteindrait" % ", ".join(bus_devices))
  args.broadcast = False
if args.broadcast:
  tid, _, unit, pdu, dt = req(s, 0x0505, 0, WRITE_SR)
  gw.check("Diffusion (unit 0) -> accusé 0x05 immédiat", pdu == bytes([0x86, 0x05]) and tid == 0x0505 and unit == 0 and dt < 0.5, "%s %.3f s" % (pdu.hex(), dt))

if args.unit:
    r = args.register
    tid, _, unit, pdu, dt = req(s, 0x0777, args.unit, bytes([0x03, r >> 8, r & 0xFF, 0x00, 0x01]))
    ok = len(pdu) == 4 and pdu[0] == 0x03 and pdu[1] == 2
    gw.check("Lecture registre %d de l'esclave %d" % (r, args.unit), ok and tid == 0x0777 and unit == args.unit,
             ("valeur %d" % (pdu[2] << 8 | pdu[3]) if ok else pdu.hex()) + ", %.0f ms" % (dt * 1000))

n_ok = 0; t0 = time.time()
for i in range(5):
    tid, _, unit, pdu, dt = req(s, 0x2000 + i, A, READ_HR)
    n_ok += tid == 0x2000 + i and pdu == bytes([0x83, 0x0B])
gw.check("5 requêtes successives sans blocage", n_ok == 5, "%d/5 en %.1f s" % (n_ok, time.time() - t0))
s.close()

s = gw.modbus(); tid, _, _, pdu, dt = req(s, 0x3333, A, READ_HR); s.close()
gw.check("Reconnexion TCP", tid == 0x3333 and pdu == bytes([0x83, 0x0B]))
if busy: print("(%d réponses 'occupé' reçues à cause d'autres clients, nouvel essai à chaque fois)" % busy)

print("=== Équipements RS485 et registres (/data) ===")
d = gw.data()
gw.check("/data : JSON valide", all(k in d for k in ("st", "sc", "dev", "reg", "w")), "%d équipement(s), %d plage(s) de registres" % (len(d["dev"]), len(d["reg"])))
dev = gw.device(A)
gw.check("Esclave %d listé comme muet" % A, dev and dev[1] == 3 and dev[3] == 0, dev)
for dv in d["dev"]:
    if dv[1] in (1, 2):
        regs = sum(len(r[4]) for r in d["reg"] if r[0] == dv[0])
        print("  Équipement %d : %s, %d/%d réponses, %d ms, %d registre(s) mémorisé(s)" % (dv[0], "répond" if dv[1] == 1 else "exception %02X" % dv[2], dv[3], dv[4], dv[5], regs))
if args.unit:
    dev = gw.device(args.unit)
    gw.check("Esclave %d répond" % args.unit, dev and dev[1] in (1, 2), dev)

if args.scan != "non":
    first, last = (int(x) for x in args.scan.split("-"))
    token = gw.page()["token"]
    st, _, _ = gw.http("/busscan?j=1", data=urllib.parse.urlencode({"t": token, "from": first, "to": last}).encode(),
                       headers={"Content-Type": "application/x-www-form-urlencoded"})
    gw.check("Recherche %d-%d lancée" % (first, last), st == 204, st)
    t0 = time.time(); served = None; d = {}
    while time.time() - t0 < (last - first + 1) * 1.5 + 10:
        if served is None:      # Une requête Modbus TCP pendant la recherche doit être servie
            s = gw.modbus(); r = req(s, 0x5151, A, READ_HR); s.close()
            served = r[0] == 0x5151 and r[3] == bytes([0x83, 0x0B])
        d = gw.data()
        if not d["sc"][0]: break
        time.sleep(0.5)
    gw.check("Recherche terminée", d and not d["sc"][0], "%.1f s pour %d adresse(s), %d trouvé(s)" % (time.time() - t0, last - first + 1, d["sc"][4]))
    gw.check("Client Modbus TCP servi pendant la recherche", served)
    if args.unit and first <= args.unit <= last:
        gw.check("Esclave %d trouvé par la recherche" % args.unit, d["sc"][4] >= 1)

after = gw.page()
d = {k: after[k] - before[k] for k in ("Timeouts RTU", "Diffusions", "Erreurs", "Mémoire libre")}
gw.check("Compteurs cohérents (timeouts >= 8, diffusions +%d, erreurs +1)" % args.broadcast,
         d["Timeouts RTU"] >= 8 and d["Diffusions"] == int(args.broadcast) and d["Erreurs"] == 1, d)
gw.check("Mémoire libre stable", abs(d["Mémoire libre"]) < 2000, "%+d octets (%d libres)" % (d["Mémoire libre"], after["Mémoire libre"]))

raise SystemExit(gw.summary())
