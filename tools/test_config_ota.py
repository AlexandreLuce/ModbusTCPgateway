"""Test de la conservation de la configuration après une mise à jour OTA.

1. Enregistre une vitesse/un format RTU de test (Wi-Fi, IP et mots de passe inchangés).
2. Fait une mise à jour OTA (recompilation pour avoir une nouvelle empreinte).
3. Vérifie que la configuration de test est toujours là.
4. Restaure la vitesse/le format d'origine.

ATTENTION : la carte redémarre 3 fois et la liaison RTU change de vitesse pendant le test
(quelques dizaines de secondes) : à éviter quand l'équipement RS485 est en service.

Exemple : python tools/test_config_ota.py 192.168.1.71
"""
import os, subprocess, sys
from gwtest import Gateway, parser, SERIAL_FORMATS

p = parser(__doc__.splitlines()[0])
args = p.parse_args()
gw = Gateway(args.ip, args.password)

def rtu(page):
    baud, fmt = page["rtu"].replace(" bauds,", "").split()
    return int(baud), SERIAL_FORMATS.index(fmt)

def show(baud, fmt):
    return "%d bauds, %s" % (baud, SERIAL_FORMATS[fmt])

p0 = gw.page()
orig = rtu(p0)
test = (38400 if orig[0] == 19200 else 19200, 3 if orig[1] == 0 else 0)   # Toujours différent de l'origine
print("Départ : %s | %s | %s" % (p0["rtu"], p0["wifi"], p0["ip"]))

print("=== 1. Enregistrement de %s ===" % show(*test))
st, msg = gw.save_config(p0, baud=test[0], fmt=test[1])
gw.check("Configuration enregistrée", st == 200, msg)
_, p1 = gw.wait_back()
gw.check("Appliquée après redémarrage", p1["rtu"] == show(*test), p1["rtu"])
gw.check("Wi-Fi et adresse IP inchangés", p1["wifi"] == p0["wifi"] and p1["ip"] == p0["ip"], p1["wifi"] + " | " + p1["ip"])

print("=== 2. Mise à jour OTA ===")
r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "test_ota.py"), args.ip,
                    "--password", args.password, "--rebuild", "--gzip"], capture_output=True, text=True, encoding="utf-8")
print("   " + r.stdout.strip().replace("\n", "\n   "))
gw.check("Mise à jour OTA réussie", r.returncode == 0)

p2 = gw.page()
print("=== 3. Après la mise à jour ===")
gw.check("Configuration RTU conservée", p2["rtu"] == show(*test), p2["rtu"])
gw.check("Wi-Fi et adresse IP conservés", p2["wifi"] == p0["wifi"] and p2["ip"] == p0["ip"], p2["wifi"] + " | " + p2["ip"])

print("=== 4. Restauration de %s ===" % show(*orig))
st, msg = gw.save_config(p2, baud=orig[0], fmt=orig[1])
_, p3 = gw.wait_back()
gw.check("Configuration d'origine restaurée", p3["rtu"] == p0["rtu"], p3["rtu"])

raise SystemExit(gw.summary())
