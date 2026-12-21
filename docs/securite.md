# Sécurité

Ce document explique ce qui est protégé, par quoi, et ce qu'il faut régler de ton côté.

## Ce qui est protégé

| Action | Protection |
|---|---|
| Modifier les télécommandes (slots, identifiants, libellés) | **Signature HMAC-SHA256** avec `CONFIG_KEY`. Un accès au broker ne suffit pas |
| Mettre à jour le firmware par OTA | Mot de passe `OTA_PASSWORD` |
| Envoyer `Up`, `Down`, `My` | **Uniquement** les droits MQTT du broker (identifiants, ACL) |
| Lire l'état, le diagnostic, la configuration publiée | Droits MQTT du broker |

Les commandes de volet ne sont **pas** signées. Quelqu'un qui obtient un accès en écriture à `Somfy-<n>` peut ouvrir et fermer les volets, comme avant. Il ne peut en revanche ni redéfinir les télécommandes ni appairer de nouveaux moteurs. Protège donc le broker (voir plus bas).

## Menaces couvertes par la signature

| Menace | Résultat |
|---|---|
| Un client MQTT quelconque publie sur `Somfy/config/<n>/set` | Rejeté (`error auth`), compté dans `authfail` |
| Un message de configuration légitime est capturé puis rejoué | Rejeté (`error nonce`) : le nonce a changé après son application |
| Un message est modifié en transit | Rejeté, la signature ne correspond plus |
| Quelqu'un tente des signatures au hasard | Après 5 échecs en une minute, la configuration est verrouillée une minute. Une signature à deviner fait 256 bits |
| Un message signé est capturé, jamais livré, puis rejoué plus tard | Possible tant que le nonce n'a pas changé. Il change à chaque modification acceptée, à chaque reconnexion MQTT et toutes les 10 minutes |

Le verrouillage a un coût : quelqu'un qui peut publier peut bloquer ta configuration une minute en envoyant des messages invalides. Les commandes de volet ne sont pas affectées.

## La clé de configuration

`CONFIG_KEY` est dans `secrets.h`, sur ton poste, et dans le flash de l'ESP. Règles :

- 24 caractères au minimum, générés au hasard : `tools/somfy-config.sh keygen`.
- Ne la mets ni dans git, ni dans Home Assistant, ni dans un topic MQTT, ni dans une automation. Quelqu'un qui peut lire la configuration de Home Assistant n'a pas à pouvoir reconfigurer tes volets.
- Garde-la dans un gestionnaire de mots de passe : si tu perds `secrets.h`, tu dois reflasher l'ESP en USB pour en poser une nouvelle.
- Le script la passe à `openssl` en argument : elle est visible dans la liste des processus de ta machine pendant l'exécution. Lance-le sur un poste dont tu es le seul utilisateur, ou passe la clé par `SOMFY_CONFIG_KEY` depuis un coffre.

### Changer la clé

1. Génère une nouvelle clé et remplace `CONFIG_KEY` dans `secrets.h`.
2. Reflashe l'ESP (USB ou OTA). Les rolling codes et la configuration sont conservés.
3. L'ancienne clé ne signe plus rien d'accepté. Le script utilise la nouvelle clé de `secrets.h`.

À faire si tu penses que la clé a fuité, ou si un poste qui la contenait n'est plus de confiance.

## Protéger le broker MQTT

Le firmware ne chiffre pas le trafic MQTT (pas de TLS) : identifiants, commandes et nonces circulent en clair sur ton réseau local. La signature protège la configuration contre la modification et le rejeu, pas contre la lecture. Pour le reste :

1. **Authentification obligatoire** : pas de connexion anonyme (`allow_anonymous false` sous Mosquitto). Un compte par usage : l'ESP, Home Assistant, ton poste d'administration.
2. **ACL** : limite chaque compte à ses topics. Droits utiles :

   | Compte | Droits |
   |---|---|
   | Passerelle (l'ESP) | lecture de `Somfy-<n>` et de `Somfy/config/+/set` ; écriture de `Somfy-<n>/Feedback`, `Somfy/status`, `Somfy/diag`, `Somfy/config/nonce`, `Somfy/config/result`, `Somfy/config/<n>` et, pour la découverte Home Assistant, `homeassistant/binary_sensor/somfy-<chipid>/status/config` et `homeassistant/sensor/somfy-<chipid>/<clé>/config` (12 clés, listées dans [home-assistant.md](home-assistant.md#découverte-automatique)) |
   | Home Assistant | écriture de `Somfy-<n>` ; lecture de `Somfy/status` et `Somfy/diag` |
   | Administration | écriture de `Somfy/config/+/set` ; lecture de `Somfy/config/#` |

   Les topics `Somfy-<n>` se listent un par un dans l'ACL : `Somfy-#` n'est pas un filtre MQTT valide, un joker occupant un niveau entier. Teste l'ACL avec `mosquitto_pub` avant de l'adopter : une ACL trop stricte coupe la passerelle.
3. **Réseau** : le broker n'est joignable que depuis ton réseau local ou un VLAN dédié aux objets connectés, jamais exposé sur Internet. Wi-Fi en WPA2 ou WPA3 avec un mot de passe long.
4. **Ports** : n'ouvre pas le port MQTT 1883 vers l'extérieur du réseau.

Le mot de passe Wi-Fi, ceux du broker et celui de l'OTA sont dans `secrets.h` et dans le flash de l'ESP : toute personne qui a l'ESP en main (accès physique) peut les lire avec un câble USB. Les rolling codes aussi. Garde la passerelle dans un endroit non accessible aux visiteurs.

## Ce qui reste hors de portée

- Quelqu'un qui capte le signal radio à 433 MHz pendant un appui peut rejouer **cette** trame, mais le moteur rejette un rolling code déjà vu : c'est la protection du protocole RTS, limitée par nature.
- Un attaquant qui obtient un accès en écriture aux commandes du broker peut actionner les volets (voir plus haut).
- Un attaquant avec accès physique à l'ESP peut lire la clé, les identifiants et les rolling codes.
- Rien n'est signé sur les commandes de volet ; pour aller plus loin, il faudrait signer aussi les commandes ou passer le trafic en TLS, ce que ce firmware ne fait pas.

## Liste de contrôle

- [ ] `CONFIG_KEY` aléatoire, de 24 caractères ou plus, dans `secrets.h` et dans un gestionnaire de mots de passe
- [ ] `OTA_PASSWORD` renseigné et unique
- [ ] Broker : authentification obligatoire, un compte par usage, ACL en place
- [ ] Broker non exposé sur Internet
- [ ] Wi-Fi WPA2/WPA3
- [ ] `tools/remotes.conf` et `secrets.h` absents de git (`git status` doit être propre)
- [ ] Capteurs `Somfy/status` et `authfail` suivis dans Home Assistant ([home-assistant.md](home-assistant.md))
