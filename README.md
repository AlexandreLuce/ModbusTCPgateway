# Passerelle Modbus TCP → RTU (ESP8266)

[![Compilation](https://github.com/AlexandreLuce/ModbusTCPgateway/actions/workflows/build.yml/badge.svg)](https://github.com/AlexandreLuce/ModbusTCPgateway/actions/workflows/build.yml)

Firmware pour Wemos D1 mini Pro (ESP8266) : il reçoit les requêtes Modbus TCP par le Wi-Fi et les transmet
à des équipements Modbus RTU sur un bus RS485.

<p align="center"><img src="docs/img/interface-accueil.png" alt="Page d'accueil de l'interface web : réussite des requêtes, équipements en ligne, signal Wi-Fi, équipements RS485 et connexion" width="820"></p>

- **Serveur Modbus TCP** sur le port 502 : 4 connexions simultanées (même depuis une seule IP).
  Les requêtes attendent dans une file de 8, et chaque réponse repart sur la connexion d'origine.
  Quand les 4 emplacements sont pris, une connexion inactive depuis plus de 30 s cède sa place ;
  un client actif n'est jamais coupé.
- **Bus RS485** : une requête à la fois, 3 équipements ou plus. La passerelle laisse 5 ms de silence entre une
  réponse et la requête suivante, en plus des 3,5 caractères de la norme : certains équipements, comme les PAC
  LG Therma V, ignorent une requête qui suit leur réponse de trop près. Une lecture dont la réponse arrive abîmée
  (octets perdus à la réception série) est relue une fois aussitôt. Les exceptions standard sont renvoyées au client :
  `0x0B` si l'esclave ne répond pas, `0x06` si la passerelle est occupée, `0x0A` pour une adresse invalide,
  `0x05` après une diffusion.
- **Page web**, en quatre onglets :
  - *Accueil* : réussite des requêtes, équipements en ligne, signal Wi-Fi, débit, équipements du bus, connexion ;
  - *Registres* : valeurs lues par les clients (affichage par équipement, paires en Float32 ou entiers 32 bits)
    et lecture à la demande. Pour une PAC LG Therma V (RS485 intégré, 9600 8N1), le choix « PAC LG Therma V »
    en haut de la fiche de l'équipement affiche les valeurs avec leur nom et leur unité : fonctionnement, eau,
    consignes, circuit frigorifique. La page demande alors elle-même les lectures nécessaires, en lecture seule.
    Le choix est mémorisé par le navigateur ;
  - *Diagnostic* : compteurs, mémoire et pile, boucle la plus lente, détail des échecs par équipement,
    recherche d'équipements ;
  - *Réglages* : Wi-Fi, IP, liaison série, mot de passe, mise à jour du firmware par le Wi-Fi (OTA), redémarrage.

  Les pages sont envoyées par morceaux qui tiennent dans le petit tampon TCP de l'ESP8266 (1 Ko). En attendant
  que le navigateur accuse réception, la passerelle continue de servir le bus et les clients Modbus TCP :
  une page lente ou un paquet Wi-Fi perdu ne les retarde plus. La page signale une passerelle injoignable
  ou redémarrée, et s'arrête d'actualiser quand son onglet est caché.
- **Conçue pour fonctionner sans surveillance**. La passerelle n'utilise que des durées calculées par différence,
  si bien qu'elle continue de fonctionner quand `millis()` repasse à 0 au bout de 49,7 jours, et ses compteurs
  sont sur 64 bits. Elle comporte aussi :
  - un AP de secours, qui s'ouvre après 2 minutes sans Wi-Fi ;
  - un mode sans échec, qui garde l'OTA disponible après 3 plantages consécutifs ;
  - un redémarrage automatique si la mémoire reste fragmentée pendant 5 minutes ;
  - le keep-alive TCP, qui libère les connexions des clients disparus.

## Interface web

Même présentation que [MqttAirQSensor](https://github.com/AlexandreLuce/MqttAirQSensor), adaptée au téléphone.
La page ne charge rien depuis Internet. Sur le réseau local, elle demande l'utilisateur `admin` et le mot de passe
administrateur.

| Accueil | Registres d'une PAC LG Therma V |
|---|---|
| <img src="docs/img/interface-accueil.png" alt="Onglet Accueil" width="400"> | <img src="docs/img/interface-pac-lg.png" alt="Onglet Registres : valeurs de la PAC LG Therma V avec leur nom et leur unité" width="400"> |

## Matériel

Il faut un module RS485 à contrôle automatique du sens : le firmware ne pilote pas de broche DE/RE.

**Module alimenté en 3,3 V** (MAX3485, ou module « 3,3–5 V » alimenté en 3,3 V) : câblage direct.

| ESP8266 (D1 mini Pro) | Module RS485 |
|---|---|
| D6 (GPIO12) | RO / RX |
| D5 (GPIO14) | DI / TX |
| 3V3 | VCC |
| GND | GND |

**Module alimenté en 5 V** (MAX485) : sa sortie RO est en 5 V, alors que les entrées de l'ESP8266 sont prévues
pour 3,3 V. Passez par un convertisseur de niveaux bidirectionnel (BSS138, 3,3 V ↔ 5 V), qui protège D6 :

![Câblage avec convertisseur de niveaux : D5 et D6 vers LV1 et LV2, HV1 et HV2 vers DI et RO du module RS485 alimenté en 5 V, bus A/B vers l'équipement](docs/cablage-convertisseur-niveaux.svg)

Sur le bus, reliez A+ et B− en paire torsadée, avec une résistance de 120 Ω entre A et B à chaque extrémité
(souvent un cavalier sur le module). Le nom des broches varie : sur certains modules, l'entrée DI est marquée
TXD et se relie au TX de la carte (D5).

La flash fait 4 Mo : `platformio.ini` utilise `eagle.flash.4m2m.ld`, qui est nécessaire à l'OTA.

## Compilation

1. Installer [PlatformIO](https://platformio.org/).
2. Copier `include/secrets.example.h` en `include/secrets.h`, puis y mettre le réseau Wi-Fi et le mot de passe
   administrateur par défaut. Ce fichier n'est pas versionné.
3. Lancer `pio run`. Ensuite :
   - premier flash par USB : `pio run -t upload` ;
   - mises à jour suivantes : par la page web, onglet *Réglages*.

Sans `secrets.h`, le firmware compile sans réseau configuré : l'AP de secours s'ouvre au démarrage.

## Première utilisation

- **Réseau Wi-Fi configuré** : la page est à l'adresse obtenue par DHCP, `http://<ip>/`.
  L'utilisateur est `admin`, avec le mot de passe administrateur.
- **Wi-Fi absent pendant 2 minutes** : la passerelle ouvre l'AP `ModbusGW-XXXXXX`, avec le mot de passe administrateur.
  La page est alors sur `http://192.168.4.1/`. La passerelle réessaie le réseau configuré toutes les 2 minutes.
- **Après l'installation** : réservez l'adresse IP dans la box (bail DHCP fixe) ou passez en IP statique,
  pour que les clients Modbus la retrouvent.
- **Mot de passe** : changez le mot de passe administrateur par défaut.

## Tests

Le dossier [tools/](tools/) contient les scripts de test (Python 3, bibliothèque standard seule) :
- page web et Modbus TCP ;
- OTA, y compris les cas refusés ;
- conservation de la configuration après une mise à jour ;
- franchissement du retour à 0 de l'horloge ;
- essai de robustesse : charge, abus, endurance (`stress_test.py`).

Voir [tools/README.md](tools/README.md).

## Contribuer

Les contributions sont acceptées sous le [Developer Certificate of Origin](DCO) : chaque commit doit être signé
avec `git commit -s`. Voir [CONTRIBUTING.md](CONTRIBUTING.md).

## Licence

[MIT](LICENSE). Bibliothèques utilisées :
- [modbus-esp8266](https://github.com/emelianov/modbus-esp8266) (BSD-3-Clause) ;
- cœur Arduino ESP8266 et EspSoftwareSerial (LGPL-2.1).
