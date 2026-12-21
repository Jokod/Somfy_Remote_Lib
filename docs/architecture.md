# Architecture

## Vue d'ensemble

```
Home Assistant ── MQTT ──► broker ──► ESP8266 ── SPI + GDO0 ──► CC1101 ──► 433,42 MHz ──► moteurs
                                          ▲                                   
                                          └── Feedback, status, diag, config ◄── broker
```

Le code se répartit en deux parties :

- la **bibliothèque** (`src/`) : construction et émission d'une trame Somfy RTS, stockage du rolling code ;
- le **firmware** (`examples/CC1101_MultipleRemotes/`) : Wi-Fi, MQTT, file de commandes, configuration, pilotage du CC1101.

## La bibliothèque

| Fichier | Rôle |
|---|---|
| `SomfyRemote.h/.cpp` | construit la trame de 7 octets (clé, bouton, rolling code, identifiant), calcule le checksum, applique l'obfuscation et émet les impulsions par `digitalWrite` et `delayMicroseconds` |
| `RollingCodeStorage.h` | interface du stockage du compteur |
| `EEPROMRollingCodeStorage` | stockage en EEPROM (ESP8266, AVR). Le compteur est incrémenté et enregistré **avant** l'émission, pour qu'un plantage au mauvais moment fasse sauter un code plutôt que le rejouer |
| `NVSRollingCodeStorage` | stockage en NVS (ESP32) |

Une commande émet une première trame précédée d'une impulsion de réveil, puis 4 répétitions : environ 0,8 s en tout, en bloquant. La bibliothèque est une copie de `Legion2/Somfy_Remote_Lib`, avec en plus l'exemple CC1101 multi-télécommandes, la prise en charge de PlatformIO et un réglage `SOMFY_MASK_INTERRUPTS`.

### Interruptions

Le dépôt amont masque les interruptions pendant chaque trame (88 à 113 ms) pour garder un timing exact. Sur ESP8266, cela prive le Wi-Fi de ses interruptions et peut faire perdre des paquets TCP. Ce dépôt désactive donc ce masquage sur ESP8266 par défaut ; `-DSOMFY_MASK_INTERRUPTS=1` le rétablit. Les autres cartes gardent le comportement amont.

## Le firmware

### Boucle principale

À chaque tour de `loop()` :

1. `maintainConnection()` : reconnexion MQTT non bloquante (essai toutes les 3 s), redémarrage de l'ESP après 120 s hors ligne.
2. `client.loop()` : traite les messages reçus. Les commandes valides sont mises en file, les configurations sont appliquées.
3. OTA : initialisation une fois le Wi-Fi établi, puis traitement des requêtes.
4. Sauvegarde de la configuration en EEPROM si elle a changé, publication des états de slot en attente.
5. Émission d'**une seule** commande de la file. Cela laisse MQTT respirer entre deux émissions bloquantes.
6. Publication de la découverte Home Assistant (treize messages, un par tour de boucle) après chaque connexion.
7. Publication du diagnostic toutes les 60 s.

### File de commandes

Un tampon circulaire de 16 emplacements `{slot, commande}`. Il conserve l'ordre global, et deux commandes rapprochées sur un même volet ne s'écrasent plus. Plein : la nouvelle commande est perdue et comptée (`dropped`).

### Validation

Les commandes passent par une liste blanche stricte (`Up`, `Down`, `My`, et `Prog` si activé). La bibliothèque amont, elle, transforme tout texte inconnu en `My` : le firmware ne l'utilise donc pas pour interpréter les payloads. Les numéros de slot sont lus avec `strtoul` et bornés.

### Configuration des slots

Tableau `slots[16]` en RAM, copie de la structure `StoredConfig` en EEPROM (magic `SMF1`, somme de contrôle, 16 entrées de 28 octets). Aucun slot n'est défini dans le code : un EEPROM sans configuration valide donne 16 slots vides. Une modification MQTT met le tableau à jour, recrée l'objet `SomfyRemote` du slot si l'identifiant a changé, et demande l'enregistrement. L'enregistrement et la publication se font dans `loop()` et non dans le callback MQTT, car PubSubClient partage un seul tampon entre messages entrants et sortants.

### Authentification de la configuration

`ConfigAuth.h/.cpp` calcule et vérifie un HMAC-SHA256 avec BearSSL, déjà présent dans le noyau ESP8266 (aucune dépendance en plus). La comparaison est à temps constant. Le protocole de défi est le suivant :

1. L'ESP génère un nonce de 64 bits avec le générateur matériel (`ESP.random()`), le publie en retained, et le renouvelle après chaque changement accepté, à chaque connexion MQTT et toutes les 10 minutes.
2. Un message `Somfy/config/<n>/set` doit contenir ce nonce, le corps de la commande et la signature de `<n>\n<nonce>\n<corps>`. La signature est vérifiée **avant** de regarder le nonce, pour qu'un message authentique mais périmé ne soit pas compté comme une attaque.
3. Cinq messages à signature ou format invalides en une minute verrouillent la configuration pendant une minute. Cela limite la recherche de signature à l'aveugle, et se paie d'un déni de service possible sur la seule configuration.

Aucun état n'est écrit en flash pour l'authentification : le nonce n'a de sens que pendant une session.

### CC1101

`ELECHOUSE_cc1101.Init()`, `setMHZ(433.42)` puis `SetTx()` sont rappelés avant chaque émission, et `setSidle()` après. Cela coûte quelques millisecondes et rétablit la configuration du module s'il l'avait perdue (chute de tension, parasite). La modulation est celle par défaut de la bibliothèque : OOK, mode asynchrone, 12 dBm.

### Fiabilité

| Mécanisme | Effet |
|---|---|
| `WiFi.setSleepMode(WIFI_NONE_SLEEP)` | pas de latence ni de paquets manqués dus à la veille du modem |
| `espClient.setNoDelay(true)` | le feedback part tout de suite (pas d'algorithme de Nagle) |
| Keep-alive MQTT 15 s, délai de socket 5 s | une coupure est détectée en moins de 30 s environ |
| Last will `Somfy/status` | Home Assistant sait quand la passerelle disparaît |
| Redémarrage après 120 s hors ligne | sortie automatique des états bloqués |
| `WiFi.persistent(false)` | pas d'écriture de la config Wi-Fi dans le flash à chaque démarrage |
| Pas de `String` dans le chemin des commandes | pas de fragmentation du tas sur ESP8266 |

## Limites connues

- L'émission est bloquante (environ 0,8 s par commande) : pendant ce temps, l'ESP ne traite pas MQTT, les messages attendent dans le tampon TCP.
- Aucune information de position : les volets RTS n'ont pas de retour. Les états dans Home Assistant sont supposés.
- Un appui physique sur une télécommande d'origine n'est pas vu par la passerelle.
- Le secteur EEPROM est réécrit à chaque commande (compteur) : à quelques dizaines de commandes par jour, l'usure du flash reste négligeable pendant des années.
- Pas de TLS entre l'ESP et le broker.
- 16 slots au maximum (`MAX_REMOTES`).
