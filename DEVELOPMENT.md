# 🛠️ Developing P2P Chat

> Building, translating, testing, and finding your way around the code.

What P2P Chat does and how to use it is covered in the [README](README.md).

---

## Building

Dependencies: Qt 6 (Widgets, Network, and `lrelease` to compile the translations) and OpenSSL 3 (libcrypto).
Qt 5.15 works too (`qtbase5-dev qttools5-dev-tools`, then `qmake` instead of `qmake6`).

On Linux, optional: libsecret, so that secrets are encrypted with a key kept in the Secret Service (GNOME Keyring,
KWallet…). Without it, the application builds, and the configuration stays unencrypted. macOS (Keychain) and
Windows (DPAPI) need nothing extra.

Optional: Hunspell for spell checking (without it, the application builds without a spell checker). qmake finds
it through pkg-config (Linux, Homebrew), or in `HUNSPELL_DIR` (a folder with `include/` and `lib/`, vcpkg's on
Windows).

### Linux

```bash
sudo apt install qt6-base-dev qt6-l10n-tools libssl-dev libsecret-1-dev libhunspell-dev hunspell-fr hunspell-en-us tor
mkdir build && cd build && qmake6 ../p2pchat.pro && make -j
./p2pchat
make install   # optional: installs into ~/.local (application menu + notification icon)
```

### macOS

```bash
brew install qt openssl@3 hunspell pkgconf tor     # macOS 11 minimum
mkdir build && cd build && qmake ../p2pchat.pro && make -j
macdeployqt P2PChat.app           # makes the application self-contained
open P2PChat.app
```

The `.pro` file finds OpenSSL in `/opt/homebrew/opt/openssl@3` (Apple Silicon) or `/usr/local/opt/openssl@3`
(Intel). Otherwise, set `OPENSSL_DIR`. The application is not signed: on first launch, right-click → **Open**.

### Windows (MSYS2 / MinGW)

```bash
pacman -S mingw-w64-x86_64-qt6-base mingw-w64-x86_64-qt6-tools mingw-w64-x86_64-openssl mingw-w64-x86_64-hunspell
mkdir build && cd build && qmake6 ../p2pchat.pro && mingw32-make
windeployqt release/p2pchat.exe   # + copy libcrypto-3-x64.dll and the tor\ folder
```

### Dictionaries

Spell checking uses the LibreOffice dictionaries (`<language>.aff` + `<language>.dic`: `fr`/`fr_FR`,
`en_US`/`en_GB`/`en`), looked up in this order:
1. a `dictionaries/` folder next to the executable (on macOS: `P2PChat.app/Contents/Resources/dictionaries/`);
2. P2P Chat's data folder (`…/dictionaries/`);
3. the system's (`/usr/share/hunspell` on Linux; `$(brew --prefix)/share/hunspell` and `~/Library/Spelling` on
   macOS).

For a self-contained build on Windows or macOS, copy the dictionaries into `dictionaries/` (from the
`LibreOffice/dictionaries` repository: `fr_FR/fr.aff`, `fr_FR/fr.dic`, `en/en_US.aff`, `en/en_US.dic`).

---

## 🌍 Translations

Strings are written in French, in the code (`tr()`). The English translation lives in
`translations/p2pchat_en.ts`, compiled by `lrelease` during the build and embedded in the application. After
adding or changing strings:

```bash
lupdate -no-obsolete -locations none p2pchat.pro   # updates translations/p2pchat_en.ts
linguist translations/p2pchat_en.ts                # translate the new strings
```

`tst_language` fails as long as a string is untranslated, or a translation drops a `%1`.

---

## 🧪 Tests

Qt Test (the `testlib` module, part of `qtbase`): one executable per `tests/tst_*/` folder.

```bash
mkdir build-tests && cd build-tests && qmake ../tests/tests.pro && make -j && make check
```

Under AddressSanitizer and UndefinedBehaviorSanitizer (memory access, leaks, undefined behaviour):
`tests/run-sanitizers.sh` (builds in `build-asan/`). `tests/lsan.supp` suppresses a known Qt 5 leak.

They cover:
- cryptography, the vault (`tst_vault`: key created, found again, lost or wrong, with a fake keychain;
  secrets sealed and read back), invitation codes, message signatures, group state (members, keyring), history and its
  synchronization, reconnection rules;
- the handshake between two `PeerConnection`s connected locally (without Tor);
- full scenarios between several members (`tst_groupnode`: mesh, relaying, reactions, catching up after an
  absence, forged message, impostor, files downloaded automatically or on demand, resuming after an outage,
  source with a damaged file…);
- linked devices (`tst_person`, `tst_devicelink`);
- shared console negotiation (`tst_terminalsharing`, without opening a terminal) and the console end to end
  (`tst_terminalsession`, Linux only: a real shell in a pseudo-terminal, a fake terminal, control given or not;
  the Windows side, ConPTY and the console window, is only built by the CI);
- starting tor (`tst_torservice`: torrc, progress, onion service created through the control port with a new,
  kept or older key, errors, with a fake tor that the test answers as its control port);
- the single instance, the message list model, what a conversation shows (`tst_conversation`: name, preview,
  notifications, status line; off-screen rendering) and the main window (`tst_mainwindow`: unavailable actions
  greyed out, submenus, search, column collapsed when the window is narrow);
- the language, spell checking and avatars.

### Continuous integration

`.github/workflows/ci.yml` (GitHub Actions): on every push and pull request, builds the application and the tests
on Linux (gcc, Qt 5 and Qt 6, with a second pass under sanitizers), macOS (clang, Qt 6 and OpenSSL from Homebrew) and Windows
(MSVC, Qt 5.15.2, OpenSSL from vcpkg), then runs `make check`.

---

## ⚙️ Internals worth knowing

- **Protocol**: version 18. Messages, edits, reactions, avatars, conversation names, governance records,
  device certificates and revocations are all signed records, relayed and synchronized like messages. Every
  received record is first checked for shape (`Protocol::Message::wellFormed`: id ≤ 64 characters, date at most
  one day ahead, ≤ 240 KB) so that no member can make sync frames exceed the 256 KB limit; nicknames lose their
  control characters (`Protocol::cleanNick`). Since version 18, records carry `sg`, a second signature binding
  their id to the group id (`Protocol::Message::bindToGroup`); a record without it is only accepted if dated before
  its author was first seen at version 18 (`GroupStore::boundSince`). Device certificates may carry a vouch `v`
  from another device of the same person (`Person::vouch`); once one of a person's devices is unlinked, new
  devices of that person need one (`GroupNode::vouchedHere`).
- **File transfer**: a file is requested from up to 4 members at once, with two pieces in flight each to hide
  Tor's latency, rarest pieces first. The last pieces are also requested from idle sources, and a slow source is
  asked less often. Pieces travel in binary frames, without base64, and each one is checked against the author's
  signed announcement.
- **Images** travel inside the message itself (JPEG ≤ 150 KB, or GIF ≤ 150 KB as is). For versions that cannot
  show them, the message carries the text `📷 Image (mettez à jour P2P Chat pour la voir)`.
- **Mentions** (`@pseudo`, `@tous`) are detected in the signed text: they need no protocol change.
- **Linked devices** sync through a hidden group that only contains the person's devices. Read messages travel
  as identifiers (per conversation, the last 100 read within 14 days) in the state each device sends.

---

## 📂 Source layout

Sources live in `src/`, one folder per feature. `#include`s have no path: every folder is on the include path
(`src/core.pri`, `src/ui.pri`).

**`src/app/`**: application

| File | Role |
|---|---|
| `main.cpp` | Startup: language, single instance, nickname, window |
| `mainwindow.*` | Window: conversation column, input field, Tor, notifications |
| `mainwindow_ui.cpp` | Building the window: column, top bar and ⋮ menu, search, home screen, banners, input field |
| `mainwindow_dialogs.cpp` | Window dialogs: invitation, members and governance, safety code, shared console |
| `mainwindow_files.cpp` | Images and attached files: picked, pasted or dropped; opening, saving |
| `mainwindow_link.cpp` | Linked devices: link another device, link this device to an account, unlink |
| `mainwindow_sync.cpp` | Sync between our devices: hidden group, what the sync asks of the window |
| `appstyle.*` | Window style sheet and drawn icons |
| `language.*` | Interface language (setting, system), translations (`translations/`) of P2P Chat and Qt |
| `singleinstance.*` | One instance per user; the next one shows the existing window |

**`src/chat/`**: displayed conversation

| File | Role |
|---|---|
| `conversation.*` | A displayable conversation: its group and view, what the window shows of it (name, preview, status, unread, notifications), its daily games (data computed off the UI thread, chrono and pending result kept, results announced); `conversation_go.cpp`: its go matches and tournaments (rebuilt once and cached until a game record arrives or devices are linked, actions published, announcements) |
| `chatview.*`, `hoverbar.h` | Message list: scrolling, separator, ↓ button, hover bar, GIFs, full-size images |
| `dailydialog.*` | Dialog shared by daily games: chrono, results, group streak, publishing (or waiting for the network) |
| `hazeview.*`, `hazedialog.*` | Haze: the grid drawn with the mouse or the keyboard, and its dialog |
| `lettroview.*`, `lettrodialog.*` | Lettro: the tries grid and the on-screen AZERTY keyboard, and its dialog (tries checked against the French Hunspell dictionary when installed, accents ignored) |
| `goview.*`, `godialog.*` | Go: the board (coordinates, star points, last move, ghost stone on legal points, keyboard cursor) and the window listing the conversation's matches and tournaments (challenge, accept/decline/withdraw, pass, resign, counting, timeout claims; sign-up, start, standings), following `Conversation::goChanged` |
| `chatmodel.*` | Conversation content: messages, system and presence lines, quotes, reactions, search |
| `chatdelegate.*` | Drawing the bubbles (quote, image, text, reactions) and their clickable parts |
| `chatstyle.*` | Colours, sizes, fonts and text layout of the bubbles |
| `composer.*` | Multi-line input field (Enter / Shift+Enter, height, pasting images) |
| `mentioncompleter.*` | `@nickname` autocompletion in the input field |

**`src/group/`**: group

| File | Role |
|---|---|
| `groupnode.*` | The group, without UI: mesh, reconnection, presence, sync, messages, reactions, history |
| `groupnode_files.cpp` | `GroupNode`, attached files: announcements, pieces, sources, resuming |
| `groupnode_governance.cpp` | `GroupNode`, governance (administrators, exclusions, secret), conversation name and avatar, direct invitations, member avatars |
| `groupnode_p.h` | Shared by the `GroupNode` files |
| `groupstore.*` | Persistent state: nickname, avatars, identity and keyring (shared), secret and members (per conversation) |
| `governance.*` | Group governance: administrators, exclusions, current secret (signed records) |
| `invitation.*` | Encoding / decoding the invitation code |
| `person.*` | Linked devices: device certificate, signed by the person and by the device; revocation |
| `devicelink.*` | Linking a device: one-time code, handing over the person, profile and conversations |
| `devicesync.*` | Sync between linked devices: profile, conversations joined and left, read messages, notification settings, drafts |
| `history.*` | Local history, inventory and sync batches |
| `conversations.*` | Conversation list, their folders, migration from the old layout (single group) |

**`src/network/`**: network

| File | Role |
|---|---|
| `protocol.*` | Common formats (onion address, base64), signed messages |
| `peerconnection.*` | Frames, handshake, encrypted messages, ping |
| `switchboard.*` | Shared local listener: each incoming connection goes to the conversation whose secret it presents |
| `connectionpolicy.*` | Call spacing, crossed calls, relayed presence |
| `torservice.*` | Starting tor, torrc, progress; onion service created through the control port (`ADD_ONION`) with the key kept in the configuration, older `tor/hs` key taken over |

**`src/crypto/`**: cryptography

| File | Role |
|---|---|
| `crypto.*` | X25519, Ed25519, HKDF, ChaCha20-Poly1305 (OpenSSL); sealing data at rest |
| `safetynumber.*` | Safety code between two members |
| `vault.*` | Data at rest: master key, keys derived per use; configuration values sealed and bound to their key name (`sealed:v2:…`, which ones: `GroupStore::isPrivateKey`; older `sealed:v1:` values are rebound once when the vault opens, then refused), onion addresses in key names replaced by `Vault::hideName`, history lines sealed (`~…`, cf. `history.h`); attached files sealed piece by piece (cf. `filestore.h`) |
| `keystore.h`, `keystore_unix.cpp`, `keystore_mac.cpp`, `keystore_win.cpp` | System keychain holding the master key: Secret Service (libsecret), Keychain, DPAPI |

**`src/messages/`**: message content

| File | Role |
|---|---|
| `attachment.*` | Attached images: loading, scaling and compression, safe decoding on receipt |
| `avatar.*` | Avatars: cropped and scaled image, signed record, careful decoding of a received image |
| `edits.*` | Editing and deleting messages: signed records |
| `reactions.*` | Reactions: signed records, state (the most recent wins) |

**`src/text/`**: text

| File | Role |
|---|---|
| `markup.*` | Finding `code` and ``` blocks in the text |
| `links.*` | Detecting links in message text |
| `mentions.*` | Detecting `@nickname` in the text |
| `spellchecker.*` | Spell checker (Hunspell): dictionaries, words to underline, suggestions |

**`src/files/`**: attached files

| File | Role |
|---|---|
| `filestore.*` | Attached files: splitting into pieces, hashes, storage (sealed piece by piece when the vault is open; older plain files sealed in the background), resuming, 30-day cleanup |

**`src/games/`**: games (cf. `GAME_PLATFORM.md`)

| File | Role |
|---|---|
| `gamerecord.*` | Game records (`"t":"game"`, protocol 19): signed by their author, bound to the conversation, synchronized and relayed like reactions; the rules belong to each game |
| `haze.*` | Haze, the daily puzzle: grid drawn from the UTC date and the conversation (own pseudo-random generator, identical on every platform), unique solution, path check |
| `dailyboard.*` | Daily games (Haze…): rules interface (day data computed off the UI thread, result check), board of published results (best per person, linked devices counting once), group streak |
| `hazerules.*` | Haze as a daily game: the day's grid, results checked against it |
| `lettro.*`, `lettrowords.cpp` | Lettro, the daily word: frozen list of 804 common words, the day's word (each conversation goes through the whole list in its own order), letter marks, results checked against the word |
| `go.*` | Go rules, no UI or network yet: captures, suicide refused, positional superko, two passes end the game, area scoring in half points with komi and dead stones, coordinates (`C7`, `pass`); deterministic so every device replays a game to the same board |
| `gomatch.*` | Go matches rebuilt from signed `game` records (`challenge`, `accept`, `decline`, `move`, `resign`): each move cites the previous one, the longest legal line wins (ties: smallest id), so a player cannot rewrite a move the opponent answered; match and tournament ids are bound to the device that created them (`roundId`: nonce + hash of its address), so nobody else can take one over; counting after two passes (`dead` proposals, the opponent's `agree`, or `resume` to play on); `timeout` claims past the time per move chosen in the challenge (a move answered in time, or a claimant who played since, voids it; an unanswered count proposal counts as agreed); the earliest end (resignation, timeout, agreed count) wins; same result for every member whatever the arrival order |
| `gotournament.*` | Go tournaments: `tournament`, `join`/`leave`, `start` (the organizer's frozen player list, 3 to 10, each one having joined), `cancel`; round robin, each pair's game `<tournament>:<i>:<j>` created without a challenge (colours from the indices), standings at one point per win |

**`src/notifications/`**: notifications

| File | Role |
|---|---|
| `notifications.*` | Notification settings (which ones, pause) |
| `notifier.*`, `notifier_mac.mm` | Native notifications (D-Bus on Linux, UserNotifications on macOS) |

**`src/terminal/`**: shared console

| File | Role |
|---|---|
| `terminalsession.*` | Shared console: shell (host), mirror (guest), exchanges with the other member, catching up after an outage |
| `terminalsession_unix.cpp` | Linux, macOS: desktop terminal window, shell in a pseudo-terminal (`forkpty`) |
| `terminalsession_win.cpp` | Windows: shell in a pseudo console (ConPTY), reader and writer threads |
| `terminalsharing.*` | Shared console: offer, answer, cancellation, one session at a time |
| `terminalclient.h`, `terminalclient_unix.cpp` | `p2pchat --terminal` mode run inside the terminal window (raw mode, relay to P2P Chat over a Unix socket) |
| `terminalclient_win.cpp` | The same on Windows: opens its own console window (VT sequences), relay over a named pipe |

**Around it**

| File | Role |
|---|---|
| `src/core.pri` | Non-UI files (protocol, crypto, group, history…), shared by the application and the tests; OpenSSL and Hunspell |
| `src/ui.pri` | Conversation components, shared by the application and the UI tests |
| `resources/` | Icon (`icons/`: `p2pchat.svg` source, `.icns` macOS, `.ico` Windows, `.png`), Linux menu entry (`p2pchat.desktop`), Qt resources |
| `translations/` | English translation (see [Translations](#-translations)) |
| `tests/` | Unit tests (Qt Test) |

Where the configuration and data live at runtime is described in the
[README](README.md#-where-your-data-lives).
