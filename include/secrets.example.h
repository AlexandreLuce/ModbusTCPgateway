#pragma once
// Valeurs par défaut propres à votre installation (premier démarrage et "Réglages par défaut").
// Copiez ce fichier en include/secrets.h et remplissez-le : secrets.h n'est pas versionné (.gitignore).
// Sans secrets.h, le firmware compile avec les valeurs ci-dessous (aucun réseau : l'AP de secours s'ouvre).

#define DEFAULT_WIFI_SSID      ""            // Réseau Wi-Fi
#define DEFAULT_WIFI_PASSWORD  ""            // Mot de passe Wi-Fi
#define DEFAULT_ADMIN_PASSWORD "modbus1234"  // Page web (utilisateur admin) et AP de secours, 8 caractères min.
