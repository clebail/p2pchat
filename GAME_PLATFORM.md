# 🎲 Game platform: design notes

> December 2026. Version 1 is built into the app: two daily games (🧩 Haze, 🔤 Lettro) and ⚫ Go (matches,
> counting, time per move, tournaments). This document is the design of **version 2**: extract a game API from what
> version 1 taught us, and turn games into **packages** that run in a sandbox and draw through a small interface of
> our own. Built (see the roadmap): the table, the JavaScript runtime and the scene are built, Haze, Lettro and
> Go run as built-in packages, and two games you play whenever you want, 💣 Minesweeper and 📦 Cocoban, exist only
> as packages; packages are signed `.p2papp` files, shared in a conversation and installed. Haze and Lettro have
> no C++ left, nor has Go: every game runs on the generic hosts. The package format is no longer games only
> (`.p2papp`, `app.js`), and authors have their guide: [APP_GUIDE.md](APP_GUIDE.md). The roadmap is done; left for later: offering to
> install an app whose rounds arrive in a conversation.

What P2P Chat does today is in the [README](README.md); how the code is organised is in
[DEVELOPMENT.md](DEVELOPMENT.md); how to write an app is in [APP_GUIDE.md](APP_GUIDE.md).

---

## 🎯 Positioning

- **Games between friends, asynchronous, serverless, end-to-end encrypted.** Turn-based, simultaneous turns, daily
  challenges, casual co-op. Not real time: Tor adds seconds of latency, and members are often offline.
- **Hybrid co-op/competition** is the sweet spot: playing with your group (social obligation, shared goals) while
  competing inside it (rankings) or between teams. The daily games' collective streak is the first example.
- Small groups (full mesh): a few to a few dozen players.

Closest prior art: Pear/Holepunch (generic P2P app runtime, no game layer), Croquet (replicated deterministic
computation, but with relay servers), Discord Activities / Telegram Mini Apps (games inside a messenger, but
centralised). Serverless, encrypted, async-first group games is an unoccupied niche.

---

## 📚 What version 1 taught us

Version 1 was written directly in C++, on purpose: an API designed before real games ends up wrong. Three games
later, the common parts are clear.

| Need | Version 1 | Where |
|---|---|---|
| Signed, synced, relayed records | `{"t":"game", gm, rd, k, d, ts}`, protocol 19 | `gamerecord.h`, `GroupNode` |
| Who plays | a player is a person (linked devices), not a device | `GroupNode::playerOf` |
| Rounds nobody can hijack | round id bound to the creating device (nonce + hash of its address) | `Apps::roundId` |
| Deterministic rebuild | every member replays the same records to the same state, whatever the arrival order | `rebuild` of each package, `Daily::Board` |
| Conflicts without a server | longest legal chain, ties broken by smallest id; earliest end wins | `packages/go/app.js` |
| Heavy data off the UI thread | the daily grid is computed in a worker thread | `Daily::Rules::compute` |
| Cache | rebuilt once until a record arrives or devices are linked | `PackageApp::state` |
| Announcements | one system line per meaningful record, batched, never twice | `PackageApp` (`announce`) |
| Deadlines | declared timestamps, a claim cites what it waits for | `packages/go/app.js` (timeouts) |
| Spoiler-free results | the daily result is published, the UI hides it until you finish | `dailydialog.cpp` |

And the lessons, each paid for by a bug or a review finding:

- **Everything a record says is chosen by its author**, ids included: "smallest id wins" is only safe between records
  of the same author, or once the round is bound to its creator.
- **Rebuild cost is an attack surface**: a member can publish thousands of valid-looking records. Rebuilds must be
  linear in the number of records, and cached.
- **Names are untrusted text**: never interpreted as markup, never fed to `.arg()` twice.
- **Clocks are declared**: anything relying on time (deadlines, chronos) is an honest-player convenience, not a
  guarantee.

---

## 🧱 The API: three layers

```
 ┌──────────────────────────────────────────────┐
 │ Package (JavaScript, sandboxed)              │  rules + drawing, no network, no disk, no keys
 │   rebuild(events) → state, render(state) → scene, on(input) → action
 ├──────────────────────────────────────────────┤
 │ Table (C++, one per conversation and game)   │  events, players, rounds, cache, announcements,
 │                                              │  deadlines, publishing on the player's behalf
 ├──────────────────────────────────────────────┤
 │ Transport (C++, exists)                      │  signed game records, sync, relay (GroupNode)
 └──────────────────────────────────────────────┘
```

### Layer 1: transport (exists, unchanged)

`GroupNode::sendGameRecord`, `gameRecords`, `gameRecordAdded`, `gamesRevision`. The envelope does not change; `gm`
becomes the package id.

### Layer 2: the table (C++, extracted from version 1)

One `Apps::Table` per conversation and game, replacing the Go- and daily-specific code of `Conversation`:

- **Events**: authentic records turned into `{id, round, kind, payload, author, player, ts}` (today's `Go::Record`),
  with the player resolved through linked devices.
- **Rounds**: `newRound()` draws an id bound to this device; `createdBy(round, author)` is checked by the table
  before the package sees a creation event, so no package can forget it.
- **Players**: our player, the members as players (one per person), their display names.
- **Cache**: the package's state is rebuilt once per change (records, linked devices, day change), not per call.
- **Publishing**: the package asks, the table publishes. Only while handling the player's own input (a click, a key,
  a button), so a package can never publish behind the player's back or flood the conversation.
- **Announcements**: the package returns the text of an announcement for an event; the table batches them, shows
  each once, as plain text.
- **Deadlines and day changes**: the table wakes the package when a deadline or a new UTC day passes.
- **Daily helpers**: date of the round, seed derived from the conversation, collective streak (today's
  `Daily::Board`, kept in C++).

### Layer 3: the package contract (JavaScript)

The contract as built, for authors, is in [APP_GUIDE.md](APP_GUIDE.md); below, how it was designed.

A package is pure functions of the events, declared as `const app = { … }` in `app.js`. Rough shape (to be refined
while porting the games; daily games use `day(day, ctx)` and `check(data, payload, ctx)` for their rules, and
`start(data, saved, ctx)`, `played(data, payload, ctx)`, `render(data, view, ctx)`, `input(data, view, event, ctx)` →
`{view, hint, save, done}` and `result(data, view, ms, ctx)` for their interface, see `packages/lettro/app.js`;
optional: `rules(ctx)` the text above the game, `buttons(data, view, ctx)` → `[{id, label, enabled}]` beside the
chrono (`{action: id}` to `input`), `score({solved, rank, ms, time}, ctx)` the short score of the results,
`ended(data, view, ctx)` the text shown once the game is over, `announce({solved, rank, ms, time, me, name}, ctx)` the
conversation's line for a valid result; `"dictionary": "fr"` in the manifest gives `ctx.isWord`):

```js
const app = {
  // Everything below must be deterministic: same events, same result, on every device.
  rebuild(events, ctx) { /* → state: the rounds, who plays, who won… */ },
  validate(state, action, ctx) { /* → null if allowed, or a reason (checked before publishing) */ },
  announce(state, event, ctx) { /* → a line for the conversation, or null */ },

  // Interface: what to draw, and what an input means.
  render(state, view, ctx) { /* → a scene (see below) */ },
  input(state, view, event, ctx) { /* → { view } to change local state, or { publish: {round, kind, data} } */ },
}
```

- `ctx` gives the conversation's seed, today's date (UTC), our player, the players and their names, and
  `ctx.hash(text)` (SHA-256 done by the host: fast, and identical everywhere).
- `view` is local, unshared state: the selected match, a half-typed word, the marking of dead stones. The table keeps
  it per window; `setProgress` lets a package save an unfinished game (Lettro's tries today).
- Heavy work (Haze's grid) runs in a worker engine, like `Daily::Rules::compute` today.

---

## 🖼️ The interface: HTML or our own?

| | HTML in QtWebEngine | Our own: QJSEngine + scene drawn with QPainter |
|---|---|---|
| Weight | Chromium: ~130 MB more per platform | QtQml: ~5 MB |
| Sandbox | must switch off network, storage, WebRTC, DNS prefetch… and keep up with Chromium | nothing to switch off: an engine with no I/O at all |
| Platforms | MSVC only on Windows, an extra module on every CI job, Qt 5/6 API differences | part of the standard Qt install on Windows and macOS (Homebrew); one more package on Linux (`qtdeclarative5-dev`, `qt6-declarative-dev`); same API in Qt 5.15 and Qt 6 |
| Look | each game brings its own | the app's style, dark mode, fonts and scaling for free |
| Tests | screenshots | scenes are plain data: compared in unit tests |
| Freedom | anything the web can do | what the scene API offers |
| Effort | small on our side | design and document the scene API |

**Recommendation: our own interface.** P2P Chat is a privacy tool that runs over Tor; embedding a browser engine
means a large attack surface and a long list of leaks to close, for games that draw a grid, some stones and a few
buttons. The scene API is small, and it can grow with the games that need it. HTML remains possible later behind the
same package contract (`render` would return HTML instead of a scene) if a game ever needs it.

### The scene

`render` returns plain data, drawn by one generic `AppView` widget:

```js
{
  size: [9, 9],                         // logical units, scaled to the widget (aspect ratio kept)
  background: "#dcb35c",
  items: [
    { line: [0, 0, 8, 0], color: "#3d2b12" },
    { circle: [4, 4, 0.48], fill: "black", id: "E5" },          // id: the item answers clicks
    { rect: [0, 0, 1, 1], fill: "correct", text: "E", id: "cell-0" },
    { text: "Your turn", at: [4.5, -0.6], size: 0.4 },
  ],
  hover: "stone-ghost",                 // optional: what follows the mouse on clickable items
  controls: [                           // under the drawing, as native widgets
    { button: "Pass", id: "pass" },
    { button: "Resign", id: "resign", confirm: "Resign this game?" },
    { field: "word", length: 5, placeholder: "ECOLE" },
  ],
  status: "Black to play · prisoners 2 / 1",
}
```

- Primitives: line, rect, circle, path, text, and image from the package's assets (a PNG, or a part of it for a
  sprite sheet: `{image: "sprites.png", rect: [x, y, w, h], source: [x, y, w, h]}`, 1024×1024 pixels and 512 KB at
  most). Colours by name come from the
  app's palette (`correct`, `present`, `absent`, `accent`…), so dark mode works without the package knowing.
- Inputs: click on an item `id`, keys (arrows, letters, Enter), control activations. The keyboard cursor and focus
  are handled by the package (a cursor in its view, drawn in the scene).
- Text is always plain: no markup anywhere in a scene.

### Pages, for multiplayer games

A multiplayer game (go…) has more than a board: a list of matches, a tournament's standings, a challenge form. Its
package describes a **page** (`page(state, view, ctx)`), rendered with the app's widgets (`PackageDialog`): a sidebar
of items (with groups and buttons), and a main panel made of blocks: text, a scene, a row of buttons (with an optional
confirmation), a table, a list. `input` receives the selection, clicks, keys, the values of a form it asked for (shown
as a modal dialog), a tick every minute (deadlines) and the result of an action it asked the app to perform (`act`,
checked and written by the package's `action`, then published), and `{changed}` when the dialog opens and whenever the
state is rebuilt (a record arrived), so that the package can update its view. The go dialog is built this way.

---

## 🔐 The sandbox

A package is third-party code, inside an app that holds identity keys and can share a shell.

- **No capabilities by construction**: a bare `QJSEngine` has no network, file, timer or `XMLHttpRequest`; the host
  installs only `ctx` and the scene format. Nothing from the app's objects is exposed.
- **Determinism**: `Math.random` and `Date` are removed; `Math` functions whose results may differ between platforms
  (`sin`, `exp`, `pow` with fractions…) are replaced or removed in logic calls. Integers are recommended; floats are
  fine for drawing.
- **Limits**: each call is interrupted past a time budget (`QJSEngine::setInterrupted` from a watchdog); scenes,
  strings and states are capped in size; a package that fails is disabled for the conversation, with a message.
- **Publishing** only from `input`, during a player action, through the table (see layer 2).

---

## 📦 Packages

- **Content**: `manifest.json`, `app.js` and optional `assets/<name>` (images, word lists; no subfolder), 64 files
  and 2 MB at most.
  ```json
  { "id": "lettro", "name": "Lettro", "version": 2, "api": 1, "icon": "🔤",
    "kind": "daily", "description": "Guess the word of the day" }
  ```
- **File** (built): a `.p2papp` is plain JSON, with no dependency to read it:
  `{"format": 1, "files": {"<path>": "<base64>"}, "author": "<base64 Ed25519 key>", "signature": "<base64>"}`.
- **Identity** (built): the **fingerprint**, SHA-256 of the content alone: files sorted by path, each path and each
  content preceded by its length (`Crypto::pack`), so neither the order nor the formatting of the JSON changes it.
  Everybody in a match must run the same fingerprint, so the rules are the same: every record of an installed game
  cites it (built): its content starts with the fingerprint's first 16 digits and `:`, added by the host when it
  publishes and removed before the package sees the record. Records of another version (or of another package with
  the same identifier) are set aside, never mixed in: their rounds are counted (`ctx.otherVersions`, and a line under
  the game's window). A record field would have changed the signed envelope, hence the protocol; built-in games cite
  nothing, as before.
- **Signature** (built): by the author's *person* key (the one shared by their linked devices, so an author stays the
  same from one device to another), over the context `p2pchat-app-v1` and the fingerprint (which also starts
  from that context); checked before anything else is read. The install dialog shows the author, the fingerprint,
  the size and the description.
- **Tools** (built): `p2pchat --pack-app <folder> <file.p2papp>` signs a package with the profile's identity (an
  existing profile, vault opened as at start-up); `p2pchat --check-app <file.p2papp>` checks one and describes it.
- **Distribution** (built): inside the conversation, like a file (the existing multi-source, piece-checked
  transfer): 🎲 → *Installed apps…* → *Share in the conversation* attaches the `.p2papp`; opening a received one
  shows the install dialog (author named if they are a member of the conversation, warned otherwise; the installed
  version it replaces). To come: a member who receives a round of a game they do not have is offered to install it.
- **Installed apps** (built, `Apps::Library`): one `.p2papp` per package in `<data>/apps`, for every
  conversation, checked again at each start (a file damaged, modified or renamed on disk is ignored); one version per
  identifier, a new one replaces the previous; the identifiers of built-in games are reserved. Uninstalled from the
  same dialog. Each conversation hosts the installed `free` and `match` packages with a `PackageApp` (a table each;
  a new version replaces the host, the table stays) and the installed `daily` packages like the built-in ones
  (board, dialog, announcements; their results cite the fingerprint too); the 🎲 menu lists them after the built-in
  games. Another kind is refused with a message.
- **Built-in packages** (Haze, Lettro, Go) ship in the app's resources: no install dialog.
- **Versions**: `api` is the package contract version, separate from `Protocol::Version`; the app refuses packages
  that need a newer one.

---

## ⚠️ Known limits

- **No real time** over Tor. This is the positioning, not a bug.
- **No hidden information held by a client**: fog of war or dealt cards without a server need "mental poker". A
  commit-reveal helper (publish a hash, reveal later) covers simultaneous orders, bids and sealed scores; it can be
  added to the table when a game needs it.
- **Deadlines vs offline machines**: a switched-off computer must not lose unfairly; prefer long deadlines and claims
  (as in Go) to automatic losses.
- **30-day history window**: rounds must fit in it, or the table will need a separate inventory of game records
  (open matches older than 30 days are not caught up by a device that missed them).
- **Clock trust**: timestamps are declared by clients.

---

## 🎮 Candidate games

Built: 🧩 Haze, 🔤 Lettro, ⚫ Go, 💣 Minesweeper, 📦 Cocoban.

### Games you play whenever you want

Once every game is a package, two solo games come next, in this order. Unlike Haze and Lettro, they are **not daily
games**: you start a game when you like, as many as you like, and the group sees your results. They add a third kind
of package, `"kind": "free"`, next to `daily` and `match`:

- **Rounds**: one per game played, drawn with `newRound()` (bound to the device, like a go match). What the game
  needs to rebuild the grid or the level (seed, size, level number) goes in the round, so every member can check a
  published result by replaying it.
- **Results**: one record per finished game (`result`), checked by the package's `check`, like a daily result.
  Rankings per variant (size, level), personal bests; nothing to protect from spoilers, no collective streak.
- **In progress**: kept locally (`setProgress`), so a game can be closed and resumed later.
- **Menu**: an entry in 🎲 that opens the game's window, with its new games, its rankings and the current game.

How it is built: a `free` package is a whole game with no C++ of its own. `PackageApp` (in `Conversation`, one per
built-in or installed package of this kind, and of the `match` kind: the go) is its host: `rebuild`, `action` and `announce` as for go, and the window is a
`PackageDialog` page. What the kind added to the page contract, for every package:

- `ctx.round`: a fresh round id bound to this device, for a package that starts a round (it keeps it in its view);
- `menu(state, ctx)` (optional): the 🎲 entry when something waits for the player (“Go: 2 games are waiting for
  you”); `null`: name and description;
- `ctx.progress` and `save` in an `input` answer: text kept on this device between openings (the game in progress);
- `ctx.otherVersions`: for an installed game, the rounds played with another version, left out of `rebuild`;
- `{flag: id}`: a right click on a scene item;
- `tick` in a page (50 ms at least): `{tick}` more often than every minute, for a chrono or an animation (Cocoban
  walks its character one cell at a time); the page is then redrawn without rebuilding its widgets when only the
  scene changed.

1. **💣 Minesweeper** (built), from [clebail/mine](https://github.com/clebail/mine) (our own code). Beginner (9×9,
   10 mines), intermediate (16×16, 40) and expert (30×16, 99) grids; the result published is
   `<level>;<ms>;<cell>.<cell>…`, the cells revealed in order. Mines come from xoshiro128\*\* seeded with
   SHA-256(round, level, first cell). Chording (a click on a number surrounded by its flags) and a keyboard cursor
   are there; the chrono keeps running while the window is closed.
   - *First click*: always safe, as in the original. The mines are drawn from the round's seed and the first cell
     clicked, which the result carries, so the grid can still be rebuilt and checked.
   - *Ranking*: by time, per grid size; a mine that goes off is a lost game (published, ranked after the wins).
   - *No forced guesses*: not done yet. Optional, a grid redrawn until a small logic solver can finish it, so that
     rankings do not reward luck.
   - *Rerolls*: a game only exists once it is published, so a player can drop a game that starts badly and draw
     another. Accepted, like the declared chrono.
   - *Flags*: a right click on a cell, sent as `{flag: id}` (a long press on touch screens: later).
   - *Porting*: `mine.js` mixes the logic and the DOM; the logic (iterative cascade, neighbour counts, flags) moves
     to the package, the drawing becomes a scene.
2. **📦 Cocoban** (built), the box-pushing puzzle, from [clebail/sokojs](https://github.com/clebail/sokojs) (our
   own code). Push every box onto a target, one at a time: arrows, a click on a reachable cell walks there (shortest
   path, a breadth-first search: on a grid it finds the same lengths as the repository's A\*; the character walks it
   one cell every 70 ms, on the page's `tick`), a click on a neighbouring box pushes it, undo, restart. Written again for the package (one board on typed arrays, cell
   indices), with no C++ of its own, drawn with the repository's sprites (`assets/sprites.png`, the player facing
   the way of its last step).
   - *Levels*: the repository's 33 (its tutorial level, then the 32 others), in `assets/levels.txt` (`.xsb`, each
     after `; <number>`), the same for everyone so scores compare; their fingerprint is pinned by `tst_script`. They
     are the original Sokoban levels (Thinking Rabbit): **their rights are not ours, to be checked before the app is
     distributed**. Levels of our own could replace them as another package (other levels, other results).
   - *Results*: `<level>;<ms>;<moves>`, moves in LURD notation (`l u r d` a step, `L U R D` a push), runs shortened
     (`3l`), replayed by every member; undone moves are not published. *Ranking* per level: fewest pushes, then
     moves, then time; each player's best game, and how many they solved.
   - *Name*: our own, not "Sokoban" (a trademark).

### Later, to test the API on new shapes

1. **Weekly Raid** (co-op + individual ranking). The group fights a shared boss; each member gets 3 actions per day;
   combos need coordination. Shared randomness, no hidden information.
2. **Conquest** (team vs team, Diplomacy-like). Orders submitted with commit-reveal, resolved simultaneously. Needs
   teams and commit-reveal in the table.
3. ~~**Territory canvas** (pixel-war style)~~: discouraged, cooldowns cannot be enforced without a trusted clock.

---

## 🚀 Roadmap (one commit per step)

1. **Extract the table** in C++ from the Go and daily-game code of `Conversation`; Go, Haze and Lettro run on it
   unchanged (same tests, no behaviour change).
2. **The JavaScript runtime**: sandboxed engine, deterministic `Math`, watchdog, `ctx`; Lettro's rules as a built-in
   package, checked against the C++ rules on the same records.
3. **The scene and `AppView`**: Lettro's interface in JavaScript; screenshots compared with today's.
4. **Haze, then Go, as packages**: worker engine for Haze's grid, host hash for Go's superko; the C++ versions go away.
5. **💣 Minesweeper**, the first game played whenever you want: `free` packages (`PackageApp`) and the 🎲 menu,
   flags in `AppView`, game in progress kept, chrono tick (see "Games you play whenever you want").
6. **📦 Cocoban**, the box-pushing puzzle: the repository's levels, moves replayed to check results.
7. **Package format**, in three commits: (a) the `.p2pgame` file (now `.p2papp`), its fingerprint and signature,
   the command-line tools (built); (b) sharing in the conversation, install dialog, installed games kept and
   uninstalled (built); (c) the fingerprint cited by each round, the 🎲 menu built from the installed games (built).
8. **No C++ of its own for any game**, in five commits (the five games are the examples, no template game):
   (a) daily games generic (built): one dialog for all, everything game-specific in the package (rules, buttons,
   score, announcements, the word at the end, the dictionary from the manifest), the 🎲 entries from the manifests,
   daily packages installable; Haze's and Lettro's C++ removed, their tests pinned to what it gave; (b) Go on the
   generic host (`PackageApp`), the menu's counter from an optional package function (`menu`), Go's C++ removed,
   its tests pinned on logs written by its former generator (built); (c) packages are apps, not only games (built):
   `.p2papp` files in `<data>/apps`, `app.js` declaring `const app`, the signature context `p2pchat-app-v1`,
   `--pack-app` and `--check-app`, the install dialogs speak of apps (the records' protocol does not change);
   then the code follows (built): `src/apps/`, the `Apps` namespace, `AppView`, `PackageApp`, `AppInstallDialog`
   (the `"game"` records keep their name, `gamerecord.*`); (d) the package guide (built): [APP_GUIDE.md](APP_GUIDE.md),
   the contract of each kind, the sandbox, records and rounds, scenes, packing, a checklist, and a complete poll
   app run by the tests (`guideExampleRuns`) so that it stays true.

Beyond games: polls, shared lists, group planning are also deterministic rebuilds over signed records (the guide's
example is a poll). The real product may be a **serverless mini-app platform**, with games as its showcase.
