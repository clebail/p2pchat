# 💬 P2P Chat

> Peer-to-peer group messaging, with no server to host and nothing to configure.

A small group messenger written in Qt 6 / C++ for Linux, macOS and Windows, with an Android version for phones
([android/README.md](android/README.md)):
- **no server to host**;
- **no router setup**: it works behind any home router, on 4G, behind CGNAT, and so on;
- outgoing connections to **ports 443/80** only;
- end-to-end encryption;
- **shared console**: open your console to another member so they can watch, or even type,
  commands that run on your computer;
- **password manager**: your logins synchronized between your devices, vaults shared with a conversation, and a
  Chrome extension to fill them in;
- **synchronized folders**: folders kept the same on your devices, in the manner of Syncthing.

Building from source, running the tests and finding your way around the code: see
[DEVELOPMENT.md](DEVELOPMENT.md).

---

## 🧅 How it works

Each copy of the program starts its own **Tor** instance and publishes an *onion service* on it: a fixed
`xxxx.onion` address that can be reached from anywhere without opening a port. Tor is only used as a
transport. You host nothing, and nobody else can read the messages.

### Getting connected (once per person)

1. Someone clicks **Create a conversation** (or ⋮ → *Invite someone…*). A `P2PCHAT-…` code appears: their onion
   address plus the group secret (128 bits). They can send it with the **Send by email…** button.
2. The invited person clicks **I received a code** and pastes it.
3. On connection, each side sends the list of members it knows: the newcomer discovers all the others and
   connects to each of them (full mesh, no centre).

Any member can invite someone else. Once connected, the group no longer depends on whoever created it: B and C
can talk even when A is offline. Members also relay messages (with duplicate filtering), which covers the case
where a direct link is not established yet.

### Several devices

One person can use P2P Chat on several devices, all online at the same time. On the device already in use:
⋮ → *My devices* → *Link another device…* shows a `P2PLIEN-…` code, valid for 10 minutes and for a single use.
On the new device: ⋮ → *My devices* → *Link this device to my account…*, then enter the code. The new device
receives the person's identity, nickname, avatar and dictionary, and joins their conversations with the last 30
days of history. Each device keeps its own onion address: other members see two devices of the same person. A
device that has already introduced itself under its own identity can no longer be linked.

After that, linked devices stay in sync through a hidden group that connects only that person's devices:
nickname, avatar and dictionary (the most recent wins, dictionaries are merged), conversations joined (on one
device, then on all) and left (on one device, so on all). A device that administers a conversation makes the
person's other devices administrators too, once each: removing that role later is respected. Each conversation's
notification setting follows too (the most recent choice wins), and so does the message being written (draft):
start it on one device, finish it on another. Messages read on one device are read on all: they leave the unread
count, and if they arrive later on another device, it neither counts nor notifies them.

⋮ → *My devices* → *Linked devices…* lists the person's other devices; *Unlink…* removes one for good: it is no
longer recognized as that person, neither by their other devices nor by the members of their conversations, is
no longer synchronized, and keeps its conversations under its own identity. For a lost or stolen device, also tick
the exclusion box: it is excluded from the conversations you administer, and their secret is renewed.

### History synchronization

Whenever two members connect, each sends the IDs of its messages from the last 30 days, and receives in return
the ones it is missing, with their author's signature. Each recovered message is checked, then inserted at its
place in the timeline.

- A computer that was switched off catches up on what was said as soon as it meets any member.
- You can write even when nobody is online: the message is delivered on the next connection, directly or through
  another member who already has it.
- A member cannot make up or alter messages, since signatures are checked. They can only fail to pass on what
  they have.
- A new member does not receive messages from before they joined, unless the person inviting them ticks
  “Share the last 30 days of history with the invited person” in the invitation window (handy for adding one of
  your own devices). The permission applies to people who join within 7 days.
- *Clear conversation* is purely local: this computer's history is erased and will not be downloaded again.
  Others keep theirs, and you cannot erase a message on their side.
- App records (games, polls…) have an inventory of their own, with its own limits: a long go match or a busy
  tournament never pushes messages out of the exchange, nor the other way round (protocol 20; with an older
  version, a single inventory as before).
- In an inventory, each author takes their turn: a member who floods records, or dates them ahead, only pushes
  their own out of it. Inventories received more often than every few minutes on the same connection are ignored.
- Recovered messages trigger a single notification (“n messages received while you were away”).

### Presence and reconnection

A member is “online” when a direct, authenticated connection to them is open. Each side sends an encrypted ping
every 30 s; with no news for 100 s, the connection is closed.

Each member also tells the others which members they are directly connected to. A member you have not reached
yet, but whom someone else sees online, is shown “online via …”: messages reach them through that member.

Offline members are retried at growing intervals (10 s, 20 s, 40 s… up to 90 s), so as not to keep Tor busy all
the time. For 2 minutes after Tor starts, the network comes back or the computer wakes up, retries stay at
every 10 s. The delay resets when the member connects to us, when one of their messages reaches us through a
relay, when another member sees them online, as soon as any connection succeeds (Tor works), when the network
comes back (Qt 6.4 and later), on wake-up, or with ⋮ → *Reconnect now*. After sleeping for more than 110 s,
connections are reopened without waiting for the idle timeout.

---

## ✨ Features

### Conversations

- **Several conversations**, each with its own members, invitation code and history, listed in a column on the
  left (name, last message, unread count, kept across restarts, like the message being written); it collapses when the window is narrow (☰ button). ＋ → *New
  conversation…* or *Join with a code…* (without leaving the others). One identity and one Tor service for all
  of them. ⋮ → *Leave conversation…*, then *Delete conversation…* to erase its history.
- **Direct invitation**: ⋮ → *New conversation with…* (tick members of the current conversation), or
  *Members…* → *Private conversation*. No code to copy: the invitation goes through the encrypted connection
  already open with each of them, and they accept it or not. It is only accepted if it really comes from its
  author (their address and identity key). An existing private conversation with that member is reused.
- **Conversation name** (⋮ → *Rename conversation…*): reserved for administrators, it applies to every member
  (signed, the most recent wins), including those who join later. After you leave, the conversation keeps the
  last known name.
- **Conversation avatar** (⋮ → *Conversation avatar…*): reserved for administrators, shared with every member
  like the name. It is shown in the conversation column and in the header; without an image, a circle with the
  initial of the conversation name, in the same colour for every member (with no name chosen by an
  administrator, each member sees the others' nicknames, hence a different initial). It disappears when you
  leave the group.
- **Your avatar** (⋮ → *Change avatar…*): an image cropped to a square and scaled down (96 px), shared by all
  your conversations and visible to their members. Without an image, a coloured circle with your nickname's
  initial. Signed by its author and relayed by the other members, like the conversation name; *Remove* erases it
  on their side too. Older versions of P2P Chat do not show it.

### Messages

- Mobile-style bubbles, avatars, grouped messages, date separators.
- **Hovering over a message** shows a small bar at the corner of the bubble: quick reactions and ↩ *Reply*.
- **Reply** (right-click → *Reply*): a “Replying to …” banner appears above the input field (✕ or Esc to
  cancel). The reply shows a quote of the original message; clicking it jumps there. The quote carries the
  author's own signature: nobody can change it or add one while relaying. Older versions of P2P Chat show replies
  without the quote (and relay them intact); the status line tooltip points out members on an old version. A
  reply to one of your messages is highlighted and notified (“Alice replied to you”).
- **Edit or delete a message** (right-click → *Edit*, *Delete*): the edit is signed, synchronized with absent
  members, and the message shows “edited”; once deleted, it becomes “Message deleted”, without image or file. An
  administrator can also edit or delete other people's messages (their name then appears: “edited by X”,
  “Message deleted by X”). A former administrator keeps this right only over messages posted while they were one.
  Versions before 13 do not see these changes, and nothing guarantees that a deleted
  message disappears from every disk.
- **Reactions** (👍 ❤️ 😂 😮 😢 🎉): right-click a message → *React*, or click an existing badge to add or remove
  yours; hover over a badge to see who reacted. Each reaction is signed by its author, synchronized and relayed
  like messages (not sent to older versions, which would ignore it).
- **Multi-line input**: Enter sends, Shift+Enter adds a new line; the field grows up to 6 lines. `` `code` ``
  and ` ``` ` blocks are shown in a monospace font (the backticks are hidden, but kept when you copy the
  message).
- **Mentions**: typing `@` suggests members' nicknames (arrows then Enter or Tab), `@tous` for everyone. With
  the list closed, Tab completes like in a terminal (the nickname if it is the only match, otherwise the list).
  Mentions appear in bold; a message that mentions you has a yellow bubble, and its notification says so (“Alice
  mentioned you”). They are found in the signed text: nothing changes in the protocol, and nobody can add one
  while relaying a message.
- **Links** are clickable (http, https, www.). They open in your browser, so **outside Tor**: a confirmation
  reminds you of this the first time.
- **Search** (Ctrl+F): matches are highlighted, ignoring case and accents; Enter for the previous (older) match,
  Shift+Enter for the next one, Esc to close.

### Images and files

- **Images**: 🖼 button left of the input field, drag and drop a file or image anywhere on the window, or paste
  (Ctrl+V) a screenshot. A preview appears above the input field (✕ to remove it); you can add a caption before
  sending. The image is scaled down (1600 px at most) and recompressed as a JPEG of 150 KB at most, then sent
  inside the message itself: encrypted, signed by its author, synchronized and relayed like text. Click an image
  to view it full size, *Save…* or *Copy*. An **animated GIF** of 150 KB at most is sent as is and plays in the
  conversation (“GIF” badge); a heavier one is sent as a still image (the preview says so). Only visible GIFs
  are animated. Older versions of P2P Chat show a placeholder asking to update.
- **Files** (100 MB at most): 📎 button, drag and drop or paste a file; an image stays an image. The bubble shows
  the type, name, size and status. Files of 2 MB or less are downloaded automatically, others with a click on
  *Download*; an interrupted download resumes by itself. Any member who has the file can provide it, even in
  part: it is requested from several members at once, rarest pieces first, and the downloader announces its
  progress so it can serve as a source in turn. The bubble shows “from Alice, Bob”. Each piece is checked
  against the author's signed announcement (a source that provides a fake one is dropped). Click a received file:
  *Open* (with a warning for anything that is not a common image, document, media file or archive: programs,
  scripts, shortcuts…; the copy is marked as downloaded from the Internet on Windows and macOS); right-click: *Save as…*, *Cancel download*. Files are kept
  for 30 days and erased with the conversation.

### 📅 Daily games

Five games a day for the whole conversation, from the 🧩 button at the top (✔ in front of those already played
today). Every member gets the **same game**, computed from the date (UTC) and the conversation: nothing is
exchanged to play.

- **🌀 Haze, the daily puzzle**: a 6×6 grid with a few numbered cells and sometimes walls. Draw a single path
  through every cell, from neighbour to neighbour, touching the numbers in order from 1 to the last one. Drag with
  the mouse (going back over the previous cell erases it, clicking a cell of the path cuts it there), or use the
  arrow keys and Backspace. Each grid has exactly one solution.
- **🧱 Casa, the daily tiling**: a 6×6 board with a few dead cells, and a set of pieces of seven shapes (a single
  square, a domino, an S, an L of three squares, a T, a P of five squares and an L of four), not always all of them
  and each one twice at most. Cover every free cell with all the pieces, without overlaps. Each piece can be turned
  (no mirror) and placed small (each square covers one cell) or large (each square covers 2×2 cells): working out
  which ones are large is part of the puzzle. Pick a piece below the grid, use *Turn* and *Enlarge*/*Shrink*, then
  click a cell to place it there (centred on it as far as possible); click a placed piece to take it back, or drag it.
  Keyboard: R turns, + and - resize, arrows move, Backspace removes. The window shows how many cells are left to
  cover. Any valid tiling counts.
- **🔤 Lettro, the daily word**: find a 5-letter French word in 6 tries at most. After each try, a letter turns
  green (right place), yellow (in the word, elsewhere) or grey (not in the word); the on-screen AZERTY keyboard
  shows what you already know. Accents are ignored (“école” is typed ECOLE). Tries must be French words when a
  French dictionary is installed (cf. *Dictionaries* in DEVELOPMENT.md). The word is shown once your game is over.
- **🎻 Quatuor, the daily groups**: sixteen French words, four groups of four to find (fruits, words that follow
  “porte-”, slang for money, homophones…), one group of each level, from the simplest (orange) to wordplay (brown).
  Pick four words and *Submit*; four mistakes allowed, and “one away…” when three of the four go together. Some words
  seem to fit two groups, but each grid has exactly one solution. *Shuffle* rearranges the words; Enter submits,
  Escape deselects. A found group turns into a coloured band; a lost game shows them all.
- **🏹 Filo, the daily arrows**: a 20×20 grid filled with winding arrows, each one pointing the way of its head.
  Click an arrow: it slides out of the grid straight ahead if nothing is in its way; otherwise it bumps into another
  one (both shown, with the way between them) and you lose a heart. Clear the grid before losing your three hearts.
  Removing an arrow never blocks another, so every grid can be cleared: the game is to see which arrows are free.
  Zoom with Ctrl + wheel, a touchpad pinch or two fingers.
- **Results**: when you finish, your result is published to the conversation (“🌀 Alice solved today's Haze in
  1:42”, “🔤 Bob found today's Lettro in 4 tries”, shown at the time it was played, also after a restart) and
  ranked with the others' (Lettro: fewest tries first, then time; Quatuor: fewest mistakes, then time; Filo: fewest hearts lost, then time). Others only see your score, never your path or
  your words. Finished without network (Tor not ready yet), it waits and leaves as soon as the network is back,
  still counting for the day it was played. The chrono starts the first time you open the day's game on a device
  and keeps running across restarts; an unfinished Lettro, Quatuor or Filo keeps its tries too (on that device only, never
  published). Each member checks every published result against the day's game, so nobody
  can claim a solution they did not find; the time itself is declared by each player and cannot be checked.
- **Group streak**, per game: consecutive days on which at least half of the members succeeded. Your linked
  devices count as one player.
- Requires every member to run this version (protocol 19); older versions simply don't see the results.

### 💣 Minesweeper

A game you play whenever you want, as often as you want, from the 🧩 button: reveal every cell without a mine.

- **Three levels**: beginner (9×9, 10 mines), intermediate (16×16, 40 mines), expert (30×16, 99 mines). The first
  click is always safe, as are its neighbours.
- **Playing**: click to reveal a cell (empty areas open by themselves), right click to put or remove a flag, click a
  number surrounded by as many flags to reveal its other neighbours; or the arrow keys, Enter and F. A game in
  progress is kept on this device when the window closes (one per level); the chrono starts at the first click and
  keeps running. On a phone, a long press puts or removes a flag.
- **Results**: every finished game, won or lost, is published to the conversation; the wins are announced (“💣 Alice
  cleared a beginner grid in 42 s”, with a record of the conversation pointed out). *Rankings*: per level, each
  player's best time, wins and games played. Every member checks a result by replaying it on the same grid (the
  mines are drawn from the game's id and the first click), so nobody can claim a game they did not play; the time is
  declared.
- **Package only**: the whole game is written in JavaScript (`src/apps/packages/mines`), with no C++ of its own.

### 📦 Cocoban

The box-pushing puzzle, from the 🧩 button, whenever you want: push every box onto a target, one at a time, never
pulling.

- **33 levels**, the same for everyone, from an easy first one to big puzzles; the list shows those you solved and
  your best score.
- **Playing**: arrow keys for one step (pushing the box in front if it can move), a click on a cell to walk there by
  the shortest path (step by step, as if you had used the arrows; another key or click stops the walk), a click on a
  neighbouring box to push it; *Undo* (or Backspace) as often as you like, *Restart*. On a phone, swipe up, down,
  left or right for one step (or one push), and pinch with two fingers to zoom on the board.
  A level in progress is kept on this device; the chrono starts at the first step and keeps running.
- **Results**: a solved level is published and announced (“📦 Alice solved Cocoban level 3 in 97 pushes and 230
  moves”, with a record of the conversation pointed out). *Ranking* per level: fewest pushes, then fewest moves,
  then time. Every member replays the published moves to check them; the time is declared.
- **Package only**: the whole game is written in JavaScript (`src/apps/packages/cocoban`), drawn with the sprites
  of [sokojs](https://github.com/clebail/sokojs). The levels are those of
  the original Sokoban: their rights are to be checked before distributing the application.

### 🧰 Installed apps

Games, and later other small apps, can also come as a `.p2papp` file, signed by its author, shared in a
conversation like any file. To write one, see [APP_GUIDE.md](APP_GUIDE.md); the design and its reasons are in
[APP_PLATFORM.md](APP_PLATFORM.md).

- **Installing**: open a received `.p2papp` (or 🧩 → *Installed apps…* → *Install from a file…*). The dialog shows
  the app, its author (named if they are a member of the conversation, with a warning otherwise), its fingerprint,
  its size and the installed version it would replace. A modified file is refused: its signature no longer matches.
- **Sandbox**: an app has no access to the network, your files or your keys, and publishes nothing without an action
  of yours in its window.
- **For every conversation**: an installed app is kept on this device and appears in the 🧩 menu, after the
  built-in games; 🧩 → *Installed apps…* lists them, shares one in the open conversation, or uninstalls it.
- **Asking for one**: when other members use an app you do not have, a bar above the input says so. *Request the
  app*: a member who has it attaches it to the conversation by themselves (as soon as they are online), then
  *Install…* shows the usual install dialog. ✕ stops suggesting it.
- **Versions**: everybody plays with the same version. Games played with another version of an installed game are
  not shown (the window says how many); installing that version shows them again. Daily games, games played
  whenever you want and matches between members can all be installed.

### ⚫ Go

Correspondence go between members of a conversation, one game or a whole tournament, from the 🧩 button (“⚫ Go: 2 games are waiting for you”
when it's your move or a challenge is waiting for your answer).

- **New challenge…**: pick a member, the board (9×9, 13×13 or 19×19), your stones (black, white or random) and the
  time per move (1, 3 or 7 days).
  They accept or decline; you can withdraw your challenge until then. The conversation shows the challenge, the
  start and the end of the game, not every move.
- **Playing**: on your move, the stone follows the mouse where the move is legal and a click plays it (or arrow keys
  and Enter); *Pass* and *Resign* below the board. Chinese rules: captures, no suicide, positional superko, 7.5
  points of komi for white. Every member can follow every game of the conversation; your linked devices play as
  you.
- **No server, same game for everyone**: each move is a signed record citing the previous one, and every device
  replays them. If a player publishes two different moves (two devices, or cheating), the line the opponent answered
  wins; nobody can take back a move once it was answered.
- **Counting**: two passes in a row end the game. Click the dead groups to mark them (territories show as small
  squares, the score follows) and propose this count; your opponent sees it, accepts it or proposes another one. Or
  either of you resumes the game, the player who did not pass last plays next. Area scoring: stones on the board plus
  surrounded territory.
- **Time per move**: the deadline shows under the board. Past it, the player waiting can *Claim the win*, as long as
  they have not played since (a late move does not prevent it). During counting, a proposal left unanswered for the
  same delay can be closed as agreed. Times are declared by each device and cannot be checked.
- **🏆 Tournaments**: *New tournament…* (a name, the board, the time per move); members sign up, then the organizer
  starts it with 3 to 10 players. Everyone plays everyone, all games at once, colours set by the pairing; a win is
  worth one point. The window shows the standings and the tournament's games, the conversation its start and winner.
- **Limit**: records are synced over 30 days: a device that missed older moves cannot catch up on them.

### Notifications and presence

- **Notifications** (⋮ → *Notifications*, per conversation): all messages, mentions and replies only, or none;
  “do not disturb” (for all conversations) for 1 hour or until 8 a.m. tomorrow. The unread count stays up to
  date. *Hide message text* (for all conversations, and followed by your other devices) keeps the author in
  notifications but replaces the text with “New message”.
- **Native notifications** with the application icon when a message arrives and the window is not in front.
  Clicking the notification reopens the window. On Android, see [Android](#android) for messages received while the
  application is in the background.
- **New messages**: when you come back to the window, a red separator marks the first message received while you
  were away, and the list scrolls there. If you have scrolled up, a “↓” button at the bottom right shows how
  many messages arrived since and takes you back down.
- **“Alice is typing…”** appears under the title while a directly connected member is typing (signal sent at most
  every 3 s, never stored or relayed).
- Hovering over the status line under the title shows each member's state (last error, time of the next
  attempt). A member not yet directly connected, but connected to another member, appears “online via …”:
  messages go through that member.
- Arrivals and departures are grouped: consecutive “X is online” / “X disconnected” fit on a single line (click
  to expand). A disconnection is only announced if the member has not come back after 60 s and no other member
  still sees them online.

### 🔑 Passwords

A password manager (⋮ → *Passwords…*): your logins, kept encrypted and synchronized between your linked devices,
with no server; and, if you wish, a vault shared with a conversation.

- **Master password**: chosen the first time, per device (each device may have its own). It protects this device's
  key; without it, nothing in the vault can be read on this device. Forgotten: choose a new one, and another of
  your devices, unlocked and connected, hands the vault back.
- **Entries**: title, website, username, password, notes. Search (title, website, username), the password shown
  on request, a generator (20 characters: letters, digits, symbols).
- **Copying**: the username, password or website goes to the clipboard, marked as secret (KDE's and Windows'
  clipboard history do not keep it), and is cleared after 30 seconds if it is still there.
- **Import**: a CSV export from RoboForm, Bitwarden, Chrome, Firefox… (columns recognized by their header); entries
  already in the vault are skipped, and the app offers to delete the exported file, which holds the passwords in
  clear.
- **Locking**: after 5 minutes without activity in the window, or 5 minutes after it is closed.
- **Synchronization**: complete (no 30-day limit), even between locked devices: entries travel and are kept
  encrypted with the vault's key, which each of your devices receives sealed for itself. The most recent change
  of an entry wins, deletions included.
- **Shared vaults** (⋯ → *Create a shared vault…*): one per conversation, visible to all its members on all their
  devices; the vault is chosen at the top of the window, and an entry can be moved from one vault to another. Your
  personal vault is never sent to the other members.
- **Chrome extension** (⋯ → *Chrome extension…*, on a computer): fills your logins in Chrome, Chromium, Brave or
  Edge, as long as P2P Chat is open and the vault unlocked. P2P Chat declares itself to the browser and puts the
  extension in a folder; you load it once from `chrome://extensions` (Developer mode → *Load unpacked*), then click
  *Pair* in it and confirm in P2P Chat. Its panel lists the logins of the site in the tab (a click fills the page),
  searches all vaults, and saves the site to your personal vault (with a generated password if you wish);
  **Ctrl+Shift+L** fills the page when the site has a single login. A password is only given for the site it
  belongs to (or `www.` and subdomains), unless you pick the entry yourself in the search. Not filled: login forms
  inside a frame from another site. A browser installed as a Flatpak or a Snap cannot start P2P Chat's go-between.
- **Leaving**: when a device is unlinked, or a member leaves or is removed, the vault's key changes: what is added
  or changed afterwards no longer reaches them. What they had already received, they keep (change those passwords
  if needed).

### 📁 Synchronized folders

Folders kept the same on your linked devices (⋮ → *My devices* → *Synchronized folders…*), in the manner of
Syncthing: what changes on one reaches the others, over Tor, device to device, with no server. Meant for documents
(a few GB): Tor is slower than a local network. Not yet on Android.

- **Sharing**: *Add a folder…*, choose it and the devices to share it with; each of them is told and accepts it
  (*Accept…*), choosing where to keep it. Files already in the accepting folder are added to the others'.
- **Types**: *send and receive*; *send only* (changes from the other devices are not applied here); *receive only*
  (changes made here are not sent, and give way to the next version).
- **Nothing is lost**: a file deleted or replaced by another device is kept for 30 days in `.p2pchat-versions/`, at
  the folder's root. A file changed on two devices at once (a conflict): the most recent wins, and the other is
  kept beside it as `name.sync-conflict-<date>-<device>.ext`, which reaches the other devices like any new file. A
  change beats a deletion.
- **Not synchronized**: links (never followed), empty folders, names that would not be valid on every system
  (forbidden by Windows, two names differing only by case…), and files listed in `.p2pchat-ignore` at the folder's
  root (one rule per line, like `.gitignore`: `*.log`, `/drafts`, `cache/`, `!keep.log`; this device only), plus
  system and office lock files. The window lists what was left aside and why.
- **Safety**: a folder whose root has lost its `.p2pchat-folder` marker (an unmounted disk) is left alone, so it does
  not look emptied; a file changed here is never replaced before being seen; a received file is written aside and
  put in place only once complete and checked.
- **State**: the window shows each folder's state (scanning, up to date, files to fetch, failures, paused, conflict
  copies) and what could not be applied (retried later). Changes made here are seen within seconds: the folders
  are watched (on Windows, and beyond 2000 subfolders, they are scanned every minute instead), and scanned again
  every 10 minutes anyway; *Scan* looks at once. Reading large changed files happens in the background. *Stop
  synchronizing…* keeps the files.

### Everything else

- **Spell checking** (⋮ → *Spell checking*): unknown words are underlined in red in the input field, once the
  word is finished. Right-click offers corrections and *Add to dictionary* (personal dictionary, kept). Language:
  same as the interface (default), French, English, or off. Code, links, mentions, numbers and acronyms are not
  checked. Uses Hunspell and the LibreOffice dictionaries (see [DEVELOPMENT.md](DEVELOPMENT.md#dictionaries)).
- **Language** (⋮ → *Language*): French or English. *Automatic* (default) follows the system: French if it is
  the preferred language, English otherwise. The change applies at the next start. Dates and file sizes follow
  the chosen language.
- **Dark mode**: the interface follows the system (macOS, Windows, Android, or the desktop theme on Linux), light or
  dark, and switches as soon as the system does. Game boards keep their own colours.
- **Single instance**: starting P2P Chat again while it is already open (for example hidden in the system tray)
  simply shows the existing window.
- **Linux / Windows**: icon in the system tray, with a red badge when there are unread messages. The close
  button hides the window in the tray. To quit: right-click the icon → *Quit*, or ⋮ → *Quit P2P Chat*. If the
  desktop has no system tray (GNOME without the AppIndicator extension), the close button quits normally.
- **macOS**: the close button hides the window without quitting. Clicking the Dock icon reopens it, and Cmd+Q
  quits. The number of unread messages shows as a badge on the Dock icon. On first launch, macOS asks for
  permission to show notifications. Notifications only work from the `P2PChat.app` bundle, not when running the
  binary directly.

---

## 🖥️ Shared console

To help someone out or work together on one machine: A opens a console on their computer and shares it with a
member B. Both see the same thing; commands only run on A's computer.

1. A chooses ⋮ → **Share my console…**, picks an online member and ticks, or not, “Allow this person to type
   commands”.
2. B receives the offer (with a notification if the window is hidden) and chooses **Open console** or
   **Decline**. Without an answer, the offer expires after 2 minutes.
3. A terminal window opens on each side. A's shell starts in it; the window title and a message at the top of
   the console recall the mode (control or read-only).

During the session:
- A can **give or take back control** at any time (⋮ menu). In read-only mode, what B types is ignored, and it is
  A's computer that enforces this.
- The console size is the smaller of the two windows.
- To stop: `exit` in the console, close its window, or ⋮ → *Stop console sharing* / *Leave …'s console*.
- **Lost connection**: the session stays open for up to 2 minutes while the connection recovers. A keeps working
  normally; when it comes back, B receives what was displayed in the meantime (up to 1 MB; beyond that, a message
  points out the lost part). What B types during the outage is ignored, never run blindly later. A message lost
  on the way is requested again automatically.
- One shared console at a time, with a single guest. B only sees what is displayed after they arrive.
- Over Tor, the echo of B's keystrokes takes about half a second to a second: comfortable for commands, less so
  for a full-screen editor.

Terminal window used:
- **Linux**: konsole, gnome-terminal, xfce4-terminal, kitty, alacritty, foot, wezterm, x-terminal-emulator or
  xterm, in that order. The `P2PCHAT_TERMINAL` variable forces another one (called with `-e command`).
- **macOS**: iTerm2 if installed, otherwise Terminal. `P2PCHAT_TERMINAL=Ghostty` (application name) forces
  another one. The shell runs as a login shell, as in Terminal (`~/.zprofile` is read).
- **Windows** (10 version 1809 or later): a console window of its own, or a Windows Terminal tab if it is the
  default terminal. The shell is PowerShell 7 if installed, otherwise Windows PowerShell; `P2PCHAT_SHELL`
  forces another one (for example `cmd.exe`).

In the shared shell, the `P2PCHAT_SHARED_WITH` variable holds the guest's nickname (handy to show it in your
prompt).

---

## 🚀 Getting started

### Install tor

P2P Chat starts its **own** tor instance. It is independent of any system service, and its SOCKS port is picked
at random.

| System | Installation |
|---|---|
| Linux | `sudo apt install tor`. No need to enable the service. |
| macOS | `brew install tor`, **or** Tor Browser installed in Applications, **or** copy `tor` (+ its `.dylib` files) into `P2PChat.app/Contents/MacOS/` |
| Windows | “Tor Expert Bundle” (torproject.org): copy its `tor\` folder next to `p2pchat.exe`. Tor Browser on the Desktop works too. |

The program also looks in `/opt/homebrew/bin`, `/usr/local/bin` and the `PATH`. The error menu lets you pick the
executable by hand (`torPath` setting).

### Install P2P Chat

There are no prebuilt packages yet: build it from source as explained in
[DEVELOPMENT.md](DEVELOPMENT.md#building). On macOS, the application is not signed: on first launch,
right-click → **Open**.

### Android

An APK to install by hand (no Play Store), for arm64 phones running Android 9 or later, with Tor built in: nothing
else to install. Building it (Tor and its dependencies compiled from their signed sources, then the APK) and
installing it are explained in [android/README.md](android/README.md).

On a phone, the window shows one page at a time (the conversation list, then a conversation), and games and apps
open full screen: a long press acts as a right click, two fingers zoom and move the board. By default the
application stays connected in the background (a foreground service with a discreet notification keeps Android from
closing it or cutting its network), so messages arrive and are notified at once; on first launch it asks to be
exempted from battery optimization. Turned off (⋮ › Notifications › *Stay connected in the background*), Android cuts
its network in the background, and every 15 minutes a check gives it back for 2 minutes, so pending messages arrive
and yours leave. Either way the application must keep running: do not swipe it away from the recent apps; if it
stops, a “Messages not checked” notification invites you to reopen it. The shared console is not available on
Android.

To try the phone layout on a computer: `P2P_PHONE=1 ./p2pchat`.

---

## 🔒 Security

**Verify a member's identity** (⋮ → *Verify a member's identity…*). A member's key is remembered the first time
you meet: if someone had altered the invitation code on the way, nothing would point it out. The safety code
(30 digits, a fingerprint of both identities) is the same on both computers: compare it out loud, on the phone
or in person. If it matches, click *The codes match*: the member is marked ✔ (next to their name in the
conversation and in the members' status).

- **Transport**: Tor onion service. Traffic is encrypted end to end, no relay knows both the sender and the
  recipient, and members do not see each other's IP address.
- **Channel**: on each connection, an ephemeral **X25519** key exchange, then **HKDF-SHA256** salted with the
  group secret, then **ChaCha20-Poly1305**, with counters that prevent replay and reordering. Without the secret,
  the connection is refused from the first message. Recorded traffic stays unreadable even if the secret leaks
  later.
- **Identity**: each device has an **Ed25519** key. The invitation code contains the inviter's key, and the other
  members' keys are remembered the first time they meet (the keyring is kept even after leaving the group). Each
  device signs its handshake (its two ephemeral keys and its onion address): someone who has the code cannot
  impersonate another member. A key only announced by another member's list is provisional: the key seen when
  P2P Chat itself connects to that member's onion address (which Tor guarantees) confirms it or replaces it, with
  a warning. A confirmed or verified key is never replaced.
- **Messages**: the author signs every message (ID, address, nickname, text, time). A message altered on the way
  or attributed to someone else is rejected. Messages, reactions and edits are also signed for their conversation:
  a member of two conversations cannot copy one from one into the other.
- **Linked devices**: one person can use several devices, attached to a shared person key by a certificate signed
  twice, by the person and by the device. Without the device's key, nobody can claim someone else's device. The
  first certificate seen for a device sets its person: a device that later claims to belong to someone else is
  refused. The safety code between two people is derived from their person keys: a single check covers all their
  devices.
- **Unlinked device**: a revocation signed by the person, relayed by each conversation and sent along with the
  certificates; it is final, even against a more recent certificate. A stolen device keeps the person key: it must
  be excluded from your conversations (secret renewed), and it could still unlink the person's other devices;
  changing the person key is not supported. It cannot pass a device of its own off as one of the person's: once a
  device of a person has been unlinked, a new device of that person is only accepted if one of its known, still
  linked devices vouches for it (the device that links a new one always does; the one that unlinks vouches for
  those that remain).
- **Linking a device**: the linking code gives the person key to whoever enters it; it works only once, for 10
  minutes, and must only be passed on to yourself. The connection is encrypted like a conversation's, with the
  code's secret acting as the password, and the new device checks that the key of the device it reaches is the
  one in the code.
- **Avatars**: signed by their author (a conversation's by an administrator, and tied to the group), accepted
  only for members of the conversation. A received image is only decoded if it is a JPEG of at most 16 KB and
  192 × 192 pixels. A member only receives the avatars of the conversation's members, nothing about the contacts
  of your other conversations.
- **Exclusion and secret** (⋮ → *Members…*: roles, presence, *Make administrator*, *Exclude…*, *Renew
  secret…*): the group's creator is its first administrator; an administrator can appoint others, remove that
  role or step down, as long as one remains (without changing the secret). Decisions (exclusions, new secret)
  form a chain of records signed by an administrator, which every member checks and passes on; the fingerprint
  of the first one identifies the group and is part of the invitation codes. Excluding a member renews the
  secret: the new one only travels over encrypted connections, to the remaining members. The old one stays
  accepted for 30 days, but only for already known, non-excluded members, who then receive the new one; an old
  invitation code no longer lets anyone in. The excluded member is told. Leaving the group is announced to the
  others (signed announcement).
- **History**: each line is stored with its author's signature and checked again on load. “⚠ invalid signature”
  flags an altered or made-up line, and “⚠ unsigned” a line in the old format. Deleting a line is not detected.
- **Encryption on disk** (ChaCha20-Poly1305), with a random key kept by the system keychain: Keychain on macOS,
  Secret Service (GNOME Keyring, KWallet…) on Linux, DPAPI on Windows. Encrypted: the history, line by line; the
  attached files, piece by piece, stored under names that do not reveal their content; and in the configuration,
  the group secrets, the identity keys, and what tells who you talk to (nicknames, members, conversation names,
  avatars, other members' keys and certificates), drafts, the personal dictionary and the key of your onion service. An existing history or configuration is encrypted on the first
  launch with a keychain, and existing files in the background. Without a keychain (for example a minimal Linux
  desktop), everything stays unencrypted, and P2P Chat says so once; it is encrypted as soon as a keychain is
  available. On Android there is no keychain yet: everything stays unencrypted, in the application's private
  folder, which other applications cannot read. To open a file, P2P Chat hands an unencrypted copy to the
  application that opens it; these copies are deleted when P2P Chat starts and quits (on Linux, they live in
  memory, in `/run/user`; never in a shared temporary folder).
- **Sensitive files**: the configuration (from its creation) and the history are readable by the user only. The local server only
  listens on `127.0.0.1`.

> [!WARNING]
> **Limits**
> - the invitation code lets people into the group: send it over a trusted channel;
> - an excluded member keeps the history already received; members on a version before 11 do not follow a secret
>   renewal and must be invited again;
> - notifications show the text of messages, unless *Hide message text* is checked (⋮ → *Notifications*);
> - the encryption key lives in the system keychain: if it is deleted from there, or the configuration is copied
>   to another computer, the identity and the conversations of that configuration cannot be read any more. A
>   program running under your account can also ask the keychain for it;
> - tor's SOCKS port listens on `127.0.0.1`: the other accounts of the computer can send their own traffic
>   through it (they see nothing of yours: its control port needs a cookie readable by you only);
> - a program running under your account can talk to the local socket of the browser extension as if it were the
>   extension: only P2P Chat's extension can ask to be paired, one request at a time, and you must accept it;
> - the configuration still shows, unencrypted, dates and settings (the onion addresses that name some of its
>   entries are replaced by names derived from the key);
> - **shared console**: the guest sees everything displayed in the console and, with control, runs commands with
>   the host's rights. Only give control to someone you trust. Only the chosen member can join the session
>   (identity checked with their Ed25519 key), and nothing is accessible without the host's consent for each
>   session.

---

## 📁 Where your data lives

The configuration (`p2pchat.ini`) is in `~/.config/p2pchat/` (Linux), `~/Library/Preferences/p2pchat/` (macOS)
or `%APPDATA%\p2pchat\` (Windows); on Android, everything is in the application's private folder. It also holds
the key of your onion service, so your onion address: Tor receives it at startup and never writes it to disk.
Conversations are in the application's data folder (`~/.local/share/p2pchat/p2pchat/`, `~/Library/Application Support/p2pchat/p2pchat/`…): one
`conversations/<id>/` subfolder per conversation, with its history and files; `tor/` only holds Tor's cache;
`passwords.json` is the password vault (entries encrypted, this device's key sealed by its master password);
`folders/` holds the list of synchronized folders and their indexes (encrypted with the at-rest key). `chrome-extension/` is the browser extension put there by ⋯ → *Chrome extension…*.
