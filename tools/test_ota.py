"""Test de la mise à jour OTA par le Wi-Fi (page web /update).

1. Cas refusés : fichier invalide, firmware de l'autre carte, jeton anti-CSRF absent, sans mot de passe
   -> pas de redémarrage.
2. Mise à jour réelle, puis vérification que le NOUVEAU firmware tourne (empreinte affichée dans la page).

Le firmware envoyé doit différer de celui de la carte : --rebuild recompile web.cpp pour changer l'empreinte.
Le code installé reste celui du projet. La carte redémarre.

Exemples :
  python tools/test_ota.py 192.168.1.71 --rebuild --gzip
  python tools/test_ota.py 192.168.1.71 --firmware chemin/firmware.bin
"""
import gzip, os, re, shutil, subprocess
from gwtest import Gateway, parser, firmware_tag, uptime_s, FIRMWARE, PROJECT

p = parser(__doc__.splitlines()[0])
p.add_argument("--firmware", default=FIRMWARE, help="fichier .bin ou .bin.gz (défaut : dernier firmware compilé)")
p.add_argument("--rebuild", action="store_true", help="recompile le projet (nouvelle empreinte) avant l'envoi")
p.add_argument("--gzip", action="store_true", help="envoie le firmware compressé (.bin.gz)")
p.add_argument("--negative-only", action="store_true", help="seulement les cas refusés (pas de mise à jour)")
args = p.parse_args()
gw = Gateway(args.ip, args.password)

if args.rebuild:
    pio = shutil.which("pio") or os.path.expanduser("~/.platformio/penv/Scripts/pio.exe")
    obj = os.path.join(os.path.dirname(FIRMWARE), "src", "web.cpp.o")
    if os.path.exists(obj): os.remove(obj)   # L'empreinte vient de __DATE__ __TIME__ de web.cpp
    print("Compilation...")
    subprocess.run([pio, "run", "-d", PROJECT], check=True, stdout=subprocess.DEVNULL)

data = open(args.firmware, "rb").read()
name = os.path.basename(args.firmware)
if args.gzip and data[:2] != b"\x1f\x8b":
    data, name = gzip.compress(data, 9), name + ".gz"
expected = firmware_tag(data)

p0 = gw.page()
print("Carte : %s, empreinte %s, en marche depuis %s" % (p0["firmware"], p0["tag"], p0["uptime"]))

print("=== Cas refusés ===")
st, msg, _ = gw.ota(b"\x00" * 50000, "pas_un_firmware.bin", p0["token"])
gw.check("Fichier invalide refusé", st == 400 and "conserv" in msg, msg)
# Firmware de l'autre carte : en-tête d'image ESP32-S3 envoyé à un ESP8266, ou l'inverse. Seulement si le firmware
# de la carte contrôle l'en-tête (page « vX.Y.Z pour ESP8266 », depuis la 0.10.0) : un firmware plus ancien
# l'accepterait et installerait une image qui ne démarre pas (carte à recharger par l'USB).
board = re.search(r"v[\d.]+ pour (ESP8266|ESP32-S3-ETH) \(", p0["html"])
if board:
    esp32 = board.group(1) == "ESP32-S3-ETH"
    other = bytes.fromhex("e9060240" "6c5d3740" "ee000000" "09000000") if not esp32 else \
            bytes.fromhex("e9020240" "80f41040" "00f01040" "600d0000")
    st, msg, _ = gw.ota(other + b"\xff" * 50000, "firmware.bin", p0["token"])
    gw.check("Firmware de l'autre carte refusé", st == 400 and "prévu" in msg, msg)
    st, msg, _ = gw.ota(b"\xff" * 1000, "esp32s3-eth-firmware.bin.gz" if esp32 else "esp32s3-eth-firmware.bin", p0["token"])
    gw.check("Fichier d'une autre carte refusé (nom)", st == 400 and ("ESP32" in msg or "esp32" in msg), msg)
else:
    print("  (firmware de la carte sans contrôle de l'en-tête, avant 0.10.0 : pas d'essai avec le firmware de l'autre carte)")
st, msg, _ = gw.ota(data, name, None)
gw.check("Sans jeton anti-CSRF refusé", st == 400 and "expirée" in msg, msg)
st, _, _ = gw.ota(data, name, p0["token"], auth=False)
gw.check("Sans mot de passe refusé", st == 401, st)
p1 = gw.page()
gw.check("Pas de redémarrage, firmware inchangé", p1["tag"] == p0["tag"] and uptime_s(p1["uptime"]) >= uptime_s(p0["uptime"]), p1["uptime"])

if not args.negative_only:
    print("=== Mise à jour %s (%d octets, empreinte attendue %s) ===" % (name, len(data), expected))
    if expected == p0["tag"]:
        print("ATTENTION : même empreinte que la carte, utiliser --rebuild pour prouver que le nouveau firmware tourne")
    st, msg, dt = gw.ota(data, name, p1["token"])
    gw.check("Envoi accepté", st == 200 and "réussie" in msg, "%s (%.1f s)" % (msg, dt))
    back, p2 = gw.wait_back()
    gw.check("Passerelle de retour", True, "%.0f s, en marche depuis %s" % (back, p2["uptime"]))
    gw.check("Nouveau firmware actif", p2["tag"] == expected, p2["tag"])

raise SystemExit(gw.summary())
