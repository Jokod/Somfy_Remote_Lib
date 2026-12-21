# Installation

## Matériel

- Un ESP8266 : le firmware est écrit et testé pour une carte Wemos/LOLIN D1 mini (4 Mo de flash).
- Un module CC1101 433 MHz alimenté en **3,3 V uniquement**. Un raccordement au 5 V détruit le module.
- Un broker MQTT joignable depuis l'ESP (par exemple Mosquitto sur un NAS).

## Câblage

Les broches SPI sont celles imposées par la bibliothèque SmartRC-CC1101-Driver-Lib sur ESP8266. La broche de données vers l'émetteur est `EMITTER_GPIO` dans le sketch.

| CC1101 | D1 mini | GPIO |
|---|---|---|
| VCC | 3V3 | |
| GND | G | |
| SCK | D5 | 14 |
| MISO (SO) | D6 | 12 |
| MOSI (SI) | D7 | 13 |
| CSN | D8 | 15 |
| GDO0 | D1 | 5 |

GDO0 reçoit les données à émettre : c'est la broche pilotée par la bibliothèque Somfy en mode asynchrone. Pour utiliser une autre broche, modifie `EMITTER_GPIO` dans [CC1101_MultipleRemotes.ino](../examples/CC1101_MultipleRemotes/CC1101_MultipleRemotes.ino). Les autres broches du CC1101 (GDO2) ne sont pas utilisées.

## Outils

Le projet se compile avec [PlatformIO](https://platformio.org). Installation avec `uv` :

```
uv tool install platformio
```

Les dépendances sont téléchargées au premier build, et sont déclarées dans [platformio.ini](../platformio.ini) :

| Dépendance | Version |
|---|---|
| Plateforme `espressif8266` | dernière (4.2.1) |
| `knolleary/PubSubClient` | ^2.8 |
| `LSatan/SmartRC-CC1101-Driver-Lib` | ^3.0.2 |
| Cette bibliothèque (`symlink://.`) | version du dépôt |

Pour vérifier si des mises à jour existent : `pio pkg outdated`.

## Compiler

1. Copier le modèle de secrets et le remplir :
   ```
   cp examples/CC1101_MultipleRemotes/secrets.h.example examples/CC1101_MultipleRemotes/secrets.h
   ```
   `secrets.h` est ignoré par git. Voir [configuration.md](configuration.md#secrets). Génère la clé de configuration avec `tools/somfy-config.sh keygen` et mets-la dans `CONFIG_KEY` : le build échoue sans elle.
2. Compiler :
   ```
   pio run
   ```
   Le build échoue volontairement si `secrets.h` manque, ou si `CONFIG_KEY` fait moins de 24 caractères.

## Premier flash (USB)

**Si l'ESP pilote déjà des volets, sauvegarde d'abord les rolling codes** ([procédure](maintenance.md#sauvegarder-et-restaurer-les-rolling-codes)).

```
pio run -t upload
pio device monitor        # console série à 115200 bauds
```

Si plusieurs ports série existent, précise-le : `pio run -t upload --upload-port /dev/ttyUSB0`.

Au démarrage, la console affiche la raison du reset, les slots configurés, puis `MQTT connected`. Sur un ESP neuf, elle affiche `No stored configuration: waiting to be provisioned over MQTT`.

Ne lance jamais `pio run -t erase` sur un ESP en service : cela efface les rolling codes et la configuration (voir [maintenance.md](maintenance.md)).

### Après le flash : provisionner les télécommandes

Le firmware ne contient aucun identifiant ni nom de télécommande. Un ESP neuf, ou dont l'EEPROM a été effacée, n'a aucun volet configuré et rejette toutes les commandes. Il faut lui donner ses télécommandes une fois, avec le script signé :

```
cp tools/remotes.conf.example tools/remotes.conf   # puis y mettre tes identifiants
tools/somfy-config.sh apply
```

Le détail est dans [configuration.md](configuration.md#provisionner-un-esp-première-configuration). Si tu as restauré une sauvegarde du secteur EEPROM, la configuration est déjà là : saute cette étape.

## Mises à jour OTA

L'OTA est active si `OTA_PASSWORD` n'est pas vide dans `secrets.h`. Le premier flash se fait en USB, les suivants peuvent se faire par le réseau :

```
pio run -e cc1101_multi_ota -t upload
```

Le mot de passe est lu dans `OTA_PASSWORD` de `secrets.h` par le script [tools/pio_ota_auth.py](../tools/pio_ota_auth.py) : rien à exporter. L'ESP n'accepte toutefois que le mot de passe de son **dernier flash**. Si tu as changé `OTA_PASSWORD` depuis, fais cette mise à jour avec l'ancien mot de passe (le nouveau ne sera actif qu'après elle) :

```
SOMFY_OTA_PASSWORD='ancien mot de passe' pio run -e cc1101_multi_ota -t upload
```

La variable `SOMFY_OTA_PASSWORD`, si elle existe, l'emporte sur `secrets.h`.

L'ESP s'annonce sous le nom `somfy.local` (mDNS). Si ton réseau ne résout pas les noms `.local`, remplace `upload_port` par l'adresse IP de l'ESP dans l'environnement `cc1101_multi_ota`. Une mise à jour OTA ne touche ni les rolling codes ni la configuration.

## Options de compilation

À ajouter sous `build_flags` dans un environnement de `platformio.ini` :

| Option | Effet |
|---|---|
| `-DALLOW_PROG` | accepte le payload `Prog` (mode appairage) |
| `-DSOMFY_MASK_INTERRUPTS=1` | masque les interruptions pendant l'émission d'une trame. Désactivé par défaut sur ESP8266, car cela perturbe le Wi-Fi |
