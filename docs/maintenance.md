# Maintenance et dépannage

## Sauvegarder et restaurer les rolling codes

Chaque commande RTS porte un compteur, le *rolling code*. Le moteur n'accepte que des codes supérieurs au dernier qu'il a vu (dans une fenêtre limitée). L'ESP stocke ces compteurs, et la configuration des slots, dans un secteur de flash de 4 Ko à l'adresse `0x3FB000`. **Si ce secteur est perdu, les moteurs ignorent la passerelle** jusqu'à ce que les codes les rattrapent ou que les volets soient réappairés.

### Sauvegarder

ESP branché en USB (adapte le port) :

```
esptool.py --port /dev/ttyUSB0 read_flash 0x3FB000 4096 rolling_codes_backup.bin
```

À faire :

- avant le premier flash du nouveau firmware sur un ESP en service ;
- avant tout `erase` ou changement de carte ;
- de temps en temps, par exemple après avoir ajouté un volet. Les compteurs avancent à chaque commande, donc une vieille sauvegarde est en retard. Elle reste préférable à une perte totale, car l'écart se compte en nombre de commandes envoyées depuis.

Conserve le fichier hors du dépôt (il n'est pas secret, mais il est lié à ton installation).

### Restaurer

```
esptool.py --port /dev/ttyUSB0 write_flash 0x3FB000 rolling_codes_backup.bin
```

### Ce qui efface ce secteur

- `pio run -t erase`, ou `esptool.py erase_flash` ;
- un flash avec l'option « erase all flash contents » de l'IDE Arduino ;
- un changement de disposition du flash (ldscript) dans `platformio.ini`.

Un `pio run -t upload` normal et une mise à jour OTA n'y touchent pas. Si le firmware s'agrandit au point de recouvrir ce secteur, la compilation échoue : n'y réduis pas la taille réservée.

## Appairer un nouveau volet

Il s'agit d'enregistrer une nouvelle télécommande virtuelle dans un moteur.

1. Choisis un identifiant de 24 bits qu'aucune télécommande réelle ni aucun slot n'utilise, par exemple : `printf '%06x\n' $(( ((RANDOM<<9) ^ (RANDOM<<3) ^ RANDOM) % 16777215 + 1 ))`.
2. Affecte-le à un slot libre : `tools/somfy-config.sh set 6 a1b2c3 Garage`, et ajoute la ligne `6 a1b2c3 Garage` à `tools/remotes.conf`.
3. Compile et flashe le firmware avec `-DALLOW_PROG` (voir [installation.md](installation.md#options-de-compilation)). Retire l'option ensuite pour ne pas laisser l'appairage accessible.
4. Mets le moteur en mode programmation avec une télécommande d'origine déjà appairée : appui long sur le bouton PROG (environ 2 secondes) jusqu'au petit mouvement du volet.
5. Dans les secondes qui suivent, publie `Prog` sur le slot : `mosquitto_pub -t Somfy-6 -m Prog`. Le volet fait un second mouvement : il est appairé.
6. Teste `Up`, `My`, `Down`. Règle la position préférée si besoin avec la télécommande d'origine.

Pour **retirer** une télécommande d'un moteur, utilise la procédure de la notice Somfy du moteur. Vider le slot sur l'ESP ne désappaire rien : le moteur se souvient de l'identifiant.

## Remplacer l'ESP

1. Récupère le secteur d'un ESP encore vivant, ou ta dernière sauvegarde.
2. Flashe le firmware sur la nouvelle carte.
3. Restaure le secteur avec la commande `write_flash` ci-dessus. Les rolling codes et la configuration reviennent.
4. Si tu n'as aucune sauvegarde : l'ESP repart sans télécommande configurée et avec des compteurs à zéro ou aléatoires. Reprovisionne-le avec `tools/somfy-config.sh apply` (ton fichier `tools/remotes.conf` fait foi). Les moteurs peuvent ignorer les commandes si les compteurs sont en retard : il faut alors les réappairer avec de nouveaux identifiants (voir ci-dessus).

## Suivre la santé de la passerelle

- Console série : `pio device monitor`. Chaque commande est journalisée (`Remote 3 (Bureaux): Up`), ainsi que les rejets et les connexions MQTT.
- MQTT : `mosquitto_sub -t 'Somfy/#' -v`.
- Home Assistant : capteurs de [home-assistant.md](home-assistant.md#découverte-automatique).

Repères sains : `rssi` supérieur à -75 dBm, `reconnects` stable (il vaut 1 si la connexion n'a jamais été perdue), `dropped` et `rejected` à 0, `maxblock` stable dans le temps.

## Dépannage

| Symptôme | Cause probable | Que faire |
|---|---|---|
| Rien ne se passe, pas d'écho `/Feedback` | Wi-Fi ou MQTT coupé, ESP figé | Regarder `Somfy/status` et la console série. Après 2 minutes hors ligne, l'ESP redémarre seul |
| Écho reçu mais le volet ne bouge pas | Problème radio : antenne, alimentation du CC1101, fréquence, distance | Approcher l'ESP du volet, vérifier le 3,3 V et le câblage SPI |
| Tout marchait puis plus aucun volet n'obéit | Rolling codes perdus ou désynchronisés (flash effacé, mauvais ldscript) | Restaurer la sauvegarde, sinon réappairer |
| Aucun volet ne répond sur un ESP neuf | Aucune télécommande configurée | `tools/somfy-config.sh apply` |
| Un seul volet est muet | Son slot est vide ou son identifiant a changé | `tools/somfy-config.sh show` pour vérifier l'identifiant |
| `somfy-config.sh` répond `error auth` | `CONFIG_KEY` de `secrets.h` différente de celle flashée dans l'ESP | Utiliser la clé du firmware en service, ou reflasher avec la bonne |
| `error nonce` | Nonce périmé entre la lecture et l'envoi | Relancer la commande |
| `error locked` | Trop de messages invalides | Attendre une minute. Si tu n'en es pas l'auteur, voir [securite.md](securite.md) |
| `authfail` augmente sans que tu aies touché à la configuration | Quelqu'un publie sur les topics de configuration | Vérifier qui est connecté au broker, changer les mots de passe MQTT, et la clé si besoin |
| `rejected` augmente | Payload ou topic invalide, slot non configuré | Regarder la console série : la ligne `Rejected message on <topic>` donne le topic fautif |
| `dropped` augmente | Plus de 16 commandes en attente | Utiliser le slot « Tous », ou espacer les commandes |
| `reconnects` grimpe | Wi-Fi instable, broker qui redémarre, ou deux clients avec le même identifiant | Vérifier le signal (`rssi`), les logs du broker |
| Erreur de build « Copy secrets.h.example… » | `secrets.h` absent | Le créer depuis `secrets.h.example` |
| OTA impossible | `OTA_PASSWORD` vide, nom `somfy.local` non résolu, mauvais mot de passe | Vérifier `secrets.h` et utiliser l'adresse IP dans `upload_port` |
| Journal HA : `Payload is not supported` | `state_topic` pointé sur `/Feedback` | Retirer `state_topic` du cover (voir [home-assistant.md](home-assistant.md)) |
| Le volet rejoue une commande à chaque redémarrage de l'ESP | Commande publiée avec `retain: true` | Passer `retain: false`, et vider le topic retenu : `mosquitto_pub -t Somfy-3 -n -r` |

## Mettre à jour les dépendances

```
pio pkg outdated      # versions disponibles
pio pkg update        # met à jour dans les contraintes de platformio.ini
pio run               # vérifie que le build passe
```

La bibliothèque `SmartRC-CC1101-Driver-Lib` 3.x est une réécriture de la 2.x. Les registres de départ, les broches SPI de l'ESP8266 et la modulation par défaut (OOK, mode asynchrone) sont identiques, mais vérifie une émission réelle après chaque changement de version majeure : teste un volet avant de reposer l'ESP.
