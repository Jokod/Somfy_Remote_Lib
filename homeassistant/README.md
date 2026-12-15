# Package Home Assistant

[packages/somfy_volets.yaml](packages/somfy_volets.yaml) regroupe tout ce que Home Assistant doit connaître de la passerelle Somfy, dans un seul fichier.

| Section | Entités créées |
|---|---|
| `input_number` | `input_number.volets_<pièce>_position` : position estimée de chaque volet |
| `mqtt` | `cover.volets_<pièce>` (un par slot), `binary_sensor.somfy_passerelle`, sept capteurs de diagnostic `sensor.somfy_*` |
| `template` | `cover.volets_<pièce>_pos` : les volets « positionnables », à utiliser dans les tableaux de bord et les scènes |
| `script` | `script.set_cover_position_timed` : amène un volet à une position en le faisant bouger pendant une durée calculée |
| `automation` | alerte « passerelle hors ligne », fin d'alerte, alerte « configuration refusée » |

Les noms, les `unique_id` et les entités sont ceux déjà utilisés par ton installation (`cover.volets_tous`, `cover.volets_bureaux_pos`, `script.set_cover_position_timed`, etc.) : les tableaux de bord et les automations existantes continuent de fonctionner.

## Pré-requis

- L'intégration MQTT de Home Assistant, branchée sur le même broker que la passerelle.
- La passerelle flashée et provisionnée : chaque `Somfy-<n>` ci-dessous doit correspondre à un slot configuré (`tools/somfy-config.sh show`). Dans ce package : 0 Tous, 1 Chambre Mia, 2 Chambre, 3 Bureaux, 4 Salon, 5 Cuisine.

## Installation

1. Fais une sauvegarde de Home Assistant.
2. Dans `configuration.yaml`, active les packages si ce n'est pas déjà fait :
   ```yaml
   homeassistant:
     packages: !include_dir_named packages
   ```
3. Copie `packages/somfy_volets.yaml` dans le dossier `packages/` de ta configuration Home Assistant.
4. **Supprime les anciennes définitions**, sinon Home Assistant signale des doublons (`unique_id` ou entité déjà existante) et ignore les nouvelles :
   - dans tes fichiers YAML : les anciens blocs `template: cover:` et `mqtt: cover:` des volets ;
   - dans l'interface : les aides `input_number.volets_*_position` (Paramètres, Appareils et services, Entités ou Aides) et le script `set_cover_position_timed` (Paramètres, Automations et scènes, Scripts) s'ils ont été créés par l'interface. Note leurs positions avant de les supprimer.
5. Outils de développement, YAML, **Vérifier la configuration**, puis redémarre Home Assistant.
6. Contrôle :
   - `binary_sensor.somfy_passerelle` est `on` ;
   - chaque `cover.volets_<pièce>` est disponible ;
   - une commande `Up` puis `My` sur un volet de test fonctionne (essaie d'abord le volet « Bureaux »).
7. Si les positions des volets ne sont plus à jour, règle les `input_number` à la main (Outils de développement, Actions, `input_number.set_value`).

Si tu préfères garder les aides et le script dans l'interface, retire simplement les sections `input_number:` et `script:` du fichier.

### Retour en arrière

Supprime le fichier du dossier `packages/`, restaure les anciennes définitions (ou la sauvegarde de l'étape 1) et redémarre.

## Adapter le package

- **Ajouter un volet** : pour un nouveau slot `<n>`, copie un bloc dans chacune des sections `input_number`, `mqtt: cover`, `template: cover` et dans `timings` du script, en changeant le nom, le `unique_id`, le `command_topic: "Somfy-<n>"` et l'identifiant de position.
- **Changer les durées de course** : modifie `timings` dans le script (secondes pour une course complète, en ouverture et en fermeture). Chronomètre un volet de bout en bout avec la télécommande d'origine.
- **Changer le mode de notification** : les alertes utilisent `persistent_notification`. Remplace-les par ton service (`notify.mobile_app_…`) dans les `actions`.
- **Renommer une pièce** : change `name` côté Home Assistant ; côté passerelle, renomme le slot avec `tools/somfy-config.sh set` (le libellé n'a aucun effet sur le pilotage).

## Comportements à connaître

- **État supposé.** Les volets RTS n'ont pas de retour de position. L'état d'un `cover.volets_<pièce>` est supposé (`optimistic`), et la position vient du chronométrage du script. Elle dérive si tu utilises la télécommande d'origine.
- **Disponibilité.** Les covers deviennent `unavailable` quand la passerelle est hors ligne (dernière volonté `Somfy/status`). Les commandes ne sont alors pas envoyées.
- **Pas de `state_topic`.** `Somfy-<n>/Feedback` publie `Up`, `Down` ou `My`, qui ne sont pas des états de volet : les utiliser provoquait l'erreur `Payload is not supported`.
- **Arrêt.** Le bouton stop d'un volet positionnable envoie `My`, mais n'arrête pas un script de positionnement déjà lancé. À son terme, le script renvoie `stop` (donc `My`) : si le volet est alors immobile, `My` l'envoie à sa position préférée.
- **Un volet à la fois.** Le script est en mode `restart` : lancer un positionnement pendant qu'un autre est en cours annule le premier, et le volet concerné n'est pas arrêté avant la fin de sa course. Pour commander plusieurs volets, utilise le groupe « Tous » ou enchaîne les positionnements.

Ces deux derniers points existaient déjà dans le script d'origine, repris ici à l'identique.
