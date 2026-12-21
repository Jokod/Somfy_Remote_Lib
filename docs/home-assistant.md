# Intégration Home Assistant

Un package prêt à l'emploi, avec les covers, les volets positionnables, le script de positionnement, les capteurs et les alertes, est dans [homeassistant/](../homeassistant/README.md). Ce document en explique les éléments un par un.

Home Assistant parle à la passerelle par l'intégration MQTT, déjà configurée sur le même broker. Les exemples ci-dessous vont dans `configuration.yaml` (ou un fichier inclus), puis il faut recharger les entités MQTT ou redémarrer.

## Un volet

Le slot 3, par exemple :

```yaml
mqtt:
  cover:
    - name: "Volet Bureaux"
      unique_id: somfy_volet_bureaux
      command_topic: "Somfy-3"
      payload_open: "Up"
      payload_close: "Down"
      payload_stop: "My"
      optimistic: true
      retain: false
```

Points importants :

- `retain: false` est indispensable. Avec `retain: true`, le broker rejouerait la dernière commande à chaque reconnexion de l'ESP.
- `optimistic: true` : Home Assistant suppose que la commande a réussi. Les volets RTS ne remontent jamais leur position.
- Le payload `My` sert de **stop**. Quand le volet est à l'arrêt, `My` l'envoie à sa position préférée si elle est enregistrée dans le moteur.
- Ne mets pas `state_topic: "Somfy-3/Feedback"` : ce topic publie `Up`, `Down` ou `My`, qui ne sont pas des états valides pour un cover. Home Assistant journalise alors `Payload is not supported (e.g. open, closed, opening, closing, stopped)`.

Pour un groupe, utilise le slot 0 (« Tous »), appairé à tous les moteurs :

```yaml
    - name: "Volets tous"
      unique_id: somfy_volets_tous
      command_topic: "Somfy-0"
      payload_open: "Up"
      payload_close: "Down"
      payload_stop: "My"
      optimistic: true
      retain: false
```

Répète le bloc pour chaque slot, en changeant le `command_topic`.

## Découverte automatique

Le firmware déclare lui-même la passerelle à Home Assistant par la découverte MQTT : aucune ligne de YAML à écrire. À chaque connexion au broker, l'ESP publie, en messages retenus, une configuration par entité. L'appareil **Somfy** apparaît tout seul dans Paramètres, Appareils et services, MQTT, avec :

| Entité | Source | Rôle |
|---|---|---|
| `binary_sensor.somfy_passerelle` | `Somfy/status` | connectivité : `off` quand l'ESP disparaît (last will) |
| `sensor.somfy_uptime` | `Somfy/diag` | secondes depuis le démarrage |
| `sensor.somfy_heap` | `Somfy/diag` | mémoire libre |
| `sensor.somfy_maxblock` | `Somfy/diag` | plus grand bloc libre : une baisse continue signale une fragmentation |
| `sensor.somfy_rssi` | `Somfy/diag` | puissance Wi-Fi en dBm |
| `sensor.somfy_channel` | `Somfy/diag` | canal Wi-Fi |
| `sensor.somfy_bssid` | `Somfy/diag` | point d'accès auquel l'ESP est connecté |
| `sensor.somfy_wifidrops` | `Somfy/diag` | coupures Wi-Fi depuis le démarrage |
| `sensor.somfy_wifireason` | `Somfy/diag` | code de la dernière coupure Wi-Fi ([codes](mqtt.md#codes-de-coupure-wi-fi-wifireason)) |
| `sensor.somfy_reconnects` | `Somfy/diag` | connexions MQTT depuis le démarrage |
| `sensor.somfy_dropped` | `Somfy/diag` | commandes perdues, file pleine |
| `sensor.somfy_rejected` | `Somfy/diag` | messages refusés |
| `sensor.somfy_authfail` | `Somfy/diag` | tentatives de configuration refusées |

Les capteurs de diagnostic deviennent `unavailable` quand la passerelle est hors ligne. Les `unique_id` (`somfy_passerelle_en_ligne`, `somfy_uptime`, etc. ; les capteurs Wi-Fi sont nouveaux) et les entités sont ceux des anciens exemples YAML : l'historique est conservé si tu passes de l'un à l'autre. **Ne garde pas les deux** : un `unique_id` défini dans le YAML et par la découverte provoque un doublon, et Home Assistant ignore le second.

Les volets (`cover`) ne sont pas découverts : ils portent les noms, les durées de course et les positions que tu choisis, décrits ci-dessus ou dans le package.

Cas particuliers :

- **Autre préfixe de découverte.** Si le préfixe de Home Assistant n'est pas `homeassistant` (réglage de l'intégration MQTT), compile avec `-DHA_DISCOVERY_PREFIX='"mon_prefixe"'`.
- **Sans découverte.** Compile avec `-DHA_DISCOVERY=0`, puis déclare les capteurs toi-même (état sur `Somfy/status`, diagnostic sur `Somfy/diag`, valeur `{{ value_json.<champ> }}`).
- **Retirer l'appareil.** Supprime-le dans Home Assistant, puis publie un message vide et retenu sur chaque topic `homeassistant/<type>/somfy-<chipid>/<clé>/config`. Sans cela, il revient à la prochaine connexion de l'ESP.
- **ACL du broker.** Le compte de l'ESP doit pouvoir écrire sous `homeassistant/binary_sensor/somfy-<chipid>/status/config` et `homeassistant/sensor/somfy-<chipid>/+/config` (voir [securite.md](securite.md)).

Le topic `Somfy/diag` est publié toutes les 60 secondes. Un `uptime` qui retombe à une petite valeur signale un redémarrage de l'ESP (coupure, ou redémarrage automatique après deux minutes sans MQTT).

## Alerte si la passerelle tombe

```yaml
automation:
  - alias: "Volets - Maison - Passerelle - Hors ligne"
    triggers:
      - trigger: state
        entity_id: binary_sensor.somfy_passerelle
        to: "off"
        for: "00:02:00"
    actions:
      - action: notify.notify
        data:
          title: "Volets Somfy"
          message: "La passerelle Somfy ne répond plus. Vérifier l'alimentation et le Wi-Fi de l'ESP."
```

Pour être prévenu d'une tentative de modification de la configuration, crée de la même façon une automation sur une hausse du capteur « tentatives de configuration refusées ». Une hausse sans que tu aies touché à la configuration est suspecte.

Adapte `entity_id` au nom réel de l'entité créée, et `notify.notify` à ton service de notification. Cette alerte attrape un ESP figé ou éteint : le broker publie alors `offline` quand le keep-alive expire.

## Scènes et automations

Une automation qui ferme les volets utilise le cover normalement :

```yaml
actions:
  - action: cover.close_cover
    target:
      entity_id: cover.volets_tous
```

Une commande RTS prend environ 0,8 s à émettre, et la passerelle les traite l'une après l'autre. Pour fermer plusieurs volets l'un après l'autre, tu peux enchaîner les actions sans délai : elles sont mises en file (16 au maximum). Au-delà, utilise le slot 0 « Tous » plutôt que six commandes séparées.

## Configuration des télécommandes

Ne configure **pas** les télécommandes depuis Home Assistant. La modification demande la clé de configuration, et cette clé ne doit pas être dans Home Assistant (voir [securite.md](securite.md)) : quelqu'un qui accède à ta configuration HA pourrait sinon reconfigurer les volets. Utilise `tools/somfy-config.sh` depuis ton poste ([configuration.md](configuration.md)).

Home Assistant peut en revanche **lire** la configuration publiée (`Somfy/config/<n>`, retained) et surveiller les tentatives d'intrusion (capteur `authfail` ci-dessus).
