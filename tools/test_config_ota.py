"""Test de la conservation de la configuration après une mise à jour OTA.

0. Vérifie qu'une broche DE/RE interdite (celle du RX) est refusée, sans redémarrage.
1. Enregistre une vitesse/un format RTU et une broche DE/RE de test (Wi-Fi, IP et mots de passe inchangés).
2. Fait une mise à jour OTA (recompilation pour avoir une nouvelle empreinte).
3. Vérifie que la configuration de test est toujours là.
4. Restaure la vitesse, le format et la broche DE/RE d'origine.

ATTENTION : la carte redémarre 3 fois et la liaison RTU change de vitesse pendant le test
(quelques dizaines de secondes) : à éviter quand l'équipement RS485 est en service. La broche DE/RE de test
(la première proposée, sauf si elle est déjà choisie) change d'état à chaque émission : elle ne doit être reliée à rien
d'autre qu'au module RS485.

Exemple : python tools/test_config_ota.py 192.168.1.71
"""
import os, re, subprocess, sys, time
from gwtest import Gateway, parser, SERIAL_FORMATS, uptime_s

p = parser(__doc__.splitlines()[0])
args = p.parse_args()
gw = Gateway(args.ip, args.password)

def rtu(page):
    m = re.match(r"(\d+) bauds, (\w+)", page["rtu"])
    return int(m[1]), SERIAL_FORMATS.index(m[2])

def show(baud, fmt):
    return "%d bauds, %s" % (baud, SERIAL_FORMATS[fmt])

p0 = gw.page()
orig = rtu(p0)
test = (38400 if orig[0] == 19200 else 19200, 3 if orig[1] == 0 else 0)   # Toujours différent de l'origine
print("Départ : %s | %s | %s" % (p0["rtu"], p0["wifi"], p0["ip"]))
de = p0["de"] is not None   # Réglage DE/RE présent (0.10.1 et plus)
extra = {}
if de:
    test_de = next(g for g in p0["de_options"] if g and g != p0["de"])
    extra = {"de": test_de}
    print("=== 0. Broche DE/RE interdite ===")
    st, msg = gw.save_config(p0, baud=orig[0], fmt=orig[1], de=p0["rx_pin"])
    gw.check("Broche du RX (GPIO%d) refusée" % p0["rx_pin"], "DE/RE invalide" in msg, msg)
    time.sleep(3)   # Un enregistrement accepté redémarrerait la carte dans ce délai
    pc = gw.page()
    gw.check("Pas de redémarrage", uptime_s(pc["uptime"]) >= uptime_s(p0["uptime"]), pc["uptime"])
    p0 = pc
else:
    print("  (firmware sans réglage DE/RE : seulement la liaison RTU)")

print("=== 1. Enregistrement de %s%s ===" % (show(*test), ", DE/RE GPIO%d" % test_de if de else ""))
st, msg = gw.save_config(p0, baud=test[0], fmt=test[1], **extra)
gw.check("Configuration enregistrée", st == 200, msg)
_, p1 = gw.wait_back()
gw.check("Appliquée après redémarrage", p1["rtu"].startswith(show(*test)), p1["rtu"])
if de: gw.check("Broche DE/RE appliquée", p1["de"] == test_de and "DE/RE sur" in p1["rtu"], "%s | %s" % (p1["de"], p1["rtu"]))
gw.check("Wi-Fi et adresse IP inchangés", p1["wifi"] == p0["wifi"] and p1["ip"] == p0["ip"], p1["wifi"] + " | " + p1["ip"])

print("=== 2. Mise à jour OTA ===")
r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "test_ota.py"), args.ip,
                    "--password", args.password, "--rebuild", "--gzip"], capture_output=True, text=True, encoding="utf-8")
print("   " + r.stdout.strip().replace("\n", "\n   "))
gw.check("Mise à jour OTA réussie", r.returncode == 0)

p2 = gw.page()
print("=== 3. Après la mise à jour ===")
gw.check("Configuration RTU conservée", p2["rtu"] == p1["rtu"], p2["rtu"])
if de: gw.check("Broche DE/RE conservée", p2["de"] == test_de, str(p2["de"]))
gw.check("Wi-Fi et adresse IP conservés", p2["wifi"] == p0["wifi"] and p2["ip"] == p0["ip"], p2["wifi"] + " | " + p2["ip"])

print("=== 4. Restauration de %s ===" % show(*orig))
st, msg = gw.save_config(p2, baud=orig[0], fmt=orig[1], **({"de": p0["de"]} if de else {}))
_, p3 = gw.wait_back()
gw.check("Configuration d'origine restaurée", p3["rtu"] == p0["rtu"] and p3["de"] == p0["de"], "%s | %s" % (p3["rtu"], p3["de"]))

raise SystemExit(gw.summary())
