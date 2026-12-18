# Contribuer

Merci de votre intérêt ! Ce dépôt utilise le **Developer Certificate of Origin (DCO)** au lieu d'un accord
de contribution.

## Signer ses commits (DCO)

En signant un commit, vous certifiez avoir le droit de soumettre ce code sous la licence du projet.
Le texte complet est dans le fichier [DCO](DCO). Concrètement, chaque commit doit se terminer par une ligne
à votre nom et avec votre e-mail, identiques à ceux de l'auteur du commit :

```
Signed-off-by: Prénom Nom <adresse@exemple.org>
```

Git l'ajoute pour vous avec l'option `-s` :

```sh
git commit -s -m "Description du changement"
```

Pour ne jamais l'oublier, activez le hook fourni (une fois par clone) :

```sh
git config core.hooksPath .githooks
```

Si vous avez oublié de signer :

```sh
git commit --amend -s --no-edit        # dernier commit
git rebase --signoff main              # tous les commits de la branche
git push --force-with-lease
```

Une vérification automatique (`.github/workflows/dco.yml`) bloque les pull requests dont un commit n'est pas signé.

## Avant de proposer un changement

- Le firmware doit compiler sans avertissement (`pio run`). La compilation est aussi vérifiée sur GitHub.
- Une fois installée, la passerelle n'est souvent joignable que par le Wi-Fi. Un changement ne doit jamais
  empêcher l'OTA : testez la mise à jour avec `tools/test_ota.py` avant de proposer une modification
  du démarrage, du réseau ou de la page web.
- Les durées se calculent par différence (`nowMs() - t < délai`), jamais en comparant deux instants.
  Voir `src/clock.h`.
- N'envoyez aucune écriture sur un bus RS485 en service pendant les tests : `--broadcast` écrit sur tous
  les esclaves.
- Ne versionnez pas `include/secrets.h` : il contient vos identifiants.
