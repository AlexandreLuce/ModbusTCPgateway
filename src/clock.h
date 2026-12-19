#pragma once
// Horloge commune de la passerelle, prévue pour fonctionner des années sans redémarrage.
//
// millis() (32 bits) repasse à 0 tous les 49,7 jours : une durée se calcule toujours par différence
// non signée (nowMs() - t < délai), jamais en comparant deux instants (t1 < t2) ni par un cast en int32
// (faux au-delà de 24,8 jours). Les durées longues (âge d'un équipement, temps de marche) sont en
// secondes sur 32 bits, calculées depuis un compteur de µs sur 64 bits : pas de débordement avant 136 ans.
//
// Test du passage à 0 sans attendre 49 jours : compiler avec un décalage, par exemple
//   -D TEST_CLOCK_OFFSET_MS=4294667296   (millis() repasse à 0 cinq minutes après le démarrage)
//   -D TEST_UPTIME_OFFSET_S=65236        (horodatage 16 bits des registres repasse à 0 après 5 min)
// Voir tools/README.md. Ne jamais livrer un firmware compilé avec ces options.

#include "board.h"

#ifndef TEST_CLOCK_OFFSET_MS
#define TEST_CLOCK_OFFSET_MS 0
#endif
#ifndef TEST_UPTIME_OFFSET_S
#define TEST_UPTIME_OFFSET_S 0
#endif

// Millisecondes (repasse à 0 tous les 49,7 jours) : uniquement pour des durées courtes, par différence
inline uint32_t nowMs() { return millis() + (uint32_t)(TEST_CLOCK_OFFSET_MS); }

// Secondes depuis le démarrage, sans débordement
inline uint32_t uptimeSec() { return (uint32_t)(boardMicros64() / 1000000ULL) + (uint32_t)(TEST_UPTIME_OFFSET_S); }
