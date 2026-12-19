"""Suivi de la passerelle dans le temps : un relevé de /data toutes les N secondes.

Sert à vérifier la tenue sur la durée (mémoire stable, requêtes servies, âge des registres),
par exemple pendant un test d'horloge décalée (voir README.md).
Exemple : python tools/watch.py 192.168.1.71 --minutes 60 --every 30 --unit 4
Aucun effet sur la carte (lecture de la page /data seulement).
"""
import argparse, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gwtest import Gateway

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument("ip")
p.add_argument("--password", default=os.environ.get("MBGW_PASSWORD", "modbus1234"))
p.add_argument("--minutes", type=float, default=10)
p.add_argument("--every", type=float, default=20, help="secondes entre deux relevés")
p.add_argument("--unit", type=int, help="équipement RTU à suivre (réponses, âge des registres)")
a = p.parse_args()
try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

gw = Gateway(a.ip, a.password)
end = time.time() + a.minutes * 60
prev = None
low = None
while time.time() < end:
    try:
        d = gw.data()
        st = d["st"]
        line = "%s marche=%dj%02dh%02dm mem=%d bloc=%d req=%d rep=%d timeouts=%d occupé=%d erreurs=%d conn=%d" % (
            time.strftime("%H:%M:%S"), d["up"] // 86400, d["up"] // 3600 % 24, d["up"] // 60 % 60,
            d["hp"], d["mb"], st[0], st[1], st[2], st[3], st[4], st[8])
        if prev:
            line += "  (+%d req, +%d rep)" % (st[0] - prev[0], st[1] - prev[1])
        if a.unit:
            dev = {v[0]: v for v in d["dev"]}.get(a.unit)
            ages = [r[3] for r in d.get("reg", []) if r[0] == a.unit]
            line += "  équipement %d : %s" % (a.unit, "%d/%d réponses, %d sans réponse dont %d abîmées, vu il y a %ss" % (
                dev[3], dev[4], dev[7], dev[8], dev[6]) if dev else "absent")
            if ages:
                line += ", %d registres, le plus ancien lu il y a %ss" % (
                    sum(len(r[4]) for r in d["reg"] if r[0] == a.unit), max(ages))
        print(line, flush=True)
        low = d["mb"] if low is None else min(low, d["mb"])
        prev = st
    except Exception as e:
        print(time.strftime("%H:%M:%S"), "ERREUR", e, flush=True)
    time.sleep(a.every)
if low is not None:
    print("Plus petit bloc mémoire libre observé : %d octets" % low)
