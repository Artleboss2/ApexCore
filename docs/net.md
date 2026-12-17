# Module réseau optionnel

Le module `src/net/` ajoute du multijoueur de base et des tests de synchronisation
sans bibliothèque tierce. Il est compilé dans `renderbud` mais aucun jeu solo ne
dépend de lui : si le réseau n'est pas utilisé, aucun socket n'est ouvert et aucun
traitement n'est exécuté.

## Transport

- `Transport` est une interface abstraite : `bind`, `close`, `isOpen`,
  `localAddress`, `send`, `receive` non bloquant.
- `UdpTransport` utilise les sockets système : Winsock2 (`ws2_32`) sous Windows,
  sockets POSIX ailleurs. Les sockets sont non bloquantes (`FIONBIO` ou
  `O_NONBLOCK`). Un port local à 0 est résolu par `getsockname`.
- `resolveLocalAddress` accepte `localhost`, `127.0.0.1` et toute adresse IPv4
  numérique, sans DNS.
- `MemoryBus` / `MemoryTransport` simulent le réseau de façon déterministe :
  perte (`setDropEvery`), duplication (`setDuplicateEvery`) et réordonnancement
  (`setSwapQueued`). `receive` renvoie 0 quand aucun datagramme n'attend.
- Toute réception est bornée à `kMaxPacketSize` (1200 octets) ; un datagramme
  trop grand ou plus grand que la capacité fournie est jeté.

## Format des paquets

En-tête fixe de 28 octets, en little-endian :

| Offset | Taille | Champ |
| --- | --- | --- |
| 0 | 4 | magie `APXN` (`0x4E585041`) |
| 4 | 2 | version du protocole (`1`) |
| 6 | 1 | type (`ConnectRequest=1`, `ConnectAccept=2`, `Heartbeat=3`, `Snapshot=4`, `Reliable=5`, `ReliableAck=6`) |
| 7 | 1 | drapeaux, doit valoir 0 |
| 8 | 4 | identifiant de séquence du paquet |
| 12 | 4 | accusé de réception courant |
| 16 | 4 | masque d'accusés |
| 20 | 4 | taille du payload (max 1172 octets) |
| 24 | 4 | checksum FNV-1a sur l'en-tête (champ checksum mis à zéro) et le payload |

`PacketWriter` borne chaque écriture à la capacité (plafonnée à 1200 octets) et
renvoie 0 après débordement. `PacketReader` rejette toute taille incorrecte, tout
drapeau non nul, toute version ou tout type inconnus, tout checksum invalide et
toute lecture hors bornes. `World::parseState` valide en plus la structure d'un
snapshot (en-tête, compte, bornes, slots triés, valeurs finies).

L'état du monde (`src/core/world.*`) est sérialisé ainsi : en-tête de 16 octets
(magie `APWS`, version, drapeaux, tick, nombre d'entités), puis 40 octets par
entité vivante dans l'ordre des slots (slot, génération, position xyz, rotation
Euler YXZ, clip d'animation simple, temps d'animation). Un snapshot contient au
plus 28 entités pour tenir dans un paquet.

## Connexion et canaux

`Connection` gère :

- **Handshake** : le client envoie `ConnectRequest` avec un nonce (renvoyé à
  intervalle régulier tant qu'il n'est pas connecté) ; le serveur accepte et
  renvoie `ConnectAccept` avec le même nonce. Un accept avec un autre nonce est
  rejeté. Un `ConnectRequest` dupliqué sur une connexion acceptée renvoie
  l'accept (perte de l'accept supportée).
- **Heartbeat et timeout** : heartbeat périodique et détection d'inactivité
  (`config.timeout`) qui passe la connexion en `TimedOut`.
- **Canal non fiable** : `sendUnreliable` / `sendSnapshot` envoient des
  `Snapshot` sans retransmission ; la file de réception est bornée (4 snapshots,
  le plus ancien est jeté).
- **Canal fiable ordonné** : `sendReliable` limite le payload à 256 octets et
  garde au plus 32 messages non acquittés. Le récepteur livre dans l'ordre,
  tamponne les messages hors séquence dans une fenêtre de 32, déduplique les
  séquences déjà livrées et renvoie `ReliableAck` (accusé cumulatif : prochain
  numéro attendu). L'émetteur renvoie les messages non acquittés après
  `reliableRetransmitInterval`.

## Snapshots, interpolation et prédiction

`SnapshotInterpolator::ingest` parse et valide un état sérialisé ; il rejette les
ticks plus anciens ou égaux au dernier tick reçu. `apply(renderTick, world)`
applique l'état à `world` en interpolant positions, rotations et temps
d'animation entre le snapshot précédent et le dernier (alpha borné à [0,1]).

`ClientPrediction` applique immédiatement les entrées locales (vitesse
configurable, pas de temps borné), conserve une liste bornée de 64 entrées non
acquittées et, lors de `reconcile(tickAutoritaire, étatServeur)`, repart de
l'état serveur puis rejoue les entrées postérieures au tick acquitté.
`applyTo(world)` met à jour l'entité locale sans effacer le reste du monde.

## Serveur headless

`NetServer` possède un socket UDP, accepte jusqu'à 8 connexions (plafond borné),
valide chaque datagramme, expulse les pairs silencieux et diffuse un snapshot du
`World` à chaque intervalle (`snapshotInterval`, 50 ms par défaut). `update` ne
crée aucune fenêtre et n'alloue rien ; `start` échoue proprement si le socket ne
peut pas être lié.

## Vérification

```bash
cmake --build build --target ApexNetCheck -j 4
./build/ApexNetCheck.exe
```

`ApexNetCheck` vérifie : codec de paquets (bornes, roundtrip, corruption,
types), sérialisation du monde (slots épars, NaN, versions, capacité), transport
mémoire (perte, réordonnancement, duplication, adresses), handshake, heartbeat
et timeout, canal fiable (perte + renvoi, ordre, déduplication, fenêtre bornée),
rejet de paquets aléatoires/corrompus sans crash ni déconnexion, snapshots avec
interpolation et prédiction locale, puis une boucle UDP réelle en loopback avec
serveur headless, livraison de snapshot et rejet de paquets corrompus.

## Limites

- Pas de matchmaking, pas de découverte de serveurs, pas de NAT traversal, pas
  de chiffrement ni d'authentification au-delà du nonce de handshake.
- Résolution locale uniquement (loopback / IPv4 numérique) ; pas de DNS.
- Un snapshot est limité à 28 entités ; au-delà, aucun snapshot n'est envoyé.
- Pas de fragmentation : un message fiable est limité à 256 octets.
- Le serveur est un seul thread, sans salle ni persistance ; jusqu'à 8 clients.
