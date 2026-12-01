# 🎲 Game platform: design notes

> Exploratory notes (December 2026). Nothing here is implemented yet. The idea: P2P Chat already handles everything
> hard about multiplayer without a server (connectivity, encryption, signatures, offline sync, relaying). Expose that
> as an API so that games, and later other "mini-apps", can be written on top of it without touching the network.

What P2P Chat does today is in the [README](README.md); how the code is organised is in
[DEVELOPMENT.md](DEVELOPMENT.md).

---

## 🎯 Positioning

- **Games between friends, asynchronous, serverless, end-to-end encrypted.** Turn-based, simultaneous turns, daily
  challenges, casual co-op. Not real time: Tor adds seconds of latency, and members are often offline.
- **Hybrid co-op/competition** is the sweet spot: playing with your group (social obligation, shared goals) while
  competing inside it (rankings) or between teams.
- Small groups (full mesh): a few to a few dozen players.

Closest prior art: Pear/Holepunch (generic P2P app runtime, no game layer), Croquet (replicated deterministic
computation, but with relay servers), Discord Activities / Telegram Mini Apps (games inside a messenger, but
centralised). Serverless, encrypted, async-first group games is an unoccupied niche.

---

## 🧱 Core principle: a game is a deterministic reducer over signed events

A game move is a **new kind of signed record**, handled exactly like reactions (`src/messages/reactions.h`) and
edits (`src/messages/edits.h`): signed by its author, bound to its conversation (`Message::bindToGroup`, protocol
18), synchronized with absent members, relayed by others, ignored by older versions.

```
{"t":"game", "id", "a" (author onion), "g" (game instance id), "k" (kind: create/join/move/commit/reveal/…),
 "d" (game-defined payload), "ts" (ms), "s" (signature)}
```

- **Game state = replay of the signed event log**, in a deterministic total order (timestamp, then author, then
  hash). Every client computes the same state: no server needed.
- **Every client enforces the rules**: an invalid move is ignored by everyone. A cheater can modify their own
  client, but cannot forge other players' moves, and their invalid moves have no effect elsewhere.
- **Desync detection**: peers periodically exchange a hash of the current game state. A mismatch reveals a
  determinism bug or a modified client.

### What a game developer writes

Pure logic, no networking:

```ts
export const game = {
  setup(players, seed)            { return initialState },
  validate(state, move, player)   { return true /* or a rejection reason */ },
  apply(state, move, player, rng) { return newState },       // must be deterministic
  phase(state)                    { return { kind: "simultaneous", deadline: "24h", defaultMove: {...} } },
  isOver(state)                   { return winner /* or null */ },
}
```

### What the platform provides

| Primitive | Purpose |
|---|---|
| `move(data)` | public signed move, persisted and synchronized |
| `commit(data)` → auto `reveal` | simultaneous / secret moves: publish a hash first, the content after the deadline |
| `rng` | shared randomness nobody can bias alone, derived from all players' commits |
| `turns`, `deadlines`, `defaultMove` | turn-based or simultaneous phases, with deadlines tolerant of offline players |
| `teams`, `roles` | teams, each with its own private encrypted channel (reuse private conversations) |
| `ephemeral(data)` | non-stored signal, like "is typing…", for light near-real-time feedback |
| `notify`, `mention` | "your turn", "Alice needs you": reuse the existing notification system |
| `snapshot` | signed state snapshots, for games longer than the 30-day history window |

---

## 🔐 Architecture decisions

### 1. Sandbox (critical)

Third-party game code is arbitrary code, in an app that can already run shell commands (shared console) and holds
identity keys. A game must never reach the network, the disk or the keys.

- **Logic in WebAssembly** (wasmtime in deterministic mode, or wasm3): no I/O by construction, identical results
  on every platform. Forbid floats in game logic (integers or fixed-point only) to avoid cross-platform drift.
- **UI in HTML inside an isolated QtWebEngine view**: strict CSP, no network access, a single `postMessage` bridge
  to the API. Web is what game developers already know.

### 2. Distribution

- A game is a **package signed by its author and identified by its hash** (WASM logic + HTML/JS/assets + manifest
  with name, version, author, requested permissions).
- It travels inside the group like a file: the existing multi-source, piece-checked file transfer
  (`src/files/filestore.h`) already does this.
- **All players of a match run the same package hash**, which guarantees identical rules.
- On install: confirmation dialog showing author, hash and permissions. No central store needed.

### 3. Versioning

Version the game API from day one, separately from `Protocol::Version`. Compatibility between app versions is
already a recurring concern (see `Protocol::missingFeatures`); third-party games will make it harder.

---

## ⚠️ Known limits

- **No real time** over Tor. This is the positioning, not a bug.
- **No true hidden information held by a client**: fog of war or dealing cards without a server needs "mental
  poker" protocols, which are complex. Commit-reveal covers many cases (simultaneous orders, bids, sealed scores),
  not all.
- **Deadlines vs offline machines**: a switched-off computer must not lose a turn unfairly; use default moves or
  adaptive deadlines.
- **30-day history window**: games must fit in it, or rely on snapshots.
- **Clock trust**: timestamps are declared by clients, so anything relying on precise timing (cooldowns, races) is
  fragile without a server.

---

## 🎮 Candidate games

1. **Weekly Raid** (co-op + individual ranking). The group fights a shared boss with shared HP; each member gets 3
   actions per day (attack, heal, buff, prepare a combo). Combos require coordination ("if Bob prepares and Alice
   strikes within 12 h, ×3"), which drives chat and mentions. A contribution ranking adds competition. No hidden
   information, only shared randomness: **the recommended first game**.
2. **Conquest** (team vs team, Diplomacy-like). A territory map, 2-3 teams within the group, one turn per day.
   Orders are submitted with commit-reveal and resolved simultaneously. Co-op inside a team, competition between
   teams, alliances and betrayals. Deepest, and the most work.
3. **Daily Challenge** (shared puzzle, individual score, collective streak). The same puzzle for everyone, generated
   from the date and the group secret; scores published with commit-reveal (no spoilers); the group streak continues
   only if at least N members succeed. Smallest possible MVP.
4. ~~**Territory canvas** (pixel-war style)~~: discouraged, cooldowns cannot be enforced without a trusted clock.

---

## 🚀 Roadmap

Do not start with the SDK: an API designed without real use cases ends up wrong.

1. **Build the Weekly Raid directly in the app**, against a clean internal API (signed game events, deterministic
   replay, shared randomness, state hash check). Protocol version 19.
2. **Build a second, very different game** (Conquest, with commit-reveal and teams) on the same internal API, and
   refactor it.
3. **Then extract the SDK**: WASM + WebView sandbox, package format and signing, documentation, a
   `create-p2p-game` template.

Beyond games: polls, shared lists, group planning are also reducers over signed events. The real product may be a
**serverless mini-app platform**, with games as its showcase.
