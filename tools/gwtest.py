"""Fonctions communes aux scripts de test de la passerelle (Python 3, bibliothèque standard uniquement)."""
import argparse, base64, gzip, json, os, re, socket, struct, sys, time, uuid
import urllib.error, urllib.parse, urllib.request

PROJECT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIRMWARE = os.path.join(PROJECT, ".pio", "build", "d1_mini_pro", "firmware.bin")
SERIAL_FORMATS = ["8N1", "8E1", "8O1", "8N2"]   # Même ordre que l'enum SerialFormat (config.h)

# Console Windows : affichage correct des accents
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def parser(description):
    p = argparse.ArgumentParser(description=description)
    p.add_argument("ip", help="adresse IP de la passerelle (ex. 192.168.1.71, ou 192.168.4.1 sur l'AP de secours)")
    p.add_argument("--password", default=os.environ.get("MBGW_PASSWORD", "modbus1234"),
                   help="mot de passe admin (défaut : variable MBGW_PASSWORD, sinon modbus1234)")
    return p


class Gateway:
    def __init__(self, ip, password):
        self.ip = ip
        self.auth = "Basic " + base64.b64encode(("admin:" + password).encode()).decode()
        self.results = []

    # ---------- Résultats ----------
    def check(self, name, ok, detail=""):
        self.results.append(bool(ok))
        print(("PASS " if ok else "FAIL ") + name + (" -- " + str(detail) if detail != "" else ""))

    def summary(self):
        n_ok, n = sum(self.results), len(self.results)
        print("\n%d/%d tests réussis" % (n_ok, n))
        return 0 if n_ok == n else 1

    # ---------- HTTP ----------
    def http(self, path, auth=True, data=None, headers=None, timeout=10):
        req = urllib.request.Request("http://%s%s" % (self.ip, path), data=data, method="POST" if data is not None else "GET")
        if auth: req.add_header("Authorization", self.auth)
        for k, v in (headers or {}).items(): req.add_header(k, v)
        try:
            r = urllib.request.urlopen(req, timeout=timeout)
            return r.status, dict(r.headers), r.read()
        except urllib.error.HTTPError as e:
            return e.code, dict(e.headers), e.read()

    def page(self):
        """Lit la page d'accueil : jeton, empreinte du firmware, état et formulaire."""
        st, _, body = self.http("/")
        if st != 200: raise RuntimeError("page / : HTTP %d (mot de passe ?)" % st)
        h = body.decode("utf-8", "replace")
        g = lambda p: (re.search(p, h) or [None, None])[1]
        info = {k: g(p) for k, p in {
            "token": r'name="t" value="([0-9a-f]+)"', "tag": r's\.css\?v=(\w+)',
            "rtu": r'(?:Modbus|Liaison) RTU</td><td[^>]*>([^<]+)', "wifi": r'Wi-Fi</td><td[^>]*>([^<]+)',
            "ip": r'Adresse IP</td><td[^>]*>([^<]+)', "uptime": r'En marche depuis</td><td[^>]*>([^<]+)',
            "firmware": r'Firmware</td><td[^>]*>([^<]+)'}.items()}
        info["form"] = {k: g(r'name="%s"[^>]*?value="([^"]*)"' % k) for k in ("ssid", "ip", "gw", "mask", "dns")}
        info["dhcp"] = "1" if re.search(r'name="dhcp" value="1" checked', h) else "0"
        # Broche DE/RE (depuis 0.10.1) : valeur choisie et broches proposées, None avant
        sel = re.search(r'<select name="de">(.*?)</select>', h)
        opts = re.findall(r'<option( selected)? value="(\d+)"( selected)?', sel[1]) if sel else []
        info["de_options"] = [int(a[1]) for a in opts] if sel else None
        info["de"] = next((int(a[1]) for a in opts if a[0] or a[2]), 0) if sel else None
        info["rx_pin"] = int(g(r'RX = (?:D\d \()?GPIO(\d+)') or 0) or None
        # Libellés de la page (entre parenthèses : libellé des versions avant 0.9.0)
        labels = {"Timeouts RTU": r"(?:Timeouts RTU|Échecs \(pas de réponse\))"}
        for k in ["Requêtes transmises", "Réponses", "Timeouts RTU", "Refus (occupé)", "Erreurs", "Diffusions", "Mémoire libre"]:
            v = g(labels.get(k, re.escape(k)) + r"</td><td[^>]*>(\d+)")
            info[k] = int(v) if v is not None else None
        info["html"] = h
        return info

    def data(self):
        """Données en direct de la page (/data, JSON)."""
        st, _, body = self.http("/data")
        if st != 200: raise RuntimeError("/data : HTTP %d" % st)
        return json.loads(body)

    def device(self, addr):
        """Entrée de l'équipement dans /data : [adresse, état, exception, réponses, requêtes, ms, âge,
        sans réponse, dont abîmées] ou None. État : 1 répond, 2 exception, 3 muet, 4 réponse abîmée."""
        return next((d for d in self.data()["dev"] if d[0] == addr), None)

    def wait_back(self, t_max=60):
        """Attend le retour de la passerelle après un redémarrage ; renvoie (durée, page)."""
        t0 = time.time(); time.sleep(4)
        while time.time() - t0 < t_max:
            try: return time.time() - t0, self.page()
            except Exception: time.sleep(1)
        raise RuntimeError("la passerelle ne revient pas après %d s" % t_max)

    def save_config(self, page, **fields):
        """Enregistre la configuration (formulaire de la page) en modifiant seulement les champs donnés."""
        f = dict(page["form"]); f.update(t=page["token"], dhcp=page["dhcp"], admin="")
        f["pass"] = ""                                 # Vide = mot de passe Wi-Fi inchangé
        f.update({k: str(v) for k, v in fields.items()})
        st, _, body = self.http("/save", data=urllib.parse.urlencode(f).encode(),
                                headers={"Content-Type": "application/x-www-form-urlencoded"})
        return st, _message(body)

    def ota(self, data, filename, token, auth=True):
        """Envoie un firmware comme le formulaire de la page ; renvoie (code HTTP, message, durée)."""
        b = uuid.uuid4().hex
        body = (('--%s\r\nContent-Disposition: form-data; name="firmware"; filename="%s"\r\n'
                 'Content-Type: application/octet-stream\r\n\r\n') % (b, filename)).encode() + data + ("\r\n--%s--\r\n" % b).encode()
        t0 = time.time()
        st, _, resp = self.http("/update" + ("?t=" + token if token else ""), auth=auth, data=body, timeout=120,
                                headers={"Content-Type": "multipart/form-data; boundary=" + b})
        return st, _message(resp), time.time() - t0

    # ---------- Modbus TCP ----------
    def modbus(self):
        s = socket.create_connection((self.ip, 502), timeout=5)
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return s


def _message(body):
    m = re.search(r'class="msg \w+">(.*?)</div>', body.decode("utf-8", "replace"), re.S)
    return re.sub(r"<[^>]+>|&nbsp;", " ", m.group(1)).strip() if m else ""


def mb_send(sock, tid, unit, pdu):
    sock.sendall(struct.pack(">HHHB", tid, 0, len(pdu) + 1, unit) + pdu)


def mb_recv(sock, timeout=3.0):
    sock.settimeout(timeout)
    buf = b""
    while len(buf) < 7:
        c = sock.recv(7 - len(buf))
        if not c: raise ConnectionError("connexion fermée par la passerelle")
        buf += c
    tid, proto, ln, unit = struct.unpack(">HHHB", buf)
    pdu = b""
    while len(pdu) < ln - 1:
        c = sock.recv(ln - 1 - len(pdu))
        if not c: raise ConnectionError("connexion fermée par la passerelle")
        pdu += c
    return tid, proto, unit, pdu


def uptime_s(text):
    """'1j 02h 03m 04s' -> secondes"""
    d, h, m, s = (int(x) for x in re.findall(r"\d+", text))
    return ((d * 24 + h) * 60 + m) * 60 + s


def firmware_version():
    with open(os.path.join(PROJECT, "src", "gateway.h"), encoding="utf-8") as f:
        return re.search(r'#define FW_VERSION "([^"]+)"', f.read()).group(1)


def firmware_tag(data):
    """Empreinte que le firmware affichera dans la page (FNV-1a de __DATE__ __TIME__ de web.cpp)."""
    if data[:2] == b"\x1f\x8b": data = gzip.decompress(data)
    m = re.search(rb"[A-Z][a-z]{2} [ \d]\d \d{4}\d\d:\d\d:\d\d", data)
    if not m: return None
    h = 2166136261
    for c in m.group(0): h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return "%08x" % h
