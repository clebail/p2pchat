# 🛠️ Developing P2P Chat

> Building, translating, testing, and finding your way around the code.

What P2P Chat does and how to use it is covered in the [README](README.md).

---

## Building

Dependencies: Qt 6 (Widgets, Network, Qml for the games' JavaScript engine, and `lrelease` to compile the
translations) and OpenSSL 3 (libcrypto). Qt 5.15 works too (`qtbase5-dev qtdeclarative5-dev qttools5-dev-tools`,
then `qmake` instead of `qmake6`).

On Linux, optional: libsecret, so that secrets are encrypted with a key kept in the Secret Service (GNOME Keyring,
KWallet…). Without it, the application builds, and the configuration stays unencrypted. macOS (Keychain) and
Windows (DPAPI) need nothing extra.

Optional: Hunspell for spell checking (without it, the application builds without a spell checker). qmake finds
it through pkg-config (Linux, Homebrew), or in `HUNSPELL_DIR` (a folder with `include/` and `lib/`, vcpkg's on
Windows).

### Linux

```bash
sudo apt install qt6-base-dev qt6-declarative-dev qt6-l10n-tools libssl-dev libsecret-1-dev libhunspell-dev hunspell-fr hunspell-en-us tor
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

Qt Test (the `testlib` module, part of `qtbase`): one executable per `tests/tst_*/` folder. The sources of
`src/core.pri` and `src/ui.pri` are compiled once, into a static library (`tests/p2plib`), and every test links to it
(`tests/tests.pri`; `P2P_USES = ui` for the UI components, `app` for the main window, compiled in the test). The
application itself does not use that library. One consequence: a test must not build a global variable from a global
of the library (`Mentions::Everyone`…), since the order in which globals of different files are initialized is not
guaranteed; build it on first use instead.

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
- a hostile member (`tst_hostilepeer`: forged or malformed frames sent to real nodes; each test states what must hold
  despite the attack). The members and their local network are shared with `tst_groupnode` (`tests/groupharness.h`);
- a hostile app package (`tst_hostileapp`: native recursions of the JavaScript engine that would crash the whole
  application, features removed from the sandbox, the source check, the breaker). `P2P_PROBE='<body of a function>'
  tst_hostileapp probe` runs any code in the sandbox and prints its time, memory and result;
- linked devices (`tst_person`, `tst_devicelink`);
- synchronized folders (`tst_folderindex`: paths refused, version vectors, ignore rules, the index, its sealed file
  and hostile entries; `tst_folderscanner`: a real folder scanned, only changes read, nothing deleted when the folder
  is unmounted, the scan cancelled or a subfolder unreadable, ignored files, case twins, unsafe names, links not
  followed; `tst_foldersync`, on a fake network between three devices: an offer accepted, the index then only its
  changes, kept across restarts, taken again whole after a recreated index, in batches; hash lists over several frames
  and blocks fetched; requests refused (wrong hash, outside the file, climbing path, file changed since, folder
  replaced by a link, a device the folder is not shared with), devices introduced, receive only, forged answers and
  hostile index entries rejected, folders kept sealed; then what is applied on disk: the plan (newer, older, conflicts
  won or lost, same content, deletions), conflict copy names, kept versions and their 30-day cleanup, parent folders
  never created through a link, files fetched with their date and nothing fetched again after a restart, changes and
  deletions both ways with the old version kept, a conflict keeping both versions without spreading further, a
  modification winning over a deletion, a local change not yet scanned never overwritten, unchanged blocks reused,
  send only and receive only, ignored files and an unmounted folder left alone, a file where the other has a folder,
  a folder replaced by a link, a refused block retried later; in the background with watching: a change seen without
  being asked for, a new subfolder watched, a folder removed or the engine destroyed during a scan); `tst_groupnode` (`foldersSyncBetweenMyDevices`): two
  linked devices over real connections, both ways, another member of the group left out; `tst_folderdialog`: the window
  on a real engine (adding, offers accepted or declined, state while scanning, conflict copies, details, pause,
  settings, stop synchronizing);
- password vaults (`tst_passwords`: master password, entries, nothing stored in clear, devices sharing the
  personal vault, locked or not, keys created on two devices at once, the most recent change winning, deletions,
  forged records refused, a forgotten master password, imports in one batch, the generator, CSV exports read, a
  conversation's shared vault, never the personal one, the key changed when a member leaves or a device is
  unlinked, entries moved between vaults; end to end between members in `tst_groupnode`) and their window
  (`tst_passworddialog`: master password, entries added, searched, shown, edited, deleted, copied then cleared from
  the clipboard, locking when idle, a shared vault created and an entry moved into it); the browser extension's
  side (`tst_browserbridge`: pairing, logins found by site, a password for its site only, a site saved, messages
  framed like the browser's, the declaration and the unpacked extension; with `P2PCHAT_HOST` set to the built
  `p2pchat`, the real go-between end to end);
- shared console negotiation (`tst_terminalsharing`, without opening a terminal) and the console end to end
  (`tst_terminalsession`, Linux only: a real shell in a pseudo-terminal, a fake terminal, control given or not;
  the Windows side, ConPTY and the console window, is only built by the CI);
- starting tor (`tst_torservice`: torrc, progress, onion service created through the control port with a new,
  kept or older key, errors, with a fake tor that the test answers as its control port);
- the single instance, the message list model, what a conversation shows (`tst_conversation`: name, preview,
  notifications, status line; off-screen rendering) and the main window (`tst_mainwindow`: unavailable actions
  greyed out, submenus, search, column collapsed when the window is narrow);
- the games' building blocks (`tst_apps`: signed game records, package ids and version tags, what `check` may return,
  the daily ranking and streak);
- the games: the JavaScript engine and the built-in packages (`tst_script`: sandbox, stable sort, watchdog; Haze and
  Lettro pinned to what their former C++ rules gave: word list, words and grids of hundreds of days, verdicts on
  hundreds of published results; the go pinned likewise on 300 logs written by its former C++ generator
  (`tests/tst_script/go-logs.bin`: moves legal or not, branches, counting, timeouts, tournaments, forged records),
  with two long games for speed; the minesweeper, Cocoban, Casa, Quatuor and Filo, which have no C++ rules: pinned grids,
  levels and boards (Casa's tiling recomputed in C++, Quatuor's single solution counted again in C++ from its groups,
  Filo's grids cleared again in C++), results replayed, forged ones refused, their windows), and both played through their window between two members
  (`tst_conversation`);
- the language, spell checking and avatars.

### Fuzzing

Everything that reads data from elsewhere (another member, a pasted code, a chosen file, the browser) must survive any
bytes. The targets are in `tests/fuzz/fuzztargets.cpp`: an authenticated hostile member sending distorted messages to a
real conversation (`membre`), frames and handshake (`trames`), invitation codes (`codes`), `.p2papp` archives
(`paquet`), CSV imports, text, images, history files, browser messages, and a hostile device of a synchronized folder
(`dossiers`: hello, index batches, requests and forged answers, and what the victim then applies to its folder:
nothing may be written outside it). `tst_fuzz` replays the examples and a fixed
set of variants with the other tests. To search for new cases (Linux, clang with libFuzzer):

```bash
mkdir build-fuzz && cd build-fuzz && qmake -spec linux-clang ../tests/fuzz/fuzz.pro && make -j
export ASAN_OPTIONS=detect_leaks=0
P2P_FUZZ=membre P2P_FUZZ_STATE=$PWD/state P2P_FUZZ_EXAMPLES=1 \
    ./fuzz corpus-membre -print_funcs=0 -max_len=60000 -timeout=10 -max_total_time=600
```

A failing input is written to `crash-*`; `./fuzz crash-…` replays it (same variables). With `membre`, the messages before it
matter too: replay `state/suite-<pid>` instead, which keeps everything the attacked member received since its last reset. Fix the code, and add the input to
the examples of its target. On Linux, badly signed or encrypted data is accepted by these two programs only (linker
`--wrap`, cf. `fuzz.pri`): a hostile member can sign anything.

### Game packages

A game (an app, in general) is a folder with `manifest.json`, `app.js` and optional `assets/`: how to write one is
in [APP_GUIDE.md](APP_GUIDE.md), with the built-in games in `src/apps/packages/` as examples. Its example app is run by
`tst_conversation` (`guideExampleRuns`): keep both in step. To turn a folder into a signed file that others can
install:

```
p2pchat --pack-app path/to/my-game my-game.p2papp     # signed with your identity (start P2P Chat once first)
p2pchat --check-app my-game.p2papp                    # checks the signature, prints name, fingerprint, author
```

### Continuous integration

`.github/workflows/ci.yml` (GitHub Actions): on every push and pull request, builds the application and the tests
on Linux (gcc, Qt 5 and Qt 6, with a second pass under sanitizers), macOS (clang, Qt 6 and OpenSSL from Homebrew) and Windows
(MSVC, Qt 5.15.2, OpenSSL from vcpkg), then runs `make check`. It also builds the Android APK (Qt 6.11.3 for
arm64, NDK 28; Tor and its dependencies from `android/build-deps.sh`, cached until the script changes), the only build
of the Android-specific code (JNI, Java, manifest); no tests run there. The APK is kept as an artifact of the run for
14 days, signed with the CI's debug key: uninstall the app before installing it on a phone that has another build.

---

## ⚙️ Internals worth knowing

- **Protocol**: version 21. Messages, edits, reactions, avatars, conversation names, governance records,
  device certificates and revocations are all signed records, relayed and synchronized like messages. Every
  received record is first checked for shape (`Protocol::Message::wellFormed`: id ≤ 64 characters, date at most
  one day ahead, ≤ 240 KB) so that no member can make sync frames exceed the 256 KB limit; nicknames lose their
  control characters (`Protocol::cleanNick`). Since version 18, records carry `sg`, a second signature binding
  their id to the group id (`Protocol::Message::bindToGroup`); a record without it is only accepted if dated before
  its author was first seen at version 18 (`GroupStore::boundSince`). Since version 21, a member's announced departure
  is bound to its group in the same way and expires after a day (`Governance::createLeave`). A record's id is `~`
  followed by the SHA-256 of its content, attachments included (`Protocol::Message::assignContentId`): nobody can
  reuse it for another record, nor strip an image while relaying. Older versions see an ordinary id; their random ones
  are still accepted. What one member can make the others keep over 30 days is bounded (`GroupNode::Limits`); members whose key is
  not confirmed, which anyone can make up, share one limit, so each member who calls us is called back once to confirm
  it (`GroupNode::confirmByCallback`). Fields
  we do not know are dropped from received records (`Protocol::Message::knownFields`). Device certificates may carry a vouch `v`
  from another device of the same person (`Person::vouch`); once one of a person's devices is unlinked, new
  devices of that person need one (`GroupNode::vouchedHere`).
- **File transfer**: a file is requested from up to 4 members at once, with two pieces in flight each to hide
  Tor's latency, rarest pieces first. The last pieces are also requested from idle sources, and a slow source is
  asked less often. Pieces travel in binary frames, without base64, and each one is checked against the author's
  signed announcement.
- **Images** travel inside the message itself (JPEG ≤ 150 KB, or GIF ≤ 150 KB as is). For versions that cannot
  show them, the message carries the text `📷 Image (mettez à jour P2P Chat pour la voir)`.
- **Mentions** (`@pseudo`, `@tous`) are detected in the signed text: they need no protocol change.
- **Text written by others** (nicknames, conversation names, file names, everything a package writes) is plain
  text wherever it is shown: `QLabel`s set to `Qt::PlainText`, message boxes through `PlainBox` (a `QMessageBox`
  guesses the format otherwise, and opens links with a click, outside Tor), HTML only with each piece escaped
  (`toHtmlEscaped`). One `.arg()` with all the values, never chained after an untrusted one (`%2` in a name would
  be replaced next). A package's own texts also lose their control and bidirectional formatting characters when
  it is read (`Package::displayText`): they cannot reverse the author or the fingerprint shown after them, nor
  send escape sequences to a terminal (`--check-app`).
- **Linked devices** sync through a hidden group that only contains the person's devices. Read messages travel
  as identifiers (per conversation, the last 100 read within 14 days) in the state each device sends.

---

## 📂 Source layout

Sources live in `src/`, one folder per feature. `#include`s have no path: every folder is on the include path
(`src/core.pri`, `src/ui.pri`).

**`src/app/`**: application

| File | Role |
|---|---|
| `main.cpp` | Startup: language, single instance, nickname, window; `--check-app` and `--pack-app` before any display (`QCoreApplication`, `Apps::PackageTool`) |
| `mainwindow.*` | Window: conversation column, input field, Tor, notifications |
| `mainwindow_ui.cpp` | Building the window: column, top bar and ⋮ menu, search, home screen, banners, input field |
| `mainwindow_dialogs.cpp` | Window dialogs: invitation, members and governance, safety code, shared console |
| `mainwindow_files.cpp` | Images and attached files: picked, pasted or dropped; opening, saving |
| `mainwindow_apps.cpp` | Apps: installing (from a file or a conversation), sharing, the bar of apps other members use |
| `mainwindow_link.cpp` | Linked devices: link another device, link this device to an account, unlink |
| `mainwindow_sync.cpp` | Sync between our devices: hidden group, what the sync asks of the window |
| `appstyle.*` | Window style sheet and drawn icons, in the colours of the current theme (`MainWindow::applyTheme`) |
| `language.*` | Interface language (setting, system), translations (`translations/`) of P2P Chat and Qt |
| `singleinstance.*` | One instance per user; the next one shows the existing window |
| `localname.*` | Name of a local socket (`LocalName::forDataDir`): under Unix, in the user's runtime directory (`$XDG_RUNTIME_DIR`), never under a guessable name in `/tmp`; on Windows, the client checks that the named pipe's server runs under its own account (`serverIsOurs`) |

**`src/chat/`**: displayed conversation

| File | Role |
|---|---|
| `conversation.*` | A displayable conversation: its group and view, what the window shows of it (name, preview, status, unread, notifications), its daily games (data computed off the UI thread, chrono and pending result kept, results announced); its packaged games on the generic host (`PackageApp`: the minesweeper, Cocoban, the go, installed games); one `Apps::Table` per game; the 🧩 menu as a list (`apps`: built-in daily games, built-in apps, installed ones, each with the text its package writes or a ✔ once played); the clock of games (`now`, `setClock`: the UTC day of daily games, their chronos, `ctx.now`), replaced in tests so that none crosses midnight by chance and some go through several days |
| `chatview.*`, `hoverbar.h` | Message list: scrolling, separator, ↓ button, hover bar, GIFs, full-size images |
| `dailydialog.*` | Dialog shared by daily games: chrono, results, group streak, publishing (or waiting for the network) |
| `scriptdailydialog.*` | The dialog of every daily game, with nothing of its own: the package of the conversation's rules (built-in or installed) draws (`AppView`), answers the inputs (`input`), writes its rules, its buttons beside the chrono (`buttons`, Haze's Restart), its score (`score`, Lettro's `4/6 · 1:42`) and what is shown at the end (`ended`, Lettro's word), a `{tick}` while its scene asks for one (`tick`: Filo's arrows sliding); the Hunspell dictionary its manifest asks for (`"dictionary": "fr"`, `ctx.isWord`, accents ignored); the view and the unfinished game are kept, the result is published |
| `packagedialog.*` | The dialog of a multiplayer packaged game: the package describes a page (a sidebar of items with groups and buttons; a main panel of text, scene, buttons, table and list blocks), the app renders it with its own widgets and sends back the events (selection, clicks, keys, forms shown as modal dialogs, a minute tick or a faster one asked by the page, the result of an action, text kept on this device); only the scene is redrawn when nothing else changed; actions go through a `PackageHost` (`PackageApp`, or a fake in tests); a remark of the host under the page (`PackageHost::notice`); `ctx.monthName` added to the host's context |
| `appsession.*` | What both app dialogs share (`AppSession`): the loaded package, its context and calls, their errors shown in the dialog (“The app cannot start”, “The app is not responding”), the scene's inputs as events; the buttons a package asks for (`ButtonRow`, rebuilt only when their ids change) |
| `packageapp.*` | A game written entirely as a package, played whenever you want or between members (`"kind": "free"`: the minesweeper, Cocoban; `"match"`: the go): its host in a conversation (`Conversation::packageApp`), state rebuilt once per change of its table, actions checked by the package then published, announcements, `ctx.round` (a new round bound to this device) and the game in progress kept on this device (`ctx.progress`, `save`); one entry each in the 🧩 menu (written by the package if it has `menu`: “Go: 2 games are waiting for you”), opened in a `PackageDialog`; also the installed games (`Conversation::setInstalledApps`, `free` and `match` kinds), whose records cite the first 16 digits of their fingerprint (records of another version set aside and counted: `ctx.otherVersions`, `notice`); the last error of what runs outside the dialog (`rebuild`, `announce`, `menu`, `action`) shown in `notice` until the same function succeeds |
| `appinstall.*` | Installing a received app (`AppInstallDialog`: what it is, its author if they are a member of the conversation (`Conversation::personName`) or a warning, its fingerprint, its size, the version it replaces, the sandbox; plain text only) and the installed apps (`InstalledAppsDialog`: install from a file, share in the conversation, uninstall), from 🧩 → *Installed apps…* |
| `appsharing.*` | Getting an app others use (`AppSharing`): the apps whose records cite a version we do not have (`missing`, the most recent first, without those dismissed), requests and offers as records of the platform (reserved id `apps`), the automatic answer of a member who has that version and already used it in the conversation (random delay, once: the file attached, then the offer citing its id); offers checked (`offeredFile`: announced size, then the arrived file must be that app and version); the state of the bar above the input (`bar`: ask, requested, arriving, ready with the package's name; `MainWindow` only writes the texts); the history read again only when it changed (`GroupNode::gamesRevision()`), each arrived file checked once, `changed` grouped and only for the files of offers |
| `appview.*` | The drawing of a packaged game: a JSON scene (rectangles, circles with an optional radial gradient, lines, polylines, texts at their real pixel size, PNG images from the package's assets or parts of them for sprite sheets, size-capped and decoded once; named colours from the app's palette; opacity, dashes, items drawn only under the pointer) scaled without distortion, clickable items, items crossed with the button held, right clicks, keys; zoom (two fingers, Ctrl + wheel around the pointer, touchpad pinch) and panning (fingers, wheel), never past the scene's edges; plain text only, oversized scenes refused |
| `chatmodel.*` | Conversation content: messages, system and presence lines, quotes, reactions, search |
| `chatdelegate.*` | Drawing the bubbles (quote, image, text, reactions) and their clickable parts |
| `chatstyle.*` | Colours, sizes, fonts and text layout of the bubbles |
| `theme.*` | Light or dark theme, following the system and switched live (`Theme::Notifier::changed`): every colour of the interface (style sheets, bubbles, drawn icons, HTML texts, the games' named colours) comes from `Theme::colors()` |
| `composer.*` | Multi-line input field (Enter / Shift+Enter, height, pasting images) |
| `mentioncompleter.*` | `@nickname` autocompletion in the input field |
| `plainbox.*` | `QMessageBox::information`, `warning`, `question` and `critical` in plain text (`PlainBox`): every message box that is not deliberate HTML |

**`src/group/`**: group

| File | Role |
|---|---|
| `groupnode.*` | The group, without UI: mesh, reconnection, presence, sync, messages, reactions, history |
| `groupnode_files.cpp` | `GroupNode`, attached files: announcements, pieces, sources, resuming |
| `groupnode_governance.cpp` | `GroupNode`, governance (administrators, exclusions, secret; the chain sent with its authors' keys, a founder or administrator who left is no longer in the member list), conversation name and avatar, direct invitations, member avatars |
| `groupnode_p.h` | Shared by the `GroupNode` files |
| `groupstore.*` | Persistent state: nickname, avatars, identity and keyring (shared), secret and members (per conversation) |
| `governance.*` | Group governance: administrators, exclusions, current secret (signed records) |
| `invitation.*` | Encoding / decoding the invitation code |
| `person.*` | Linked devices: device certificate, signed by the person and by the device; revocation |
| `devicelink.*` | Linking a device: one-time code, handing over the person, profile and conversations |
| `devicesync.*` | Sync between linked devices: profile, conversations joined and left, read messages, notification settings, drafts |
| `history.*` | Local history, inventories (messages, app records) and sync batches |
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
| `crypto.*` | X25519, Ed25519, HKDF, ChaCha20-Poly1305 (OpenSSL); sealing data at rest; scrypt (master password); sealing for the holder of a kept X25519 key (`X25519::sealTo`) |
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
| `filestore.*` | Attached files: splitting into pieces, hashes, storage (sealed piece by piece when the vault is open; older plain files sealed in the background), resuming, 30-day cleanup; private directories (`makePrivateDir`) and the « downloaded from the Internet » mark (`markFromInternet`) |

**`src/foldersync/`**: folders synchronized between devices, in the manner of Syncthing

| File | Role |
|---|---|
| `syncpath.*` | Paths of a synchronized folder: canonical form (NFC, `/`), and refusal of whatever could leave the folder or would not be valid on every system (`..`, absolute, control or bidirectional characters, names forbidden by Windows, `.p2pchat-*` reserved); case-folded key |
| `versionvector.*` | Version vectors (one counter per device, at least the clock in seconds): newer, older or concurrent (a conflict) |
| `ignorerules.*` | Files left aside: `.p2pchat-ignore` at the folder's root (like `.gitignore`), then defaults (`.DS_Store`, `Thumbs.db`, Office and LibreOffice lock files…) |
| `folderindex.*` | A folder's index as one device sees it: per file its size, date, block hashes (160 KB blocks) and version; deletions kept; a sequence number per change (`since`); saved sealed with the at-rest key, bound to the folder |
| `folderconfig.*` | A synchronized folder as this device keeps it: id (the same everywhere), name, local root, type (send and receive, send only, receive only), devices it is shared with |
| `syncengine.*` | What devices exchange (protocol 22, `self-fs-…`): offers in the hello, each device's own index by batches after the sequence the other knows (an epoch per index: a recreated index is taken again whole), block hash lists and blocks on request in binary frames, each checked (list against its hash, block against its hash); answers only to devices the folder is shared with and that announced it, reads only inside the folder, never through a link; devices introduced by another device of the folder when the transport allows it; folders and indexes saved sealed |
| `syncengine_pull.cpp` | Applying the other devices' changes: a pass after a scan (a local change is never overwritten unseen; nothing in an unmounted or send-only folder), then the plan in order: versions adopted, deletions (file kept aside), files fetched block by block (blocks the old version has are read from disk; up to 8 requests in flight, spread over the sources), written in `.p2pchat-tmp` then put in place if our file did not change meanwhile, the loser of a conflict kept as a conflict copy; failures reported (`pullState`) and retried after a minute, at once when a device connects |
| `syncengine_scan.cpp` | Scans: in a thread pool in the application (`setBackgroundScans`), on a copy of the index, never during an applying pass (nothing stale gets recorded); a folder removed or the engine destroyed during a scan cancels it (the engine waits for it). Watching (`setWatching`, not on Windows, where a watched folder could not be deleted or renamed): every scanned folder, up to 2000 per synchronized folder, a change scanned 2 s later; periodic scans every 10 minutes for a fully watched folder, every minute otherwise |
| `folderpull.*` | The plan, from our index and the other devices': global version per path, conflict rule (a modification beats a deletion, then the latest date, then the larger hash: the same on every device), applied version merged with ours so the conflict does not come back |
| `folderfiles.*` | What is done on disk: parent folders created, never through a link, a file or a case twin; `.p2pchat-versions` (replaced or deleted files, `name~date.ext`, removed after 30 days); conflict copies (`name.sync-conflict-date-device.ext`); empty folders removed after a deletion; `.p2pchat-tmp` cleared at start |
| `folderdialog.*` | The window (⋮ → My devices → Synchronized folders…, `MainWindow::showFolders`): offers accepted (where, which type) or declined, folders with their state and details (not applied, left aside), add, settings (type, more devices), open, scan, pause, stop synchronizing; names from another device shown as plain text |
| `nodetransport.*` | The transport between our linked devices: the hidden group (`GroupNode::selfMessage`, `selfBinary`, `sendBinaryTo`), our devices only, protocol 22 at least |
| `folderscanner.*` | What changed in a folder since its index: only changed files are read again; nothing announced deleted unless the whole folder was walked and still carries its marker (`.p2pchat-folder`: an unmounted disk does not look emptied); links, special files, unsafe names and case twins refused and reported |

**`src/apps/`**: the app platform (cf. `APP_PLATFORM.md`); not to be confused with `src/app/`, the
application itself (start-up, main window)

| File | Role |
|---|---|
| `gamerecord.*` | Game records (`"t":"game"`, protocol 19): signed by their author, bound to the conversation, synchronized and relayed like reactions; the rules belong to each game |
| `appevent.*` | What a game sees of its records (`Apps::Event`: id, round, kind, payload, author, player); round ids bound to the device that creates them (`roundId`, `createdBy`) |
| `apptable.*` | The table of a game in a conversation (`Apps::Table`): its events (rebuilt once per change: new record, history cleared, devices linked), round ids for this device, publishing, local state kept on this device |
| `script.*` | The games' JavaScript engine (`Apps::Script`): a bare `QJSEngine` with no capability, made deterministic (no `Date`, no `Math.random` nor platform-dependent `Math`, no locale functions, a stable merge sort identical in Qt 5 and 6), each call interrupted past its time budget by a watchdog thread, JSON in and out, a frozen `ctx` (`hash`, `asset`, `isWord` for input only) |
| `package.*` | App packages (`manifest.json`, `app.js`, `assets/`, 64 files and 2 MB at most; name and description as a text or a text per language, read in the interface's language: `localized`); built-in ones in the resources (`packages/`, `":/apps/<id>"`); `.p2papp` files (JSON, files in base64): fingerprint of the content (SHA-256, sorted, length-prefixed), signed by the author's person key, checked before reading (`pack`, `fromArchive`); the kinds this version serves (`isKnownKind`); the version an installed package's records cite (`versionTag`, `recordPrefix`, `stripPrefix`, `citedVersion`) |
| `packagetool.*` | `--check-app` and `--pack-app` (`Apps::PackageTool`), testable: what they say in a stream, the exit code returned; nothing left out of a package silently (an asset too big or unreadable, a folder in `assets/`) |
| `library.*` | The games installed on this device (`Apps::Library`): one `.p2papp` per app in `<data>/apps`, named after its identifier, checked again when loaded (damaged, modified or renamed files ignored), one version per game, built-in identifiers and unknown kinds refused; install (atomic write), uninstall, the archive to share again |
| `scriptrules.*` | The rules of a daily game, written as a package (`day`, `check`; `Apps::ScriptRules`, the only rules there are): day data computed in a worker's own engine (`compute`, stopped by an `Apps::Stop`), then installed in the UI thread, with why it failed (`dayError`, shown by the daily dialog); the context shared with its dialog (`context`: seed, language); the daily games' rules in the app; `day` has a longer time budget (Haze's grid); other functions of the package for the conversation (`call`: `announce`, the line of a result) |
| `packages/go/` | Go as a package: rules, record payloads, matches (challenge, accept, decline, moves citing the previous one: the longest legal line wins, ties broken by smallest id; resign, counting with dead stones, time per move and claims) and tournaments (round robin) rebuilt from the events as the former C++ did (pinned by `tst_script` on 300 logs; superko on whole positions); `action` checks and writes what a player asks for, `announce` writes the conversation's lines (French and English, names given by the app), `menu` its 🧩 entry when games are waiting; its dialog (`start`, `page`, `input`): matches and tournaments on the left, the board as a scene (ghost stone on legal points, keyboard cursor, dead stones marked at counting, areas), status and buttons, the tournament standings and games, the challenge and tournament forms |
| `packages/mines/` | Minesweeper, a package only (no C++ version): mines from xoshiro128** seeded with SHA-256(round, level, first cell), results replayed to be checked (`<level>;<ms>;<cells>`), rankings per level, announcements; its dialog: levels to play and rankings on the left, the grid as a scene (flags on right click, chording, keyboard cursor, chrono ticking every second) |
| `packages/casa/` | Casa, the daily tiling, a package only (no C++ version): a 6×6 board drawn from the UTC date and the conversation (SplitMix64, as Haze), a few dead cells sown, then a greedy random tiling with seven shapes (single square, domino, S, L of three squares, T, P of five squares, L of four; each one twice at most), small or large (each square 2×2 cells), cells left over dead; any valid tiling accepted; its interface (a piece picked below the grid, turned, resized, placed centred on the clicked cell, taken back, dragged, moved with the arrows; cells left to cover as a hint), rules and announcements in French and English |
| `packages/quatuor/` | Quatuor, the daily groups, a package only (no C++ version): 146 groups in `assets/groups.txt` (level, name, words that can be shown, words that also fit, an optional rule: hidden letters, palindrome, Roman numerals), one group per level, each level gone through in the conversation's own order (SplitMix64, as Haze), words drawn until the grid has a single solution, with one or two traps when possible; results are the guesses, replayed to be checked, ranked by mistakes then time; its interface (four words picked, submitted, shuffled; found groups as coloured bands; a game in progress kept), rules and announcements in French and English |
| `packages/filo/` | Filo, the daily arrows, a package only (no C++ version): a 20×20 grid drawn from the UTC date and the conversation (SplitMix64, as Haze), built backwards so that it can be cleared (each arrow placed with a free way out among those already there; holes then filled by lengthening tails or slotting small arrows into the order of exit, never against it: 94 % of the cells at least), redrawn until it is full enough, has few free arrows at the start and needs several waves; results are the arrows tapped, misses included, replayed to be checked and ranked by hearts lost then time; its interface (coloured arrows with rounded turns, a miss shown with its blocker and the way between them, hearts, a game in progress kept, the cleared grid celebrated), rules and announcements in French and English |
| `packages/cocoban/` | Cocoban, the box-pushing puzzle, a package only (no C++ version): the levels of sokojs in `assets/levels.txt` (fingerprint pinned), drawn with the sokojs sprites (`assets/sprites.png`), results in LURD notation with runs shortened, replayed to be checked, ranking by pushes then moves then time, announcements; its dialog: levels on the left, the board as a scene (small levels centred), arrows, walking to a clicked cell (breadth-first search), pushing a clicked box, undo, restart, ranking |
| `packages/haze/` | Haze, the daily puzzle, a package only: grid drawn from the UTC date and the conversation (SplitMix64 without `BigInt`), unique solution (solver on typed arrays), path check; its interface (path drawn with the mouse, dragged, or with the arrows; Restart), rules and announcements in French and English |
| `packages/lettro/` | Lettro, the daily word, a package only: frozen list of 804 common words (`assets/words.txt`), the day's word (each conversation goes through the whole list in its own order, 64-bit SplitMix64 emulated without `BigInt`), results checked against it; its interface (`start`, `played`, `render`, `input`, `result`): the grid and the AZERTY keyboard, the French dictionary, rules, score, announcements and the word at the end, in French and English (`ctx.lang`) |
| `dailyboard.*` | Daily games (Haze, Lettro, Casa, Quatuor, Filo, installed ones): the board of published results (best per person, linked devices counting once; its rules: `Apps::ScriptRules`), group streak |

**`src/passwords/`**: password manager

| File | Role |
|---|---|
| `passwordstore.*` | Password vaults (`Passwords::Store`): entries sealed with a random key per vault, so that they travel and are kept unreadable; a kept X25519 key per device, its private half sealed by the device's master password (scrypt); a vault's key handed to each device allowed to read it in an envelope sealed for that device, by any unlocked device holding it (the reference key: highest generation, then oldest; entries sealed with another one re-sealed; a new generation when a device holding it is no longer allowed); device keys, envelopes and entries signed by the device that writes them; synchronized by state, with no date limit (inventories, then what the other lacks; the most recent version of each item wins, deletions kept as empty records); who may read what given by the application (`Passwords::Directory`) |
| `passwordsync.*` | Vaults exchanged by a group (`Passwords::Sync`): all of ours between our linked devices (`self-pw-have` and `self-pw` in their hidden group, cf. `devicesync.h`), a conversation's shared vault between its members (`pw-have` and `pw-batch`, `GroupNode::passwordMessage`); each peer only receives what it may read (`Store::visibleTo`) |
| `passwordtools.*` | The password generator (unbiased, every kind of character), CSV exports of other managers read (RoboForm, Bitwarden, Chrome, Firefox: columns found by their header, quotes, UTF-8 or UTF-16), and the rights on the vaults (`Passwords::DeviceDirectory`): the personal one from the linked devices' certificates, a conversation's one from its members |
| `browserbridge.*` | What P2P Chat answers the browser extension (`Passwords::BrowserBridge`): a local socket for the user only, one JSON object per line; pairing confirmed in P2P Chat for our extension only (`BrowserHost::ExtensionId`), one request at a time (a token, kept as a hash in `passwords/browser`), a client that stops reading cut past 16 MB of answers (on Windows, unread answers still leave the bridge, apparently kept by the named pipe: the test logs measurements and skips), logins of a site (`siteMatches`: same site or a subdomain, `www.` widening nothing, never an https entry for an http page), a password only for its site unless the user picked the entry, a site saved to the personal vault; its use postpones the idle lock |
| `browserhost.*` | The go-between the browser launches (`p2pchat chrome-extension://…/`, native messaging, cf. `main.cpp`): browser messages relayed to the open P2P Chat and back, P2P Chat opened on request; its declaration to Chrome, Chromium, Brave and Edge (`NativeMessagingHosts` files, Windows registry), refreshed at each start once installed; the extension (`resources/browser-extension`, embedded) put in a folder. The extension's id is fixed by the `key` of its `manifest.json` |
| `passworddialog.*` | The password manager window (`Passwords::PasswordDialog`, ⋮ → *Passwords…*, opened by `MainWindow::showPasswords`): master password created, vault unlocked, entries searched, shown, copied (marked secret, cleared after 30 s), added, edited, deleted, imported, moved to another vault; a conversation's shared vault created; locked after 5 minutes without activity, and by the main window 5 minutes after it is closed. The device's onion address is kept (`passwords/device`) so that the vault opens before Tor is ready |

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
| `terminalframe.h` | Frames of that local socket (type, length, content; 1 MB at most), plain C++ for both sides |

**Around it**

| File | Role |
|---|---|
| `src/core.pri` | Non-UI files (protocol, crypto, group, history…), shared by the application and the tests; OpenSSL and Hunspell |
| `src/ui.pri` | Conversation components, shared by the application and the UI tests |
| `resources/` | Icon (`icons/`: `p2pchat.svg` source, `.icns` macOS, `.ico` Windows, `.png`), Linux menu entry (`p2pchat.desktop`), Qt resources, the Chrome extension for passwords (`browser-extension/`: popup, filling, `background.js` talking to P2P Chat; to regenerate `browser-extension.qrc` after adding a file, list them all) |
| `translations/` | English translation (see [Translations](#-translations)) |
| `tests/` | Unit tests (Qt Test); `p2plib/`, the core and UI components compiled once for all of them |

Where the configuration and data live at runtime is described in the
[README](README.md#-where-your-data-lives).
