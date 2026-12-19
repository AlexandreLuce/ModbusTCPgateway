"""Premier chargement par USB d'une nouvelle carte : sauvegarde de sa flash, effacement, firmware, adresse IP.

  1. trouve la carte (port série USB d'un ESP8266 ; --port COMx s'il y en a plusieurs) ;
  2. lit la puce : modèle, adresse MAC, taille réelle de la flash (ESP8266 avec 4 Mo au moins) ;
  3. sauvegarde toute la flash dans backup/<MAC>_<date>.bin (lecture vérifiée par esptool).
     Pour remettre l'ancien firmware : esptool.py --port COMx write_flash 0 backup/<fichier>.bin
     La sauvegarde peut contenir les identifiants Wi-Fi de l'ancien firmware : elle n'est jamais versionnée ;
  4. efface la flash, seulement si la sauvegarde est complète, puis charge le firmware compilé (pio) ;
  5. lit le démarrage sur le port série et affiche l'adresse IP obtenue (ou l'AP de secours).

Après le chargement, la carte démarre avec la configuration par défaut (Wi-Fi de include/secrets.h, DHCP,
9600 bauds 8E1) et n'envoie rien sur le bus RS485 tant qu'aucun client ne l'interroge.
Exemple : python tools/usb_flash.py            (ou --no-backup pour une carte neuve, sans rien à garder)
"""
import argparse, datetime, os, re, subprocess, sys, time

import serial
import serial.tools.list_ports

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PIO_HOME = os.path.join(os.path.expanduser("~"), ".platformio")
ESPTOOL = os.path.join(PIO_HOME, "packages", "tool-esptoolpy", "esptool.py")
PIO = os.path.join(PIO_HOME, "penv", "Scripts" if os.name == "nt" else "bin", "pio")
USB_UART = {0x10C4: "CP210x", 0x1A86: "CH340", 0x0403: "FTDI"}   # Convertisseurs USB-série des cartes ESP8266

p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
p.add_argument("--port", help="port série de la carte (détecté automatiquement s'il n'y en a qu'un)")
p.add_argument("--no-backup", action="store_true", help="ne pas sauvegarder la flash actuelle (carte neuve)")
p.add_argument("--wait", type=float, default=150, help="secondes d'attente de l'adresse IP après le chargement")
a = p.parse_args()
if hasattr(sys.stdout, "reconfigure"): sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def stop(msg):
    print("ARRÊT : " + msg)
    sys.exit(1)


def run(cmd, check=True):
    print("$ " + " ".join(os.path.basename(c) if i == 1 and c == ESPTOOL else c for i, c in enumerate(cmd)), flush=True)
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    if check and r.returncode:
        print(r.stdout[-2000:])
        stop("la commande a échoué (code %d)" % r.returncode)
    return r.stdout


def esptool(*args, baud=115200):
    return run([sys.executable, ESPTOOL, "--port", port, "--baud", str(baud)] + list(args))


# 1. Carte
if a.port:
    port = a.port
else:
    found = [c for c in serial.tools.list_ports.comports() if c.vid in USB_UART]
    if not found: stop("aucune carte ESP8266 détectée en USB (câble de données ? pilote CP210x/CH340 ?)")
    if len(found) > 1: stop("plusieurs cartes branchées (%s) : précisez --port" % ", ".join(c.device for c in found))
    port = found[0].device
    print("Carte détectée sur %s (%s)" % (port, USB_UART[found[0].vid]))

# 2. Puce et flash
out = esptool("flash_id")
chip = (re.search(r"Chip is (\S+)", out) or [None, "?"])[1]
mac = (re.search(r"MAC: ([0-9a-f:]{17})", out) or [None, None])[1]
size = (re.search(r"Detected flash size: (\d+)MB", out) or [None, None])[1]
print("Puce %s, MAC %s, flash %s Mo" % (chip, mac, size))
if not chip.startswith("ESP8266"): stop("ce firmware est pour ESP8266 (puce lue : %s)" % chip)
if not mac or not size: stop("lecture de la puce incomplète")
if int(size) < 4: stop("flash de %s Mo : il en faut 4 (firmware + place pour l'OTA)" % size)

# 3. Sauvegarde
if not a.no_backup:
    os.makedirs(os.path.join(ROOT, "backup"), exist_ok=True)
    path = os.path.join(ROOT, "backup", "%s_%s.bin" % (mac.replace(":", ""), datetime.datetime.now().strftime("%Y%m%d-%H%M")))
    n = int(size) << 20
    print("Sauvegarde de la flash (%d Mo) dans %s ..." % (int(size), os.path.relpath(path, ROOT)), flush=True)
    esptool("read_flash", "0", hex(n), path, baud=921600)
    if not os.path.isfile(path) or os.path.getsize(path) != n: stop("sauvegarde incomplète : rien n'a été effacé")
    print("Sauvegarde complète : %d octets" % os.path.getsize(path))

# 4. Effacement et firmware
esptool("erase_flash")
os.chdir(ROOT)
run([PIO, "run", "-t", "upload", "--upload-port", port])
print("Firmware chargé")

# 5. Démarrage : adresse IP
with serial.Serial(port, 115200, timeout=0.5) as s:
    s.dtr = False; s.rts = True; time.sleep(0.1); s.rts = False   # Redémarrage normal (GPIO0 haut)
    t0, buf = time.time(), ""
    while time.time() - t0 < a.wait:
        buf += s.read(256).decode("utf-8", "replace")
        *lines, buf = buf.split("\n")
        for l in lines:
            l = l.strip()
            if l.startswith(("Passerelle Modbus", "Démarrage", "Connexion à", "Wi-Fi", "AP de secours", "Pas de Wi-Fi")):
                print("  carte : " + l)
            m = re.search(r"Wi-Fi connecté, IP : ([\d.]+)", l)
            if m:
                print("\nPasserelle en ligne : http://%s/  (admin / mot de passe par défaut)" % m.group(1))
                sys.exit(0)
            if l.startswith("AP de secours actif"):
                print("\nWi-Fi par défaut injoignable : connectez-vous à l'AP de secours indiqué ci-dessus")
                sys.exit(0)
print("\nAdresse IP non vue en %d s : vérifiez le Wi-Fi par défaut (include/secrets.h)" % a.wait)
sys.exit(1)
