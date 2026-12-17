# 🧩 App platform: design

P2P Chat runs small **apps** inside a conversation: games, polls, shared lists. They are JavaScript packages, run in
a sandbox, drawn by the app itself, and shared between members with no server. This document is the design and its
reasons: how it is layered, what the sandbox guarantees, how packages are identified and shared, and what it cannot
do.

What P2P Chat does is in the [README](README.md); how the code is organised is in [DEVELOPMENT.md](DEVELOPMENT.md);
how to write an app is in [APP_GUIDE.md](APP_GUIDE.md). The eight built-in apps (🌀 Haze, 🧱 Casa, 🔤 Lettro,
🎻 Quatuor, 🏹 Filo, ⚫ Go, 💣 Minesweeper, 📦 Cocoban) are packages too, with no C++ of their own.

---

## 🎯 Positioning

- **Asynchronous, serverless, end-to-end encrypted.** Turn-based games, simultaneous turns, daily challenges,
  casual co-op, polls. Not real time: Tor adds seconds of latency, and members are often offline.
- **Playing with your group while competing inside it** is the sweet spot: the daily games' collective streak and
  their rankings, a go tournament.
- **Small groups** (full mesh): a few to a few dozen members.

Closest prior art: Pear/Holepunch (generic P2P app runtime, no app layer of this kind), Croquet (replicated
deterministic computation, but with relay servers), Discord Activities and Telegram Mini Apps (apps inside a
messenger, but centralised). Serverless, encrypted, asynchronous group apps is an unoccupied niche.

---

## 🧱 Three layers

```
 ┌──────────────────────────────────────────────┐
 │ Package (JavaScript, sandboxed)              │  rules + drawing: no network, no disk, no keys
 │   rebuild(events) → state, page / render → what to draw, input → action
 ├──────────────────────────────────────────────┤
 │ Table and hosts (C++)                        │  events, players, rounds, cache, announcements,
 │   Apps::Table, PackageApp, ScriptDailyDialog │  deadlines, publishing on the player's behalf
 ├──────────────────────────────────────────────┤
 │ Transport (C++)                              │  signed records, sync, relay (GroupNode)
 └──────────────────────────────────────────────┘
```

- **Transport**: records `{"t":"game", "gm":<app>, "rd":<round>, "k":<kind>, "d":<payload>, "ts"}` (protocol 19,
  `gamerecord.h`), signed by their author, bound to the conversation, synchronized and relayed like messages, with an
  inventory of their own (`inv-game`, protocol 20, `History::SplitVersion`). The envelope is the same for every app;
  the rules belong to the package.
- **Table** (`Apps::Table`, one per conversation and app): authentic records turned into events
  `{id, round, kind, payload, author, player, ts}`, the player being a person (linked devices count as one); rounds
  drawn with `newRound()` and bound to the device that created them (`createdBy`), checked before the package sees a
  creation event; local state per app.
- **Hosts**: `PackageApp` for `free` and `match` apps (state rebuilt once per change and cached, actions,
  announcements, the 🧩 entry), its window `PackageDialog` (a page: sidebar, text, scenes, buttons, tables, forms);
  `ScriptDailyDialog` and `Daily::Board` for `daily` apps (the day's grid computed in a worker thread, results,
  ranking, collective streak). A package publishes only through its host, and only while handling the player's own
  input: one request (or one form) per gesture, a tick shortly after it at most, never in answer to its own result
  (`PackageDialog`). So it can never publish behind the player's back or flood the conversation.
- **Package**: pure functions of the events, declared as `const app = { … }` in `app.js`. The contract of each kind
  is in [APP_GUIDE.md](APP_GUIDE.md).

### Lessons, each paid for by a bug or a review finding

- **Everything a record says is chosen by its author**, ids included: "smallest id wins" is only safe between records
  of the same author, or once the round is bound to its creator.
- **Rebuild cost is an attack surface**: a member can publish thousands of valid-looking records. Rebuilds must be
  linear in the number of records, cached, and must not allocate per step (the go board went from 3.9 s to 58 ms on
  macOS by reusing its arrays).
- **Names are untrusted text**: never interpreted as markup (message boxes included), never fed to `.arg()` twice;
  a package's name, icon and description lose their control and bidirectional characters, so they cannot disguise
  the author or the fingerprint shown next to them.
- **Clocks are declared**: anything relying on time (deadlines, chronos) is an honest-player convenience, not a
  guarantee.
- **Conflicts without a server** need a rule every device applies the same way: in go, the longest legal chain of
  moves, ties broken by the smallest id; the earliest end wins.

---

## 🖼️ Our own interface, not HTML

Apps draw through a small API of our own: a **scene** (plain JSON data: lines, rects, circles, paths, text, images
from the package's assets) drawn by `AppView` with `QPainter`, and **pages** made of the app's native widgets.
Colours by name come from the app's palette, so dark mode works without the package knowing.

Embedding a browser (QtWebEngine) was the alternative, and was turned down:

- **Weight**: Chromium adds about 130 MB per platform; the JavaScript engine (QtQml) about 5 MB.
- **Attack surface**: a browser must have its network, storage, WebRTC and DNS prefetch switched off, and kept off
  release after release; a bare `QJSEngine` has no I/O at all to switch off. P2P Chat is a privacy tool that runs
  over Tor.
- **Platforms**: QtWebEngine is MSVC-only on Windows and an extra module on every CI job; QtQml has the same API in
  Qt 5.15 and Qt 6.
- **Tests**: scenes and pages are data, compared in unit tests instead of screenshots.

The price is freedom: an app can only draw what the scene offers. The scene grows with the apps that need it. HTML
remains possible later behind the same contract, if an app ever needs it.

---

## 🔐 The sandbox

A package is third-party code, inside an app that holds identity keys and can share a shell.

- **No capabilities by construction**: a bare `QJSEngine`, with no network, file, timer or `XMLHttpRequest`. The host
  installs only `ctx` (players, names, the conversation's seed, `ctx.hash`, the language…) and reads back plain data.
  None of the app's objects is exposed.
- **Determinism**: `Math.random` and `Date` are removed, the sort is stable, `ctx.hash` is computed by the host;
  integers are recommended for the rules, floats are fine for drawing. Every device must reach the same state from
  the same records.
- **Limits**: each call is interrupted past a time budget (a watchdog), scenes and states are capped in size, and a
  package that fails shows a message instead of its window. Everything the app does in the engine runs under the
  watchdog, loading included: the members of `app` are copied once into a frozen object with no prototype, and the
  context and the arguments are built without going through a setter a package could have put on a prototype.
  Native calls the watchdog cannot stop are bounded: `ctx.isWord` takes 64 characters at most. Memory is watched
  too: Qt has no heap limit for a `QJSEngine`, so the watchdog reads the memory of the whole process every 10 ms
  during a call, and stops the package for good once it has grown by more than 256 MB during its calls (what it
  keeps from one call to the next counts). One allocation in a single step would come before the watchdog sees it:
  `repeat`, `padStart`, `padEnd`, `ArrayBuffer` and the typed arrays refuse more than 16 MB (wrappers with the same
  prototype: `instanceof`, `from`, `map`… unchanged). Other single-step allocations remain possible (`join` on a
  sparse array…): only a separate process would bound them all. `SharedArrayBuffer` and `Atomics` are removed (no
  use without threads, and outside the bound).
- **Native recursions**: the engine checks its (C++) stack only when it enters a JavaScript function. A chain of
  native calls runs past it and crashes the whole application: a deeply nested array turned into text (`join` calls
  `toString`, which calls `join`…), a `Proxy` in a `Proxy`, `Reflect.apply` or `bind` in a chain, a native getter that
  reads itself (`Object.prototype.toString` as a `Symbol.toStringTag` getter), a regular expression with deeply
  nested groups (parsed with the source, even in code never run). So: `Proxy`, `Reflect`, `eval` and `Function` (and
  the constructors of generators and async functions: code made at run time would escape the source check) are
  removed; `join`, the `toString` of arrays and objects, and `bind` go through a JavaScript function, hence through
  the check; a line of the source, and a regular expression made from a text, have at most 500 opening parentheses
  (`Script::MaxGroups`); `JSON.stringify` (the game's own, and the one that turns a call's result into JSON) first
  copies the value in JavaScript, under the watchdog, at most 256 levels deep (`toJSON` and the replacer called once
  each, as the native one does): the native one, quadratic in the depth and never interrupted, only writes that
  plain copy; the thread of the daily games has an 8 MB stack everywhere (512 KB by default on macOS, 1 MB on
  Windows), the main thread too (linked with an 8 MB stack on Windows: Qt 5 bounds JavaScript calls by their
  number, not by the room left on the stack), and the garbage collector of Qt 6.4 a 32 MB mark stack (it stopped the application on a long chain of
  closures). Wrapping every native function would close the rest, but costs too much (four times slower calls, and
  Qt 6.11 allocates `arguments` at each one).
- **Breaker** (`Apps::Breaker`), for what remains (`o.toString = String.prototype.charCodeAt; String(o)`, a `length`
  getter set to `push`, `apply` in a chain…): during each call of a signed package, its fingerprint is written in a
  witness file (`<data>/apps/running`, a few bytes, no fsync: a crash of the process does not undo what the system
  already has). A witness left full at start names the culprit: disabled (`<data>/apps/disabled`) and announced,
  until it is installed again. Built-in apps are not watched: a crash coming from elsewhere during their computation
  would disable them for nothing.
- **Records** of one author for one game: at most 5000 over the sync window (`Apps::MaxRecentPerAuthor`), others'
  beyond that refused (each one makes the game replay everything). Announcements of a signed package start with its
  icon and name, on one line: they cannot pass for a line of P2P Chat.
- **Publishing** only through the host, during a player action (see above).

---

## 📦 Packages

- **Content**: `manifest.json`, `app.js` and optional `assets/<name>` (images, word lists, levels; no subfolder),
  64 files and 2 MB at most. Kinds: `daily` (one game a day, the same for everyone), `free` (played whenever you
  want), `match` (between members).
  The name and the description can be given per language (`{"en": …, "fr": …}`), shown in the interface's
  language.
- **File**: a `.p2papp` is plain JSON, with no dependency to read it:
  `{"format": 1, "files": {"<path>": "<base64>"}, "author": "<base64 Ed25519 key>", "signature": "<base64>"}`.
- **Identity**: the **fingerprint**, SHA-256 of the content alone (files sorted by path, each path and each content
  preceded by its length, `Crypto::pack`), so neither the order nor the formatting of the JSON changes it.
- **One version per round**: every record of an installed app starts with the first 16 digits of its fingerprint and
  `:`, added by the host when it publishes and removed before the package sees the record. Records of another
  version (or of another package with the same id) are set aside, never mixed in, and counted for the player
  (`ctx.otherVersions`). A signed field would have changed the envelope, hence the protocol. Built-in apps cite
  nothing.
- **Signature**: by the author's *person* key (shared by their linked devices, so an author stays the same from one
  device to another), over the context `p2pchat-app-v1` and the fingerprint; checked before anything else is read.
- **Tools**: `p2pchat --pack-app <folder> <file.p2papp>` signs a package with the profile's identity;
  `p2pchat --check-app <file.p2papp>` checks one and describes it.
- **Installed apps** (`Apps::Library`): one `.p2papp` per app in `<data>/apps`, for every conversation, checked
  again at each start (a file damaged, modified or renamed on disk is ignored). One version per id: a new one
  replaces the previous. The ids of built-in apps, and `apps`, are reserved.
- **Distribution**, inside the conversation, like any file (the multi-source, piece-checked transfer):
  - *Sharing*: 🧩 → *Installed apps…* → *Share in the conversation* attaches the `.p2papp`. Opening a received one
    shows the install dialog: name, author (warned if they are not a member of the conversation), fingerprint, size,
    description, the installed version it replaces.
  - *Asking* (`AppSharing`): a member who sees others use an app they do not have gets a bar above the input.
    *Request the app* publishes a request; a member who has that version answers by themselves after a random delay
    of 1 to 8 s (the first one answers, the others see the offer): they attach the `.p2papp` and publish an offer
    citing its file id (SHA-256 of the file, the same for everybody). The file downloads, then *Install…* opens the
    usual dialog. These are records of the platform itself, under the reserved id `apps`
    (`"k"`: `request` or `offer`). ✕ stops suggesting that version.
  - An offer is only its author's claim. Its file is downloaded only if its announced size can be a package's, and
    used only once it has arrived and proved to be a signed package of that app and that version; a false offer
    silences nobody (a member who has the app answers unless an offer already cites their own file). A member only
    answers for an app they have already used in that conversation, so a request does not reveal what a device has
    installed.
  - A member can re-sign someone else's package (same content, their own signature) and pass for its author; their
    later updates would then raise no author-change warning. The install dialog warns when an offered file with
    exactly the same content, signed by someone else, has arrived in the conversation (`AppSharing::otherAuthors`).
- **Versions**: `api` in the manifest is the version of the package contract, separate from `Protocol::Version`; the
  app refuses packages that need a newer one.

---

## ⚠️ Known limits

- **No real time** over Tor. This is the positioning, not a bug.
- **No hidden information held by a client**: fog of war or dealt cards without a server need "mental poker". A
  commit-reveal helper (publish a hash, reveal later) would cover simultaneous orders, bids and sealed scores; it can
  be added to the table when an app needs it.
- **Deadlines vs offline machines**: a switched-off computer must not lose unfairly; prefer long deadlines and claims
  (as in go) to automatic losses.
- **30-day history window**: records older than 30 days are not synchronized, so a device that missed the start of a
  long go match cannot catch up on it.
- **Clock trust**: timestamps are declared by clients; chronos and deadlines trust honest players.
- **Rerolls**: a `free` game only exists once it is published, so a player can drop a game that starts badly and
  draw another. Accepted, like the declared chrono.
- **One crash per hostile package**: some native recursions are only caught by the breaker, after the crash (see
  the sandbox). Only a separate process would contain them all, and Android does not allow one.
- **Cocoban's levels** are the original Sokoban levels (Thinking Rabbit): their rights are not ours, **to be checked
  before the app is distributed**. Levels of our own could replace them as another package.

---

## 💡 Ideas

- **Weekly Raid** (co-op and individual ranking): the group fights a shared boss, each member gets 3 actions a day,
  combos need coordination. Shared randomness, no hidden information.
- **Conquest** (team against team, Diplomacy-like): orders submitted with commit-reveal, resolved simultaneously.
  Needs teams and commit-reveal in the table.
- **Minesweeper without forced guesses**: a grid redrawn until a small logic solver can finish it, so that rankings
  do not reward luck.
- **Beyond games**: shared lists, group planning, votes are also deterministic rebuilds over signed records (the
  guide's example is a poll).
- Discouraged: a **territory canvas** (pixel-war style), since cooldowns cannot be enforced without a trusted clock.
