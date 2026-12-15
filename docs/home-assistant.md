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

## État de la passerelle

Un capteur de connectivité alimenté par le *last will* de l'ESP :

```yaml
mqtt:
  binary_sensor:
    - name: "Passerelle Somfy"
      unique_id: somfy_passerelle_en_ligne
      state_topic: "Somfy/status"
      payload_on: "online"
      payload_off: "offline"
      device_class: connectivity
```

## Diagnostic

```yaml
mqtt:
  sensor:
    - name: "Somfy mémoire libre"
      unique_id: somfy_heap
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.heap }}"
      unit_of_measurement: "B"
      entity_category: diagnostic
    - name: "Somfy signal Wi-Fi"
      unique_id: somfy_rssi
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.rssi }}"
      unit_of_measurement: "dBm"
      device_class: signal_strength
      entity_category: diagnostic
    - name: "Somfy reconnexions MQTT"
      unique_id: somfy_reconnects
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.reconnects }}"
      state_class: total_increasing
      entity_category: diagnostic
    - name: "Somfy commandes perdues"
      unique_id: somfy_dropped
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.dropped }}"
      state_class: total_increasing
      entity_category: diagnostic
    - name: "Somfy tentatives de configuration refusées"
      unique_id: somfy_authfail
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.authfail }}"
      state_class: total_increasing
      entity_category: diagnostic
    - name: "Somfy démarré depuis"
      unique_id: somfy_uptime
      state_topic: "Somfy/diag"
      value_template: "{{ value_json.uptime }}"
      unit_of_measurement: "s"
      device_class: duration
      entity_category: diagnostic
```

Le topic est publié toutes les 60 secondes. Un `uptime` qui retombe à une petite valeur signale un redémarrage de l'ESP (coupure, ou redémarrage automatique après deux minutes sans MQTT).

## Alerte si la passerelle tombe

```yaml
automation:
  - alias: "Volets - Maison - Passerelle - Hors ligne"
    triggers:
      - trigger: state
        entity_id: binary_sensor.passerelle_somfy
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
