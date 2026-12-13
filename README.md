# Stream3DS : ton MacBook sur une Old 3DS

Écran du Mac sur l'écran du haut, joystick droit et boutons sur l'écran tactile.

## Installer sur la 3DS (FBI)

Il faut une 3DS avec Luma3DS et FBI.

![QR code](qr.png)

1. Ouvre **FBI** → **Remote Install** → **Scan QR Code**.
2. Vise le QR code ci-dessus et confirme.

Si le QR code ne passe pas : télécharge [Stream3DS.cia](https://github.com/aminebelgomari2-spec/stream-old-3ds/releases/download/latest/Stream3DS.cia), copie-le sur la carte SD, puis FBI → **SD** → `Stream3DS.cia` → **Install CIA**.

## Connecter au Mac (macOS 13 ou plus récent)

1. Ouvre l'app **Terminal** du Mac et colle cette ligne :

   ```sh
   curl -L -o ~/stream3ds-mac https://github.com/aminebelgomari2-spec/stream-old-3ds/releases/download/latest/stream3ds-mac && chmod +x ~/stream3ds-mac && ~/stream3ds-mac
   ```

2. La première fois, dans **Réglages Système → Confidentialité et sécurité**, active **Terminal** dans :
   - **Enregistrement de l'écran** (voir l'écran)
   - **Accessibilité** (souris et clavier)

   Puis quitte Terminal avec Cmd+Q, rouvre-le et lance `~/stream3ds-mac`. Si macOS demande d'accepter les connexions entrantes, accepte.
3. Le Terminal affiche un **code à 4 chiffres** et l'**adresse du Mac**.
4. Sur la 3DS, même Wi-Fi que le Mac : lance Stream3DS. Le Mac est trouvé tout seul. Appuie sur **A** et tape le code (une seule fois). Si le Mac n'est pas trouvé, appuie sur **Y** et tape son adresse.

Les fois suivantes : `~/stream3ds-mac` sur le Mac, **A** sur la 3DS.

## Commandes

Bouton **MANETTE / SOURIS** en bas à gauche de l'écran tactile.

| 3DS | Mode manette | Mode souris |
|---|---|---|
| Joystick tactile | regarder (souris) | bouger le curseur |
| Circle pad | ZQSD (WASD) | bouger le curseur |
| A | Espace | clic gauche |
| B | Maj | clic droit |
| X / Y | E / R | Entrée / Échap |
| R / L | clic gauche / clic droit | clic gauche / clic droit |
| START / SELECT | Échap / Tab | Entrée / Tab |
| Croix | flèches | flèches |
| ZL / ZR (tactile) | Q / F | clic gauche (CLIC G) / clic droit (CLIC D) |
| L3 / R3 (tactile) | Ctrl / V | molette haut / bas |
| MENU / ENTRÉE (tactile) | Entrée | Entrée |

- **CLAVIER** : tape un texte avec le clavier de la 3DS, il est écrit sur le Mac.
- **L=L / L=ZL** : avec L=ZL, les gâchettes L et R deviennent ZL et ZR.
- **ZOOM x1 / x2 / MAX** : agrandit la zone autour du curseur pour pouvoir lire. MAX est le plus lisible. Le zoom ne change pas la taille des images envoyées.
- **RAPIDE / ÉQUILIBRÉ / NET** : RAPIDE (demi-résolution) pour les jeux, NET pour lire du texte.
- **START + SELECT pendant 1 s** : revenir au menu.

Pour changer les touches et la vitesse de la souris : modifie `~/.stream3ds.json` sur le Mac puis relance le serveur.

## Les boutons ne font rien ?

C'est presque toujours l'autorisation **Accessibilité** du Mac : la 3DS affiche alors un bandeau rouge. Active **Terminal** dans Réglages Système → Confidentialité et sécurité → Accessibilité (s'il est déjà coché, retire-le avec **−** puis ajoute-le avec **+**), quitte Terminal avec Cmd+Q et relance.

## Moins de latence

- Mac branché en **Ethernet** à la box, ou en Wi-Fi 5 GHz sur la même box. La 3DS ne fait que du 2,4 GHz.
- 3DS près de la box, pas de gros téléchargements en même temps.
- Mode **RAPIDE** pour jouer.

## Limites

- macOS ne permet pas à une appli sans autorisation spéciale d'Apple de créer une fausse manette : le mode manette envoie des **touches clavier et la souris**.
- L'écran tactile de la 3DS ne détecte qu'**un doigt** : impossible de tenir le joystick et de toucher ZL en même temps (utilise L et R).
- Pas de son : il reste sur le Mac.
- À utiliser sur ton Wi-Fi à la maison : le flux n'est pas chiffré.

## Comment ça marche

Le Mac n'envoie que les zones de l'écran qui ont changé, en petites images JPEG (UDP), et ne prépare la suivante que lorsque la 3DS a pris la précédente : aucune file d'attente, donc le retard ne s'accumule pas. La 3DS décode sur ses deux cœurs, et les boutons sont envoyés par un fil séparé, sans attendre la vidéo.

`source/` : app 3DS · `mac/` : serveur (`mac/build.sh`) · `tests/` : test de bout en bout (GitHub Actions).
