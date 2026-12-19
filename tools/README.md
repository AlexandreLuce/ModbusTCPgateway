# Scripts de test de la passerelle

Tests par le réseau (Wi-Fi), sans USB. Python 3, bibliothèque standard uniquement
(le Python de PlatformIO convient : `~/.platformio/penv/Scripts/python.exe`).

Le mot de passe admin se passe avec `--password` ou la variable `MBGW_PASSWORD`
(défaut : `modbus1234`). Sur l'AP de secours, l'adresse est `192.168.4.1`.

| Script | Ce qu'il fait | Effet sur la carte |
|---|---|---|
| `test_gateway.py IP` | Page web, recherche Wi-Fi, réponses Modbus TCP (esclave absent → 0x0B, ID de transaction 0, unit ID invalide → 0x0A), liste des équipements RS485, recherche d'équipements sur 245-247 (`--scan A-B` pour une autre plage, `--scan non` pour l'ignorer), compteurs, mémoire | Aucun (lectures seulement) |
| `test_gateway.py IP --unit N --register R` | En plus : lecture du registre R (défaut 0, qui doit exister) sur l'esclave RTU n°N réellement branché | Aucun (lecture) |
| `test_gateway.py IP --broadcast` | En plus : diffusion (unit 0) → accusé 0x05 | **Écrit 0x1234 dans le registre 1 de tous les esclaves** : seulement sans équipement (ignoré automatiquement si un équipement a répondu sur le bus) |
| `test_ota.py IP --negative-only` | OTA refusée : fichier invalide, firmware de l'autre carte (si la carte est en 0.10.0 ou plus : un firmware plus ancien ne le refuserait pas), sans jeton, sans mot de passe | Aucun |
| `test_ota.py IP --rebuild --gzip` | Cas refusés + vraie mise à jour OTA, vérifie que le nouveau firmware tourne | Recompile, met à jour, redémarre |
| `stress_test.py IP --unit N --start R --count C` | Essai de robustesse (~22 min avec l'endurance par défaut, `--endurance 0` pour ~12 min) : charge Modbus (3 clients + requêtes enchaînées), charge web, trop de connexions, trames invalides, client qui ne lit pas ses réponses, endurance, puis récupération. Suit la mémoire, la pile, la boucle la plus lente (par phase depuis 0.9.1), les débordements série, les connexions perdues, l'absence de redémarrage ; `--json` enregistre tout | Lectures seulement (fonction 03 sur les registres R à R+C-1, qui doivent exister) ; les autres clients reçoivent des « occupé » pendant l'essai |
| `usb_flash.py` | Premier chargement d'une nouvelle carte par USB : lit la puce, sauvegarde toute sa flash dans `backup/` (`--no-backup` pour une carte neuve), efface, charge le firmware, affiche l'adresse IP obtenue | **Remplace le firmware de la carte** (l'ancien reste dans la sauvegarde) ; rien n'est envoyé sur le bus RS485 |
| `watch.py IP --minutes 60 --unit N` | Relevé régulier : mémoire, requêtes servies, équipement N, âge de ses registres | Aucun (lecture de /data) |
| `test_config_ota.py IP` | Vérifie qu'une broche DE/RE interdite est refusée, enregistre une config RTU de test (vitesse, format et, depuis 0.10.1, broche DE/RE), OTA, vérifie qu'elle est conservée, restaure l'origine | 3 redémarrages, vitesse RTU modifiée pendant le test ; la broche DE/RE de test (D1 sur le D1 mini Pro) change d'état à chaque émission : rien d'autre ne doit y être relié |

Les tests réessaient automatiquement quand la passerelle répond « occupé » (0x06) :
un autre client Modbus du réseau peut l'interroger en même temps.

Exemple : `python tools/test_gateway.py 192.168.1.71 --unit 4 --register 20482`

Les tests « esclave absent » laissent l'adresse 247 dans la table des équipements. Elle n'est pas listée
dans l'onglet Accueil, puisqu'elle n'a jamais répondu, et la passerelle la retire 5 minutes après la dernière requête.

## Test du passage à 0 de l'horloge (fonctionnement sur plusieurs mois)

`millis()` repasse à 0 tous les 49,7 jours, et l'horodatage des registres (16 bits) toutes les 18 h.
Pour vérifier le comportement sans attendre, on compile un firmware dont l'horloge est décalée
(voir `src/clock.h`). Le passage a lieu 5 minutes après le démarrage :

```sh
# A : 24,8 jours (limite des calculs signés) + horodatage 16 bits
PLATFORMIO_BUILD_FLAGS="-DTEST_CLOCK_OFFSET_MS=2147183648UL -DTEST_UPTIME_OFFSET_S=65236UL" pio run
python tools/test_ota.py IP
python tools/watch.py IP --minutes 8 --unit N
# B : 49,7 jours (millis() repasse à 0), temps de marche affiché ~1 an
PLATFORMIO_BUILD_FLAGS="-DTEST_CLOCK_OFFSET_MS=4294667296UL -DTEST_UPTIME_OFFSET_S=31535700UL" pio run
# ... puis réinstaller le firmware normal : pio run && python tools/test_ota.py IP
```

Avant et après le passage, les requêtes doivent rester servies au même rythme, et l'âge des registres
doit rester de quelques secondes. Ne laissez jamais un firmware de test installé.
