# Référence MQTT

Le broker et les identifiants sont ceux de `secrets.h`. Tous les messages sont en texte brut ou en JSON, sans QoS particulier (QoS 0). L'identifiant client MQTT est `somfy-<chipid>`, par exemple `somfy-a1b2c3`. Il est donc unique pour chaque ESP.

## Commandes

| Topic | Sens | Payload |
|---|---|---|
| `Somfy-<n>` (n = 0 à 15) | vers l'ESP | `Up`, `Down` ou `My` |

- Les payloads sont insensibles à la casse.
- Tout autre payload est rejeté, y compris le vide. Aucune commande n'est émise.
- `Prog` n'est accepté que si le firmware est compilé avec `-DALLOW_PROG`.
- `My` arrête un volet en mouvement, ou l'envoie à sa position préférée s'il est à l'arrêt.
- Une commande sur un slot non configuré est rejetée.
- Ne publie pas ces commandes avec le flag `retain` : l'ESP les rejouerait à chaque reconnexion.

Les commandes sont mises dans une file de 16 emplacements et émises dans l'ordre d'arrivée, une par tour de boucle. Une commande prend environ 0,8 s à émettre. Si la file est pleine, la commande est perdue et le compteur `dropped` augmente.

## Retour d'information (feedback)

| Topic | Sens | Payload |
|---|---|---|
| `Somfy-<n>/Feedback` | depuis l'ESP | `Up`, `Down`, `My` ou `Prog` |

Publié quand l'ESP accepte une commande, **juste avant** de l'émettre en radio. C'est un accusé de réception, pas une confirmation que le volet a bougé : les volets RTS n'ont pas de retour. Délai normal entre la commande et son écho : 80 à 200 ms. L'absence d'écho signifie que l'ESP n'a pas reçu la commande.

Le payload n'est pas un état de volet valide pour Home Assistant : voir [home-assistant.md](home-assistant.md).

## État de la passerelle

| Topic | Sens | Payload | Retain |
|---|---|---|---|
| `Somfy/status` | depuis l'ESP | `online` ou `offline` | oui |

`online` est publié à chaque connexion. `offline` est le *last will* : le broker le publie lui-même quand l'ESP disparaît sans prévenir (coupure, plantage, Wi-Fi perdu).

## Diagnostic

| Topic | Sens | Payload | Retain |
|---|---|---|---|
| `Somfy/diag` | depuis l'ESP | JSON | non |

Publié à la connexion puis toutes les 60 secondes :

```
{"uptime":3600,"heap":31520,"maxblock":27360,"rssi":-61,"channel":6,"bssid":"aa:bb:cc:dd:ee:ff","wifidrops":0,"wifireason":0,"reconnects":1,"dropped":0,"rejected":0,"authfail":0,"queue":0}
```

| Champ | Signification |
|---|---|
| `uptime` | secondes depuis le démarrage |
| `heap` | mémoire libre, en octets |
| `maxblock` | plus grand bloc mémoire libre : s'il baisse en continu, la mémoire se fragmente |
| `rssi` | puissance du Wi-Fi en dBm (plus proche de 0 = meilleur) |
| `channel` | canal Wi-Fi 2,4 GHz utilisé (1 à 13) |
| `bssid` | adresse MAC du point d'accès auquel l'ESP est connecté : elle change si l'ESP bascule sur une autre borne ou un répéteur |
| `wifidrops` | coupures Wi-Fi depuis le démarrage (la connexion à la box a été perdue, quelle que soit la raison) |
| `wifireason` | code de la dernière coupure Wi-Fi, 0 s'il n'y en a pas eu (voir le tableau ci-dessous) |
| `reconnects` | connexions MQTT établies depuis le démarrage (1 = jamais perdue) |
| `dropped` | commandes perdues parce que la file était pleine |
| `rejected` | messages refusés (payload, topic ou configuration invalide) |
| `authfail` | messages de configuration refusés pour signature ou format invalide (tentative d'intrusion ou mauvaise clé) |
| `queue` | commandes en attente |

## Découverte Home Assistant

| Topic | Sens | Payload | Retain |
|---|---|---|---|
| `homeassistant/binary_sensor/somfy-<chipid>/status/config` | depuis l'ESP | JSON de découverte (connectivité) | oui |
| `homeassistant/sensor/somfy-<chipid>/<clé>/config` | depuis l'ESP | JSON de découverte d'un capteur de `Somfy/diag` | oui |

Publié à chaque connexion, un message par tour de boucle (treize messages de 300 à 390 octets au total). `<chipid>` est l'identifiant de la puce, le même que celui du `clientId` MQTT. Le détail des entités est dans [home-assistant.md](home-assistant.md#découverte-automatique).

### Codes de coupure Wi-Fi (`wifireason`)

| Code | Nom | Sens habituel |
|---|---|---|
| 1 | UNSPECIFIED | raison non précisée par la box |
| 2 | AUTH_EXPIRE | l'authentification a expiré : signal faible ou box saturée |
| 3 | AUTH_LEAVE | la box a fermé la session |
| 4 | ASSOC_EXPIRE | l'association a expiré, souvent par inactivité |
| 5 | ASSOC_TOOMANY | la box a trop de clients connectés |
| 6 et 7 | NOT_AUTHED, NOT_ASSOCED | trame reçue avant authentification ou association |
| 8 | ASSOC_LEAVE | l'ESP ou la box a quitté l'association |
| 15 | 4WAY_HANDSHAKE_TIMEOUT | l'échange de clés WPA a échoué : signal faible ou mauvais mot de passe |
| 200 | BEACON_TIMEOUT | l'ESP n'a plus entendu la box : signal trop faible ou coupure |
| 201 | NO_AP_FOUND | la box est introuvable (éteinte, hors portée, SSID changé) |
| 202 | AUTH_FAIL | mot de passe refusé |
| 203 | ASSOC_FAIL | la box refuse l'association |
| 204 | HANDSHAKE_TIMEOUT | l'échange de clés a expiré |

`BEACON_TIMEOUT` (200) répété indique un signal trop faible ou des interférences : rapproche l'ESP de la box. `AUTH_EXPIRE` ou `4WAY_HANDSHAKE_TIMEOUT` pointent aussi vers un lien de mauvaise qualité.

## Configuration des slots

La configuration est **signée** : l'ESP ignore tout message qui ne l'est pas correctement. Le script `tools/somfy-config.sh` fait tout ceci à ta place ; ce chapitre décrit le protocole pour qui voudrait écrire son propre client. Les raisons et les limites sont dans [securite.md](securite.md).

| Topic | Sens | Payload | Retain |
|---|---|---|---|
| `Somfy/config/nonce` | depuis l'ESP | 16 caractères hexadécimaux, à usage unique | oui |
| `Somfy/config/<n>/set` | vers l'ESP | `<nonce>;<corps>;<signature>` | non |
| `Somfy/config/result` | depuis l'ESP | `ok` ou `error <raison>` | non |
| `Somfy/config/<n>` | depuis l'ESP | `{"id":"0xaaaaaa","name":"Tous"}`, ou vide si le slot est libre | oui |

- **Corps** : `<id hex>[,<libellé>]`, ou vide pour vider le slot.
- **Signature** : `HMAC-SHA256(CONFIG_KEY, "<n>\n<nonce>\n<corps>")`, en hexadécimal minuscule (64 caractères). Les `\n` sont de vrais sauts de ligne, et `<n>` est le numéro du slot en décimal.
- **Nonce** : celui lu sur `Somfy/config/nonce` au moment de signer. Il change après chaque modification acceptée, à chaque connexion de l'ESP au broker et toutes les 10 minutes.

Exemple avec `openssl` (la clé et la valeur du nonce sont d'exemple) :

```
NONCE=$(mosquitto_sub -t Somfy/config/nonce -C 1 -W 5)
BODY="bbbbbb,Bureaux"
MAC=$(printf '%s\n%s\n%s' 3 "$NONCE" "$BODY" | openssl dgst -sha256 -mac HMAC -macopt "key:$CONFIG_KEY" -r | cut -d' ' -f1)
mosquitto_pub -t Somfy/config/3/set -m "$NONCE;$BODY;$MAC"
```

Réponses sur `Somfy/config/result` : `ok`, `error auth` (signature fausse), `error nonce` (nonce périmé : relire le nonce et recommencer), `error invalid` (identifiant ou libellé refusé), `error format`, `error locked` (5 messages invalides en une minute : verrouillage d'une minute).

## Abonnements de l'ESP

`Somfy-0` à `Somfy-15` et `Somfy/config/+/set`. Il ne s'abonne pas à ses propres topics `/Feedback`.

## Exemples en ligne de commande

```
mosquitto_pub -h BROKER -t Somfy-3 -m Up           # monte le volet du slot 3
mosquitto_pub -h BROKER -t Somfy-3 -m My           # stop
mosquitto_sub -h BROKER -t 'Somfy-3/Feedback' -v   # écho des commandes
mosquitto_sub -h BROKER -t 'Somfy/#' -v            # statut, diagnostic et configuration
```

Ajoute `-u utilisateur -P mot_de_passe` si ton broker l'exige.
