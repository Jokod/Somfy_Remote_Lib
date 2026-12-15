# Configuration

Deux choses se configurent :

- les **secrets**, compilés dans le firmware (Wi-Fi, broker, clé de configuration) ;
- les **télécommandes**, stockées sur l'ESP et modifiables par MQTT, sans reflasher. Aucun identifiant ni nom de télécommande n'est écrit dans le code : un ESP fraîchement flashé n'en connaît aucune.

La modification des télécommandes est **signée** : un message de configuration n'est accepté que s'il est signé avec une clé que seul toi connais. Voir [securite.md](securite.md) pour le modèle de sécurité.

## Secrets

Fichier `examples/CC1101_MultipleRemotes/secrets.h`, créé à partir de `secrets.h.example` et ignoré par git :

| Constante | Rôle |
|---|---|
| `WIFI_SSID`, `WIFI_PASSWORD` | réseau Wi-Fi 2,4 GHz |
| `MQTT_SERVER`, `MQTT_PORT` | broker MQTT |
| `MQTT_USER`, `MQTT_PASSWORD` | identifiants MQTT. Si `MQTT_USER` est vide, la connexion est anonyme (déconseillé) |
| `OTA_PASSWORD` | mot de passe des mises à jour OTA. Vide : l'OTA est désactivée |
| `CONFIG_KEY` | clé qui signe les messages de configuration, **24 caractères minimum**. La compilation échoue si elle est absente ou trop courte |

Générer une clé :

```
tools/somfy-config.sh keygen
```

Ces valeurs ne changent que si ton réseau, ton broker ou ta clé changent. Elles obligent alors à reflasher. `secrets.h` n'est jamais commité : garde une copie dans ton gestionnaire de mots de passe.

## Les slots

Une télécommande est décrite par un **slot** :

- **Numéro** (0 à 15) : c'est le numéro du topic de commande, `Somfy-<n>`. Il ne change jamais.
- **Identifiant** : l'identifiant Somfy sur 24 bits (6 chiffres hexadécimaux), par exemple `aaaaaa`. Un moteur appairé à cet identifiant obéit à ce slot.
- **Libellé** : un nom lisible, utilisé dans les logs et dans l'état publié. Il n'a aucun effet sur la radio.

Un slot sans identifiant est inutilisé : les commandes qu'il reçoit sont rejetées.

### Où est stockée la configuration

Dans l'EEPROM de l'ESP8266, juste après les rolling codes. Elle survit aux redémarrages, aux mises à jour OTA et aux reflashs USB. Seul un effacement complet du flash la supprime (voir [maintenance.md](maintenance.md)).

| Adresse EEPROM | Contenu |
|---|---|
| 0 à 31 | rolling codes, 2 octets par slot (slot `n` à l'adresse `2 × n`) |
| 32 à 487 | configuration des 16 slots, avec un code de contrôle |

## Provisionner un ESP (première configuration)

À faire une fois après le premier flash, et chaque fois que l'EEPROM a été effacée.

1. Prépare ton fichier de télécommandes, qui reste sur ton poste et n'est jamais commité :
   ```
   cp tools/remotes.conf.example tools/remotes.conf
   ```
   Une ligne par télécommande : `<slot> <identifiant hex> [libellé]`.
   ```
   0 aaaaaa Tous
   3 bbbbbb Bureaux
   ```
2. Vérifie que l'ESP est en ligne : `mosquitto_sub -t Somfy/status -C 1 -W 5` doit répondre `online`.
3. Applique le fichier :
   ```
   tools/somfy-config.sh apply
   ```
   Chaque ligne affiche `slot <n>: ok`. Les identifiants et les libellés viennent de `remotes.conf`, jamais du firmware.
4. Contrôle le résultat : `tools/somfy-config.sh show`.

Le script lit l'adresse du broker, ses identifiants et `CONFIG_KEY` dans `secrets.h`. Ils peuvent être remplacés par des variables d'environnement (`SOMFY_MQTT_HOST`, `SOMFY_MQTT_PORT`, `SOMFY_MQTT_USER`, `SOMFY_MQTT_PASSWORD`, `SOMFY_CONFIG_KEY`). Il utilise `mosquitto_pub`, `mosquitto_sub` (paquet `mosquitto-clients`) et `openssl`.

## Modifier les télécommandes

| Action | Commande |
|---|---|
| Définir ou redéfinir un slot | `tools/somfy-config.sh set 6 a1b2c3 Garage` |
| Renommer | `tools/somfy-config.sh set 3 bbbbbb Atelier` (même identifiant, nouveau libellé) |
| Vider un slot | `tools/somfy-config.sh clear 6` |
| Voir la configuration | `tools/somfy-config.sh show` |
| Tout réappliquer depuis le fichier | `tools/somfy-config.sh apply` |

L'ESP applique le changement tout de suite, l'enregistre en EEPROM, puis publie l'état du slot en retained sur `Somfy/config/<n>` :

```
{"id":"0xbbbbbb","name":"Atelier"}
```

Après un changement, mets aussi à jour `tools/remotes.conf`, qui est ta référence : c'est lui qui permet de reconstruire l'ESP à l'identique.

### Déménagement, nouvelle disposition

Pour changer de pièce ou de répartition : modifie `tools/remotes.conf`, lance `tools/somfy-config.sh apply`, et mets à jour les noms côté Home Assistant. Aucun reflash n'est nécessaire. Pour dépasser 16 télécommandes, augmente `MAX_REMOTES` dans le sketch : cela décale la zone de configuration en EEPROM, donc ne le fais pas sur un ESP en service sans sauvegarde et reprovisionnement.

### Ce qui se passe pour les rolling codes

Le rolling code appartient au **slot**, pas à l'identifiant. Il est conservé quand tu renommes, vides ou réaffectes un slot. Changer l'identifiant d'un slot revient à créer une nouvelle télécommande : le moteur doit être appairé à ce nouvel identifiant (voir [maintenance.md](maintenance.md#appairer-un-nouveau-volet)).

### Règles de validation

Sont refusés, avec une réponse `error invalid` :

- un identifiant qui n'est pas de l'hexadécimal, égal à 0, ou supérieur à `ffffff` ;
- un identifiant déjà utilisé par un autre slot (deux slots avec le même identifiant partageraient une télécommande avec deux compteurs différents) ;
- un libellé de 24 caractères ou plus, ou contenant des caractères non imprimables, `"`, `\` ou `;` ;
- un numéro de slot hors de 0 à 15.

## Comment la signature fonctionne

Le détail est dans [mqtt.md](mqtt.md#configuration-des-slots) ; en résumé :

1. L'ESP publie en retained un **nonce** (une valeur aléatoire à usage unique) sur `Somfy/config/nonce`.
2. Le script calcule `HMAC-SHA256(CONFIG_KEY, "<slot>\n<nonce>\n<corps>")` et publie `<nonce>;<corps>;<signature>` sur `Somfy/config/<slot>/set`.
3. L'ESP recalcule la signature, vérifie que le nonce est le sien et applique le changement. Il change alors de nonce, ce qui rend le message capturé inutilisable.
4. L'ESP répond `ok` ou `error <raison>` sur `Somfy/config/result`.

La clé ne circule jamais sur le réseau. Sans elle, publier sur les topics de configuration est sans effet : le message est rejeté et compté dans `authfail`.

### Réponses possibles

| Réponse | Signification |
|---|---|
| `ok` | changement appliqué et enregistré |
| `error auth` | signature fausse : mauvaise clé ou message modifié |
| `error nonce` | signature correcte mais nonce périmé : relancer la commande |
| `error invalid` | signature correcte mais identifiant ou libellé refusé |
| `error format` | le payload n'a pas la forme `nonce;corps;signature` |
| `error locked` | trop de messages invalides : la configuration est verrouillée une minute |
