# Passerelle Modbus TCP → RTU (ESP8266, ESP32-S3-ETH)

[![Compilation](https://github.com/AlexandreLuce/ModbusTCPgateway/actions/workflows/build.yml/badge.svg)](https://github.com/AlexandreLuce/ModbusTCPgateway/actions/workflows/build.yml)

Firmware de passerelle Modbus : il reçoit les requêtes Modbus TCP par le réseau et les transmet à des équipements
Modbus RTU sur un bus RS485. Deux cartes au choix :

| Carte | Réseau | Firmware |
|---|---|---|
| **Wemos D1 mini Pro** (ESP8266) | Wi-Fi | `firmware.bin`, `firmware.bin.gz` |
| **Waveshare [ESP32-S3-ETH](https://www.waveshare.com/esp32-s3-eth.htm)** (ESP32-S3) | Ethernet (W5500), Wi-Fi en relais | `esp32s3-eth-firmware.bin`, `esp32s3-eth-factory.bin` |

Les deux cartes ont la même page web et les mêmes fonctions.

> **In English:** Modbus TCP to Modbus RTU (RS485) gateway firmware for a Wemos D1 mini Pro (ESP8266, Wi-Fi) or a
> Waveshare ESP32-S3-ETH (W5500 Ethernet, Wi-Fi fallback). It serves Modbus TCP on port 502 to several clients at
> once and queues their requests to the RS485 bus. The built-in web interface (in French) shows live register values,
> with device profiles for the LG Therma V heat pump, the WAGO 879-3020 energy meter and the Growatt SPF 6000 ES Plus
> inverter. Ready-to-flash binaries are in the
> [releases](https://github.com/AlexandreLuce/ModbusTCPgateway/releases/latest).

<p align="center"><img src="docs/img/interface-accueil.png" alt="Page d'accueil de l'interface web : réussite des requêtes, équipements en ligne, signal Wi-Fi, équipements RS485 et connexion" width="820"></p>

- **Serveur Modbus TCP** sur le port 502 : 4 connexions simultanées sur l'ESP8266, 8 sur l'ESP32-S3 (même depuis
  une seule IP). Les requêtes attendent dans une file de 8, et chaque réponse repart sur la connexion d'origine.
  Quand tous les emplacements sont pris, une connexion inactive depuis plus de 30 s cède sa place ;
  un client actif n'est jamais coupé.
- **Bus RS485** : une requête à la fois, 3 équipements ou plus. La passerelle laisse 5 ms de silence entre une
  réponse et la requête suivante, en plus des 3,5 caractères de la norme : certains équipements, comme les PAC
  LG Therma V, ignorent une requête qui suit leur réponse de trop près. Une lecture dont la réponse arrive abîmée
  (octets perdus à la réception série) est relue une fois aussitôt. Les exceptions standard sont renvoyées au client :
  `0x0B` si l'esclave ne répond pas, `0x06` si la passerelle est occupée, `0x0A` pour une adresse invalide,
  `0x05` après une diffusion. Module RS485 à direction automatique, ou à broche DE/RE choisie dans les réglages.
- **Ethernet et Wi-Fi** (ESP32-S3-ETH) : câble branché, la passerelle utilise l'Ethernet et coupe le Wi-Fi.
  Sans câble, elle passe au Wi-Fi configuré, puis ouvre son AP de secours si aucun des deux n'est disponible.
- **Page web**, en quatre onglets :
  - *Accueil* : réussite des requêtes, équipements en ligne, signal Wi-Fi ou liaison Ethernet, débit,
    équipements du bus, connexion ;
  - *Registres* : valeurs lues par les clients (affichage par équipement, paires en Float32 ou entiers 32 bits)
    et lecture à la demande. Une **fiche d'appareil**, choisie en haut de la fiche de l'équipement, affiche les
    valeurs avec leur nom et leur unité ; la page demande alors elle-même les lectures nécessaires.
    Le choix est mémorisé par le navigateur.

    Les **réglages d'usage** se modifient depuis la fiche : bouton *Modifier* à côté de la valeur, liste ou valeur
    bornée, confirmation, puis écriture (fonction 05 ou 06). La page affiche le résultat : écrit, refusé par
    l'équipement avec le motif, ou sans réponse. L'équipement est ensuite relu, pour montrer la valeur réellement
    prise. Une écriture n'est jamais répétée automatiquement. La liaison de l'appareil (adresse, vitesse), les
    paramètres de batterie et les remises à zéro ne sont pas proposés. Fiches disponibles :
    - *PAC LG Therma V* (RS485 intégré, 9600 8N1) : fonctionnement, eau, consignes, circuit frigorifique.
      Réglages : marche du chauffage, eau chaude, mode silencieux, mode, consignes du circuit 1 et de l'eau chaude ;
    - *Compteur WAGO 879-3020* (9600 8E1 par défaut) : tensions, courants, puissances, énergies importée
      et exportée, tarifs. Réglages : tarif actif, orientation de l'écran, codes OBIS ; liaison en lecture seule ;
    - *Growatt SPF 6000 ES Plus* (9600 8N1) : état, batterie, panneaux solaires, réseau, sortie, énergies.
      Réglages : priorité de la sortie, source de charge, plages horaires du réseau, entrée AC, redémarrages,
      buzzer, courants de charge. L'onduleur demande 850 ms entre deux requêtes et 45 registres au plus par
      requête : la page lit en trois requêtes espacées d'une seconde ;
  - *Diagnostic* : compteurs, mémoire et pile, boucle la plus lente, détail des échecs par équipement,
    recherche d'équipements ;
  - *Réglages* : **nom de la passerelle** (titre de la page et nom d'hôte sur le réseau), Wi-Fi, IP, liaison série,
    mot de passe, mise à jour du firmware par le réseau (OTA), redémarrage.

  Sur l'ESP8266, les pages sont envoyées par morceaux qui tiennent dans son petit tampon TCP (1 Ko). En attendant
  que le navigateur accuse réception, la passerelle continue de servir le bus et les clients Modbus TCP :
  une page lente ou un paquet Wi-Fi perdu ne les retarde plus. La page signale une passerelle injoignable
  ou redémarrée, et s'arrête d'actualiser quand son onglet est caché.
- **Conçue pour fonctionner sans surveillance**. La passerelle n'utilise que des durées calculées par différence,
  si bien qu'elle continue de fonctionner quand `millis()` repasse à 0 au bout de 49,7 jours, et ses compteurs
  sont sur 64 bits. Elle comporte aussi :
  - un AP de secours, qui s'ouvre après 2 minutes sans réseau ;
  - un mode sans échec, qui garde l'OTA disponible après 3 plantages consécutifs ;
  - une OTA qui refuse le firmware de l'autre carte (il ne démarrerait pas) ;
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

Le module RS485 peut être à contrôle automatique du sens, ou à broches DE et RE (MAX485, MAX3485…). Dans ce
cas, reliez DE et RE ensemble à une broche libre de la carte, et choisissez-la dans **Réglages → Modbus RTU →
Commande de direction (DE/RE)** : elle passe au niveau haut pendant l'émission. Broches proposées : D1, D2, D7 ou D0
sur le D1 mini Pro ; GPIO18 (broche 10 du connecteur, à côté de GPIO16) et d'autres sur l'ESP32-S3-ETH. L'option de
compilation `RS485_DE_PIN` en donne la valeur par défaut. Sur le bus, reliez A+ et B− en paire torsadée, avec une
résistance de 120 Ω entre A et B à chaque extrémité (souvent un cavalier sur le module). Le nom des broches varie :
sur certains modules, l'entrée DI est marquée TXD et se relie au TX de la carte.

### Wemos D1 mini Pro (ESP8266)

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

La flash fait 4 Mo : `platformio.ini` utilise `eagle.flash.4m2m.ld`, qui est nécessaire à l'OTA.

### Waveshare ESP32-S3-ETH

Ethernet par la prise RJ45 de la carte (W5500), alimentation par l'USB-C. Le module RS485 se relie au
connecteur de la carte, sur l'UART 1 :

| ESP32-S3-ETH | Module RS485 |
|---|---|
| GPIO16 | RO / RX |
| GPIO17 | DI / TX |
| 3V3 | VCC |
| GND | GND |

![Câblage de l'ESP32-S3-ETH : RJ45 vers le réseau local, GPIO17 et GPIO16 vers DI et RO du module RS485 alimenté en 3,3 V, bus A/B vers l'équipement](docs/cablage-esp32-s3-eth.svg)

Avec un module alimenté en 5 V, ajoutez le même convertisseur de niveaux que pour le D1 mini Pro
(GPIO17 → LV1, GPIO16 → LV2). D'autres broches peuvent servir : `RS485_RX_PIN` et `RS485_TX_PIN` dans
`platformio.ini`. Évitez celles de l'Ethernet (9 à 14), de la carte SD (4 à 7), de la PSRAM (33 à 37),
de l'USB (19, 20), de la LED (21), de la console (43, 44) et du bouton BOOT (0).

Les réglages d'adresse IP servent aux deux interfaces, qui ne sont jamais actives ensemble. En DHCP, l'adresse
change quand la passerelle passe de l'Ethernet au Wi-Fi (adresses MAC différentes) : une adresse statique, ou une
réservation DHCP pour chacune, garde la passerelle joignable.

## Compilation

1. Installer [PlatformIO](https://platformio.org/).
2. Copier `include/secrets.example.h` en `include/secrets.h`, puis y mettre le réseau Wi-Fi et le mot de passe
   administrateur par défaut. Ce fichier n'est pas versionné.
3. Compiler :
   - D1 mini Pro : `pio run` (environnement par défaut) ;
   - ESP32-S3-ETH : `pio run -e esp32s3_eth` (Arduino-ESP32 3.3). La compilation produit aussi `factory.bin`,
     l'image complète pour un premier chargement par l'USB.
4. Premier chargement par l'USB : `pio run -t upload` (ou `pio run -e esp32s3_eth -t upload`).
   Ensuite, les mises à jour se font par la page web, onglet *Réglages*.

Sans `secrets.h`, le firmware compile sans réseau configuré : l'AP de secours s'ouvre au démarrage.

## Première utilisation

- **Firmware d'une release** :
  - D1 mini Pro : `esptool.py --port COM3 write_flash 0x0 firmware.bin` ;
  - ESP32-S3-ETH : `esptool.py --chip esp32s3 --port COM3 write_flash 0x0 esp32s3-eth-factory.bin`. Si la carte
    n'est pas reconnue, maintenez BOOT en appuyant sur RESET.

  Les mises à jour suivantes se font par la page web, avec `firmware.bin(.gz)` pour le D1 mini Pro et
  `esp32s3-eth-firmware.bin` pour l'ESP32-S3-ETH.
- **Réseau configuré**, ou câble Ethernet branché sur l'ESP32-S3-ETH : la page est à l'adresse obtenue par DHCP,
  `http://<ip>/`. L'utilisateur est `admin`, avec le mot de passe administrateur.
- **Aucun réseau pendant 2 minutes** (20 s sur l'ESP32-S3-ETH sans Wi-Fi configuré) : la passerelle ouvre l'AP
  `ModbusGW-XXXXXX`, avec le mot de passe administrateur. La page est alors sur `http://192.168.4.1/`.
  La passerelle réessaie le réseau configuré toutes les 2 minutes.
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

Voir [tools/README.md](tools/README.md). Les tests sur carte réelle ont été faits sur deux D1 mini Pro ;
la version ESP32-S3-ETH est compilée par la CI mais n'a pas encore été essayée sur une carte.

## Contribuer

Les contributions sont acceptées sous le [Developer Certificate of Origin](DCO) : chaque commit doit être signé
avec `git commit -s`. Voir [CONTRIBUTING.md](CONTRIBUTING.md).

## Licence

[MIT](LICENSE). Bibliothèques utilisées :
- [modbus-esp8266](https://github.com/emelianov/modbus-esp8266) (BSD-3-Clause) ;
- cœur Arduino ESP8266 et EspSoftwareSerial (LGPL-2.1) ;
- cœur Arduino ESP32 (LGPL-2.1).
