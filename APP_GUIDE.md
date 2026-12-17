# 📦 Writing an app for P2P Chat

An app is a small JavaScript program that members of a conversation share and run together, with no server: a game,
a poll, a shared list. Everything it knows comes from **records** signed by the members and synchronized by the
conversation; every device runs the same code on the same records and reaches the same result.

This guide is for authors. The design and its reasons are in [APP_PLATFORM.md](APP_PLATFORM.md). The seven built-in
apps are the reference examples, in `src/apps/packages/`:

| App | Kind | Read it for |
|---|---|---|
| 💣 Minesweeper (`mines`) | `free` | the smallest complete app: a scene, the keyboard, a result checked by replaying it |
| 📦 Cocoban (`cocoban`) | `free` | images from `assets/` (a sprite sheet), levels in a text file, a game in progress kept, a walk animated with `tick` |
| ⚫ Go (`go`) | `match` | between members: challenges, forms, deadlines, tournaments, conflicts between devices |
| 🔤 Lettro (`lettro`) | `daily` | the daily game: a word list, the dictionary (`ctx.isWord`), the keyboard |
| 🌀 Haze (`haze`) | `daily` | a heavy computation (`day`), the mouse dragged across a grid, buttons |
| 🧱 Casa (`casa`) | `daily` | a selection and buttons that act on it (turn, resize), a piece dragged across a grid, a hint |
| 🎻 Quatuor (`quatuor`) | `daily` | a large text file of its own (`assets/`), a day drawn with a uniqueness check, a game in progress kept |
| 🏹 Filo (`filo`) | `daily` | a large scene to zoom, an animation with `tick` (the arrow sliding out), a result that can be lost (`solved: false`), a hint, a save and the end returned together |

## A package

A folder with:

- `manifest.json`: what the app is;
- `app.js`: its code, which declares `const app = { … }`;
- `assets/` (optional): files the code reads (`ctx.asset(name)`, text) or draws (`image`, PNG). No subfolder.

64 files and 2 MB at most, in all.

```json
{ "id": "poll", "name": { "en": "Poll", "fr": "Sondage" }, "version": 1, "api": 1, "icon": "📊", "kind": "match",
  "description": { "en": "Ask the conversation a question", "fr": "Poser une question à la conversation" } }
```

| Field | |
|---|---|
| `id` | `a-z`, `0-9` and `-`, 32 characters at most. It names the app's records: never change it. The ids of the built-in apps are reserved |
| `name`, `description`, `icon` | shown in the 🧩 menu and the install dialog (60, 300 and 8 characters at most, on one line: line breaks become spaces, control and bidirectional formatting characters are removed). `name` and `description` are a text, or a text per language: `{"en": "Poll", "fr": "Sondage"}` |
| `version` | an integer from 1; a new version replaces the installed one |
| `api` | the contract version, `1` today; an app asking for a newer one is refused |
| `kind` | `free` (played whenever you want, alone), `match` (between members), `daily` (one puzzle a day, the same for everybody) |
| `dictionary` | optional, a language (`"fr"`): the dictionary of `ctx.isWord` |

A text per language is shown in the interface's language, otherwise in English, otherwise in the first language
code in alphabetical order; language codes are two or three lowercase letters. Texts drawn by the code are translated
by the code (`ctx.lang`, below).

## The sandbox

`app.js` runs in a bare JavaScript engine: no network, no files, no timers, nothing of the application except the
`ctx` it is given. It cannot publish anything by itself: a record is published only when a member acts in its
window. `eval`, `Function` (and `new Function`, the constructors of generators and async functions), `Proxy` and
`Reflect` do not exist: code is only what `app.js` says, and a line of it has at most 500 opening parentheses (a
longer one is refused at install). A regular expression built from a text (`new RegExp(text)`, `match`, `search`,
`matchAll`) has at most 500 too. `bind` gives a plain function (not usable with `new`).

Every member must compute the same thing from the same records, on Linux, macOS and Windows, with Qt 5 or Qt 6. So
the engine removes what would differ:

- no `Date` and no `Math.random`: time comes from the records (`ts`), chance from a hash (`ctx.hash`);
- `Math` keeps only what is exact everywhere: `abs`, `ceil`, `clz32`, `floor`, `fround`, `imul`, `max`, `min`,
  `round`, `sign`, `sqrt`, `trunc` and `PI` (no `sin`, `exp`, `pow`…);
- no `localeCompare` or `toLocale…`; `sort` is a stable merge sort, the same everywhere.

Also keep in mind:

- **Records arrive in a different order on each device.** Sort them (by `ts`, then `id`) or make the result
  independent of their order. Never trust a record: check its kind, its round, its author and its content.
- **Numbers**: parse what a record says strictly (`/^[0-9]{1,9}$/`, then `Number`); `parseInt("12abc")` is 12.
- **Bounded**: each call is stopped after 1 second (`rebuild`: 10 seconds, `day`: 20 seconds), and its result must
  stay under 1 MB. Loading too: the top level of `app.js` gets 1 second. Memory: an app whose calls make the
  application grow by more than 256 MB (counting what it keeps between calls) is stopped for good, and `repeat`,
  `padStart`, `padEnd`, `ArrayBuffer` and typed arrays refuse more than 16 MB at once (`SharedArrayBuffer` and
  `Atomics` do not exist). A member's records for one app beyond 5000 over 30 days are refused by the others. The members of `app` are read once, after
  loading: a getter there runs then, not at each call. An app during whose call P2P Chat crashes is disabled at the
  next start, until it is installed again. An app that fails shows its error in its window: under the page for what runs outside it (`rebuild`,
  `announce`, `menu`, `action`, until the same function succeeds again), instead of the game for a `daily` app whose
  `day` fails. It never blocks the conversation.
- **Plain text**: every text, in pages or scenes, is shown as is, never as HTML.

`ctx` is frozen. It always has:

| | |
|---|---|
| `ctx.hash(text)` | SHA-256 of the text, in hexadecimal: the source of every random draw |
| `ctx.asset(name)` | the text of `assets/<name>` |
| `ctx.isWord(word)` | is the word in the dictionary of the manifest (accents ignored)? For input only, never for the rules: another device may have no dictionary |
| `ctx.date(ms)` | a date and time in the application's language, for display only |
| `ctx.lang` | `"fr"` or `"en"`, the application's language |

## Records

What an app publishes is a record: `round` (which game, which poll…, 32 characters at most), `kind` (what
happened, 32 at most) and `payload` (anything, as text, about 4,000 characters at most). The application adds who
published it, when, and a signature. An app receives them as **events**:

```js
{ id, round, kind, payload, author, player, ts }
```

- `author` is the device that published it, `player` the person (their linked devices share it). Count players,
  not devices.
- `ts` is the time the author's device declared: a hint, not a proof.
- Records are kept and synchronized for 30 days.
- **Rounds**: `ctx.round` is a fresh round id bound to the device that will publish it. Check it in `rebuild`, so
  that nobody can publish a round in someone else's name:

  ```js
  function createdBy(round, author, ctx) {
      return typeof round === "string" && round.length === 24 && round.slice(0, 8)
          + ctx.hash("p2pchat-go-round\u0000" + author + "\u0000" + round.slice(0, 8)).slice(0, 16) === round;
  }
  ```

  (The context `p2pchat-go-round` was born with Go; round ids already published depend on it.)
- **Versions**: everybody must run the same rules. A received app cites its fingerprint in each of its records;
  records of another version are set aside and counted (`ctx.otherVersions`), never mixed in. Built-in apps cite
  nothing.

## `free` and `match` apps

The window is a **page** that the app describes and the application draws with its own widgets: a column on the
left, then blocks of text, scenes, buttons, tables and lists. One function rebuilds the **state** from the events;
the others work on it. `ctx` adds:

| | |
|---|---|
| `ctx.me` | our player |
| `ctx.names` | player → name shown (« vous », “you”, for us) |
| `ctx.now` | the time on this device: for display and deadlines, never in `rebuild` |
| `ctx.members` | in the window: the other members, `[{player, name}]` |
| `ctx.round` | in the window: a fresh round id (see above) |
| `ctx.progress` | in the window: what `save` kept on this device (a game in progress) |
| `ctx.otherVersions` | rounds played with another version of this app |
| `ctx.monthName` | in the window: the current month in the application's language (a default name, “December tournament”); `Date` does not exist in the sandbox |

The functions of `const app`:

| Function | Returns |
|---|---|
| `rebuild(events, ctx)` | the state: everything the records mean. Called once per new record |
| `action(state, request, ctx)` | `{round, kind, payload}`, the record to publish for this request, or `null` to refuse it |
| `announce(state, event, ctx)` | the conversation's lines for a new event: `[{key, text, ts}]`, each `key` shown once; for a signed package, shown after its icon and name, on one line |
| `menu(state, ctx)` | optional: the 🧩 menu's entry (« Go : 2 parties vous attendent »), or `null` for name and description |
| `start(state, ctx)` | the view: what this window shows (the round chosen…), never published |
| `page(state, view, ctx)` | the page (below) |
| `input(state, view, event, ctx)` | `{view, hint, form, act, save}`, all optional |

`page` returns:

```js
{ sidebar: { items: [{ id, title, subtitle, group }], selected, buttons: [{ id, label }] },
  main: [block, …],
  tick: 1000 }   // optional: a {tick} event this often (50 ms at least: a chrono, an animation; once a minute otherwise)
```

with blocks:

- `{ text, style: "title" | "normal" | "hint" | "error", align: "center" }`
- `{ scene }`: a drawing (see "Scenes");
- `{ buttons: [{ id, label, enabled, primary, confirm }] }` (`confirm`: a question asked first);
- `{ table: { columns, rows, stretch } }`;
- `{ list: { items: [{ id, title, subtitle }] } }`.

`input` receives:

| Event | |
|---|---|
| `{select: id}` | an item of the left column |
| `{click: id}` | a button, an item of a list, an element of the scene |
| `{drag: id}`, `{flag: id}` | the mouse dragged over an element, a right click on it |
| `{key, text}` | a key (`"Enter"`, `"Backspace"`, `"ArrowLeft"`…) and the text typed |
| `{form: id, values}` | a form submitted |
| `{result: {ok, round, request}}` | what became of `act` |
| `{tick}`, `{changed}` | time passing; a new state (and when the window opens) |

and answers with:

- `view`: the new view;
- `hint`: a short line under the page;
- `form`: a dialog, `{id, title, submit, fields: [{id, type: "text" | "choice", label, options: [{value, label}],
  value, maxLength}]}`, whose answer comes back as `{form, values}`;
- `act`: a request, given to `action`; its record is published, then `input` gets `{result}`;
- `save`: text kept on this device for the next time (`ctx.progress`), `null` to clear it.

`act` and `form` are followed only for the player: after a gesture (`select`, `click`, `drag`, `flag`, `key`, a
form submitted), once per gesture, either one or the other. A `{tick}` in the minute after a gesture may use it if
the gesture did not (Cocoban publishes when the walk started by a click arrives); a `{changed}` or a `{result}`
never does. Anything else is ignored: an app cannot publish by itself, nor loop on its own results.

A request goes through `action` before anything is published, and every member checks the record again in
`rebuild`: `action` is a courtesy to the player, `rebuild` is the rule.

### A complete example: a poll

A member asks a question; every member answers; their latest answer counts.

<!-- example: poll/manifest.json -->
```json
{ "id": "poll", "name": { "en": "Poll", "fr": "Sondage" }, "version": 1, "api": 1, "icon": "📊", "kind": "match",
  "description": { "en": "Ask the conversation a question", "fr": "Poser une question à la conversation" } }
```

<!-- example: poll/app.js -->
```js
// Records: "poll" (a fresh round, payload {"question", "options"} in JSON), "vote" (the poll's round, payload
// the answer's number)
const MaxOptions = 6;

function createdBy(round, author, ctx) {
    return typeof round === "string" && round.length === 24 && round.slice(0, 8)
        + ctx.hash("p2pchat-go-round\u0000" + author + "\u0000" + round.slice(0, 8)).slice(0, 16) === round;
}

// Arrival order differs between devices: this one does not
function byTime(a, b) {
    return a.ts - b.ts || (a.id < b.id ? -1 : a.id > b.id ? 1 : 0);
}

function parsePoll(payload) {
    let p;
    try {
        p = JSON.parse(payload);
    } catch (e) {
        return null;
    }
    if (!p || typeof p.question !== "string" || p.question.length > 200 || !Array.isArray(p.options)
        || p.options.length < 2 || p.options.length > MaxOptions
        || !p.options.every(function (o) { return typeof o === "string" && o.length <= 60; }))
        return null;
    return { question: p.question, options: p.options };
}

function find(state, id) {
    return state.polls.find(function (p) { return p.id === id; });
}

const app = {
    rebuild(events, ctx) {
        const sorted = events.slice().sort(byTime), polls = {}, order = [];
        for (const e of sorted) { // the polls first: a vote may claim an earlier time than its poll
            const p = e.kind === "poll" && !polls[e.round] && createdBy(e.round, e.author, ctx) && parsePoll(e.payload);
            if (p) {
                polls[e.round] = { id: e.round, question: p.question, options: p.options, by: e.player, ts: e.ts,
                                   votes: {} };
                order.push(e.round);
            }
        }
        for (const e of sorted) {
            const poll = polls[e.round];
            if (e.kind === "vote" && poll && /^[0-9]$/.test(e.payload) && Number(e.payload) < poll.options.length)
                poll.votes[e.player] = Number(e.payload); // sorted: the latest one stays
        }
        return { polls: order.map(function (id) { return polls[id]; }) };
    },

    action(state, request, ctx) {
        if (request.type === "create") {
            const poll = { question: String(request.question || "").trim(),
                           options: (request.options || []).map(function (o) { return String(o || "").trim(); })
                                                            .filter(function (o) { return o !== ""; }) };
            return poll.question && parsePoll(JSON.stringify(poll))
                ? { round: request.round, kind: "poll", payload: JSON.stringify(poll) } : null;
        }
        const poll = request.type === "vote" && find(state, request.poll);
        return poll && request.choice >= 0 && request.choice < poll.options.length
            ? { round: poll.id, kind: "vote", payload: String(request.choice) } : null;
    },

    announce(state, event, ctx) {
        const poll = event.kind === "poll" && find(state, event.round);
        return poll ? [{ key: poll.id, text: "📊 " + ctx.names[poll.by] + " : " + poll.question, ts: poll.ts }] : [];
    },

    menu(state, ctx) {
        const open = state.polls.filter(function (p) { return !(ctx.me in p.votes); }).length;
        return open > 0 ? "📊 Poll: " + open + " unanswered" : null;
    },

    start(state, ctx) {
        return { selected: "" };
    },

    page(state, view, ctx) {
        const items = state.polls.map(function (p) {
            return { id: p.id, title: p.question, subtitle: ctx.names[p.by] || "" };
        }).reverse();
        const poll = find(state, view.selected), main = [];
        if (poll) {
            const counts = poll.options.map(function () { return 0; });
            for (const player in poll.votes)
                counts[poll.votes[player]]++;
            main.push({ text: poll.question, style: "title" });
            main.push({ table: { columns: ["Answer", "Votes"],
                                 rows: poll.options.map(function (o, i) { return [o, counts[i]]; }) } });
            main.push({ buttons: poll.options.map(function (o, i) {
                return { id: "vote:" + i, label: o, primary: poll.votes[ctx.me] === i };
            }) });
        } else {
            main.push({ text: items.length ? "Pick a poll." : "No poll yet.", style: "hint" });
        }
        return { sidebar: { items: items, selected: view.selected, buttons: [{ id: "new", label: "New poll…" }] },
                 main: main };
    },

    input(state, view, event, ctx) {
        if (event.select)
            return { view: { selected: event.select } };
        if (event.click === "new")
            return { form: { id: "new", title: "New poll", submit: "Ask", fields: [
                { id: "question", type: "text", label: "Question", maxLength: 200 },
                { id: "a", type: "text", label: "Answer 1", maxLength: 60 },
                { id: "b", type: "text", label: "Answer 2", maxLength: 60 },
                { id: "c", type: "text", label: "Answer 3 (optional)", maxLength: 60 }] } };
        if (event.form === "new")
            return { act: { type: "create", round: ctx.round, question: event.values.question,
                            options: [event.values.a, event.values.b, event.values.c] } };
        if (typeof event.click === "string" && event.click.startsWith("vote:"))
            return { act: { type: "vote", poll: view.selected, choice: Number(event.click.slice(5)) } };
        if (event.result && event.result.ok && event.result.request.type === "create")
            return { view: { selected: event.result.round } };
        return {};
    },
};
```

This example is run by the tests (`tst_conversation`, `guideExampleRuns`): it stays true to the contract.

## `daily` apps

One puzzle a day (UTC), the same for every member of a conversation; each member publishes their result, the others
check it, rank it and count the collective streak (the days when at least half of the players succeeded). The
application does the window, the chrono, the results and the streak; the app gives the puzzle, its rules and its
drawing. `ctx.seed` is the conversation's id: the puzzle of a day depends on it and on the day.

| Function | Returns |
|---|---|
| `day(day, ctx)` | the day's data (the word, the grid…), from `day` (`"2026-12-03"`) and `ctx.seed`; computed away from the interface, 20 seconds at most |
| `check(data, payload, ctx)` | `{solved, rank, ms}` if a published result is valid, `null` otherwise. Smaller `rank` first (attempts…), then `ms` |
| `start(data, saved, ctx)` | the view of a game not played yet (`saved`: what `save` kept) |
| `played(data, payload, ctx)` | the view of a game already played (our result) |
| `render(data, view, ctx)` | the scene (see "Scenes"); with `tick: ms` in it (50 at least), `input` gets `{tick}` that often, as long as the scenes ask for it: an animation, even once the game is over |
| `input(data, view, event, ctx)` | `{view, hint, save, done}`; `done`: the game is over, the result is published (the chrono stops: an animation may go on) |
| `result(data, view, ms, ctx)` | the result to publish (the payload): what `check` will verify. Checked before it leaves: if `result` fails, or `check` rejects it, nothing is published and the game stays in progress (as last `save`d) |

Optional:

| Function | Returns |
|---|---|
| `rules(ctx)` | the text above the game |
| `buttons(data, view, ctx)` | `[{id, label, enabled}]` beside the chrono, 4 at most; a click is `{action: id}` |
| `score({solved, rank, ms, time}, ctx)` | the short score shown in the results (`time`: the chrono, written) |
| `ended(data, view, ctx)` | the line shown once the game is over (the word of the day…) |
| `announce({solved, rank, ms, time, me, name}, ctx)` | the conversation's line for a valid result |

Input events are `{click: id}`, `{drag: id}`, `{key, text}`, `{action: id}` and `{tick}`. Publish what lets others check the
result (Lettro publishes the attempts, Haze the path) and show the others only the score until you have played: the
window does that.

## Scenes

A scene is plain data, drawn scaled to the window without distortion:

```js
{ size: [width, height], background: color, items: [element, …] }
```

| Element | Fields |
|---|---|
| rectangle | `rect: [x, y, w, h]`, `radius`, `fill`, `stroke`, `width`, `text`, `textColor`, `textSize`, `bold` |
| circle | `circle: [cx, cy, r]`, `fill`, `stroke`, `width`, `gradient: [center, edge]` (lit from the top left) |
| line | `line: [x1, y1, x2, y2]`, `stroke`, `width`, `round` |
| path | `path: [[x, y], …]`, `stroke`, `width`, `round` |
| text | `text`, `at: [x, y]` (its center), `size`, `color`, `bold` |
| image | `image: name` (a PNG of `assets/`, 1024 pixels a side and 512 KB at most), `rect`, `source: [x, y, w, h]` (a part of the image, in its pixels: a sprite sheet) |

All of them take `opacity` (0 to 1), `dash` and `hoverOnly` (drawn only under the pointer: a move you could play). A
rectangle, circle or image with an `id` answers clicks, drags and right clicks; the last one drawn wins. Colors are
`#rrggbb`, `#aarrggbb` or a name of the application's palette: `ink`, `accent`, `danger`, `correct`, `present`,
`absent`, `key`, `empty`, `typed`, `wood`, `white`, `black`. 5,000 elements at most. In dark mode, `ink`, `accent`,
`key`, `empty` and `typed` turn light on dark (light ink, dark keys and empty cells), so draw what sits on the window's
background with them; `#rrggbb` colours never change, which suits a board with its own light background. A text
or a line without a colour is in `ink`.

On a touch screen (the Android app), two fingers zoom and pan the scene, and a long press is a right click. With a
mouse, Ctrl + wheel (or a touchpad pinch) zooms around the pointer and the wheel pans the zoomed scene (Shift:
sideways); dragging stays the game's. With
`swipe: true` in the scene, a finger sliding across it (instead of dragging over elements) sends an arrow key in its
direction: `{ key: "ArrowLeft" }`… (Cocoban: one step, or a push).

## Packing and sharing

```
p2pchat --pack-app path/to/poll poll.p2papp   # signed with your identity (start P2P Chat once first)
p2pchat --check-app poll.p2papp               # checks the signature, prints name, fingerprint, author
```

A `.p2papp` is signed by its author's person key (the same on their linked devices) over its **fingerprint**, the
SHA-256 of its files. To share it: 🧩 → *Installed apps…* → *Install from a file…*, then *Share in the
conversation*; members who open it see what it is, who signed it (named if they are a member of the conversation)
and its fingerprint, and install it for all their conversations. Members who see others use it without having it
can also ask for it from the bar above the input: a member who has that version answers by themselves, attaching it.

To try a version while writing it, pack it again with a higher `version` and install it: it replaces the previous
one. Everybody who plays together needs the same version (the same fingerprint): rounds played with another one are
not shown (`free` and `match` apps get their number in `ctx.otherVersions`; `daily` apps just ignore them). Changing the rules means a new version: never change what a published record means.

## Checklist

- `rebuild` and `check` depend only on the events (and `ctx.hash`): no `ctx.now`, no arrival order.
- When a round may get several records of the same kind (two linked devices, a player who publishes twice), pick
  one the same way everywhere (earliest `ts`, then smallest `id`), and announce only that one.
- A costly check (replaying a whole game) can be kept across `rebuild` calls in a `Map` outside `app`, keyed by the
  record (id and content): the engine stays loaded, and each `rebuild` then only checks the new records.
- Every record is checked: kind, round, author (`createdBy`), player, content, bounds.
- Payloads stay small (about 4,000 characters) and say enough for others to check the result.
- The window stays usable with no network: `act` may fail (`{result: {ok: false}}`).
- `act` and `form` answer a gesture of the player, one per gesture (see `input` above).
- Texts in both languages if the members do not all speak the same one (`ctx.lang`).
- A new version for every change of the rules; the `id` never changes.
- Inside a method of `const app`, no variable named like the method (`page() { const page = … }`): Qt 5 refuses to
  load the whole app (« Identifier page has already been declared »).
