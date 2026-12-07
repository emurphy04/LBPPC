# LBPPC

LittleBigPlanet 3 (PS4) running natively on the PC.

## Online co-op

**Online co-op**:
Players on different PCs playing in one game together, connected through the community servers.
_Avoid_: multiplayer (alone), netplay

**Local co-op**:
More than one player on the same PC, each with their own controller.

**Direct**:
Two players' games reach each other without the server in between.

**Relay**:
The shadNet server passing two players' game traffic between them when their games can't reach each other directly. A game whose traffic goes this way is **relayed**.
_Avoid_: TURN, proxy

**Sync check**:
The game's comparison of every player's world, made every 60 world frames.

**Diverged**:
A session the game ended because its sync checks kept differing.
_Avoid_: desync (alone)

**Held**:
A game whose players stay frozen after a level load while the other player's game plays on.
_Avoid_: stuck, frozen (alone: a frozen game stops altogether)

**Co-op rig**:
Two LBPPC games on one PC playing online co-op against local copies of the servers, for testing.
