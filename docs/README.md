# Passerelle Somfy RTS (ESP8266 + CC1101)

Ce dossier documente le firmware `examples/CC1101_MultipleRemotes`. Il fait d'un ESP8266 relié à un module CC1101 une passerelle MQTT qui émule plusieurs télécommandes Somfy RTS (433,42 MHz). Home Assistant, ou n'importe quel client MQTT, pilote ensuite les volets en publiant `Up`, `Down` ou `My`.

## Sommaire

| Document | Contenu |
|---|---|
| [installation.md](installation.md) | Matériel, câblage, compilation, premier flash, mises à jour OTA |
| [configuration.md](configuration.md) | Configurer les télécommandes (slots) sans reflasher, secrets, options de compilation |
| [securite.md](securite.md) | Ce qui est protégé et comment : clé de configuration, broker, ACL, liste de contrôle |
| [mqtt.md](mqtt.md) | Référence complète des topics et des payloads |
| [home-assistant.md](home-assistant.md) | Exemples YAML : volets, état de la passerelle, diagnostic, alerte |
| [../homeassistant/](../homeassistant/README.md) | Package Home Assistant complet à installer |
| [maintenance.md](maintenance.md) | Sauvegarde des rolling codes, appairer un volet, remplacer l'ESP, dépannage |
| [architecture.md](architecture.md) | Fonctionnement interne, choix de conception, limites |

## Principe en trois lignes

1. L'ESP8266 se connecte au Wi-Fi puis au broker MQTT.
2. Il s'abonne à `Somfy-0`, `Somfy-1`, … : chaque numéro est un *slot* lié à une télécommande Somfy virtuelle (un identifiant sur 24 bits). Les slots se définissent par MQTT avec des messages signés : aucun identifiant n'est écrit dans le firmware.
3. Quand une commande arrive, il l'ajoute à une file, puis l'émet en radio par le CC1101 en incrémentant le *rolling code* de ce slot.

## Démarrage rapide

```
cd examples/CC1101_MultipleRemotes
cp secrets.h.example secrets.h      # puis remplir Wi-Fi, MQTT, OTA et CONFIG_KEY
cd ../..
pio run -t upload                   # premier flash en USB
cp tools/remotes.conf.example tools/remotes.conf   # tes télécommandes, hors de git
tools/somfy-config.sh apply         # provisionne l'ESP (configuration signée)
mosquitto_pub -h <broker> -t Somfy-3 -m My
```

Avant le premier flash d'un ESP qui pilote déjà des volets, sauvegarde ses rolling codes : voir [maintenance.md](maintenance.md#sauvegarder-et-restaurer-les-rolling-codes).
