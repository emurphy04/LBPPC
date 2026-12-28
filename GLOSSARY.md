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

## The on-screen keyboard

**On-screen keyboard**:
The PS4-style text-entry panel LBPPC draws over the game whenever the game asks the player for text, played with a controller, the mouse or the PC keyboard.
_Avoid_: OSK (in prose), IME, text box, keyboard (alone: in LBPPC that means the PC keyboard)

**PC keyboard**:
The physical keyboard. Its keys type into the on-screen keyboard's text field while that is up, or into the open chat bar; otherwise they are the game's (or the menu's) keys.
_Avoid_: keyboard (alone, where the on-screen keyboard could be meant)

**Typing player**:
The player whose controller types on the on-screen keyboard: the player the game's text request names, or player 1 when that player isn't known or has no controller.

**On top**:
The on-screen keyboard takes input only while it is on top, meaning no in-game menu is open over it. Underneath a menu it waits, unchanged.

**Prediction bar**:
The row of the on-screen keyboard between the text field and the keys, where suggestions appear.

**Suggestion**:
A word offered in the prediction bar to finish the word the player is typing. The player's text changes only when they pick one; nothing is corrected or completed on its own.
_Avoid_: autocomplete, autocorrect, prediction, candidate

**Word list**:
The common English words, each ranked by how common it is, that suggestions come from before the player has taught the keyboard anything.
_Avoid_: dictionary

**Learned word**:
A word the player has used, kept between game runs with the number of times they used it. A word is used when it appears in text the player confirms and was not already in the text the keyboard opened with; cancelled text teaches nothing.
_Avoid_: user dictionary, history

## Chat

**Chat bar**:
The game's own one-line text entry, typed on the PC keyboard, whose text appears as the player's speech bubble. It is part of the game, unlike the on-screen keyboard, which LBPPC draws.
_Avoid_: chat box, chat window

**Chat key**:
The PC keyboard key that opens the chat bar. With no chat key set, there is no chat bar.
