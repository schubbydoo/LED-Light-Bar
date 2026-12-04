# 10. The light bar gets an ID like the servo boards — proposal, 2026-12-02

**The user's request (2026-12-02):** treat the light bar the same way as the servo board. It gets an ID like the
servo board's, starting with `lb` instead of `ss`, and appears on the SFX Box's Hardware page the same way the `ss`
boards do.

The SFX Box design already planned for this: "The light bar is a peer like any other, so it can join the same scheme
later" (`sfx-box-standalone-board-design.md` §2a). This document is that later. It follows the Yeti's rules
(§2a, §8b, `docs/09-bridge-peers-review.md`) and changes only what has to differ for the bar.

**Status, 2026-12-02:** §2 (the bar) and §3 (bridge v3) are built and tested on the PC, not flashed. The servo-board
session checked §1–§2 against its board's rules and agreed with `dev=bar`. The SFX Box session agreed to §2–§4 and §6;
it builds nothing until the user says go.

## 1. The ID and the alias

| | Servo board (today) | Light bar (proposed) |
|---|---|---|
| ID | `ss` + last 3 MAC bytes: `ss5fb428` | `lb` + last 3 MAC bytes: **`lbb2a828`** (F0:9E:9E:B2:A8:28) |
| Full form, if two share a short ID | `ss44b1765fb428` | `lbf09e9eb2a828` |
| Type (`dev=`) | `jaw` | `bar` |
| Alias | ≤ 32 bytes, percent-encoded, saved on the board, `alias <text>` | the same |

The prefix says what kind of board it is; `dev=` says which command set it speaks. They always agree (`ss` ↔ `jaw`,
`lb` ↔ `bar`). The bridge doesn't rely on that, but the box can warn if they don't.

## 2. The bar's firmware

The same rules and the same code as the Yeti's `ident.h`, with the prefix as a parameter. The copy here notes where it
came from, because the two must stay in step.

- **`caps`** (new for the bar): `caps dev=bar v=1 leds=<n> id=lbb2a828 alias=<alias>`. `id` and `alias` are last, as
  on the Yeti, so an empty alias is harmless.
- **`st`** is unchanged, and the bar then sends a second line, `st id=lbb2a828 alias=<alias>`, the same as the Yeti
  does. The bar's `st` line is already long, so the alias can't go on it.
- **`alias <text>`**, saved to NVS straight away (it isn't a tuning parameter, so it doesn't wait for `save`).
- **The pairing and the alias live in their own NVS namespace, `barid`**, apart from the parameters' `bar`. So
  `forget` (which clears `bar`) never unpairs the bar or drops its alias. Tested: forget, restart, still paired with
  the alias kept.
- **Pairing:** `pair <id>`, `unpair`, and an unpaired bar broadcasts `hello dev=bar id=lbb2a828 alias=... v=2`, at boot
  and every 30 s, the same as the Yeti. The same rules apply: a paired bar takes lines only from its bridge; an unpaired
  one takes only `pair`; an `unpair` is saved and survives a restart; it stops listening once the reply has gone or
  after 1 s.
- **Today's bar starts out paired** with today's bridge (F0:9E:9E:B2:3D:38), but only this bar and only if nothing was
  ever saved. That's the same exception the Yeti has. Any other bar starts unpaired and says hello.
- **Received lines with a control character are now refused whole**, as on the Yeti (`lineOk`). The bridge already
  refuses such lines from the box, and track chunks are base64, so nothing the box sends today is affected.
- **Replies go through the Yeti's send queue** (one in flight, 25 ms apart), because `st` is now two lines.
- **USB lines up to 240 bytes** (was 80); a longer one is refused whole, not cut short.
- Everything else (tracks, cue, fire, settings, `save`/`forget`) is unchanged.

**How it's built:** `firmware/bar/ident.h` is a copy of the servo board's, differing only in `ID_PREFIX` and
`FIRST_BOARD`. The radio code moved from `bar.ino` into `firmware/bar/link.h`, ported from the Yeti's `jaw.ino`, so
`bar/test/run.sh` runs it on a PC (25 groups, ported from the Yeti's tests, with ASan and UBSan). Deliberate bugs: 19
of 21 caught. The two missed are second checks that can only matter with two threads, as on the Yeti.

**After this flash the bar works exactly as today**: it's still `bar` on the bridge, and today's bridge and box don't
send it anything new. It can be flashed and checked on its own.

## 3. The bridge (v3)

| | v2 (today) | v3 (proposed) |
|---|---|---|
| Entry 0's name | always `bar`; the saved name is ignored | saved, and can be renamed to the bar's own ID |
| `.peer add lbb2a828 F0:9E:9E:B2:A8:28` | `-> peer err reserved` | renames entry 0 (`-> peer ok add lbb2a828 ...`) |
| `.peer add bar F0:9E:9E:B2:A8:28` | `reserved` | undoes the rename. `bar` is allowed only for the bar's MAC, as `jaw` is for the Yeti's |
| `.peer drop` of entry 0 | refused | still refused: entry 0 is the bar compiled into the bridge |
| A line with no `@` | goes to entry 0 | still goes to entry 0 (whatever it's called), so today's box keeps working. Once the box uses `@lbb2a828` everywhere it will never send one |
| Send reports for entry 0 | `-> ok`, no tag | `-> ok` while it's called `bar`, exactly as today. Once renamed, `-> ok @lbb2a828` like any board, even for a line with no `@` |
| `.peer list` | entry 0 first | **unchanged, and now documented: entry 0, the bridge's own bar, is always the first `-> peer` line.** No extra token, so today's box parses it as before |
| `hello` checked | `dev=jaw id=ss…` | `dev=jaw id=ss…` or `dev=bar id=lb…`, with the same checks (ID must match the sender's MAC) |
| A second light bar | can't be added (no hello) | added like any board, in entries 1–15 |
| `.ver` | `v=2` | `v=3` |

Entry 0 may be renamed to any allowed ID, as the Yeti's entry may; choosing `lbb2a828` is the box's job. `bar` is
allowed only for the bar's MAC and `jaw` only for the Yeti's, so either rename can always be undone.

The saved list keeps its format (version 1), so a rollback to v2 still reads it: v2 ignores entry 0's saved name and
calls it `bar` again. The box would then see `bar` instead of `lbb2a828` and must treat that as a mismatch, not
quietly rename it back.

**Tests:** `bridge/test/run.sh`, both suites passing, also under ASan and UBSan. New: the rename and undo of entry 0,
its saved name (kept only for the compiled-in MAC, otherwise `bar`), `lb` hellos, and a scenario that renames the bar,
restarts, checks the list, `@lbb2a828`, untagged lines, `lbb2a828>` replies, `.stats`, refusals, then undoes it and
gets the exact v2 bytes and `-> ok` back. Deliberate bugs: 13 of 13 caught.

## 4. The SFX Box (its session owns this)

- One record per board, the bar included: link state, track, alias. The bar gets a Hardware card like an `ss` board's,
  filled from `caps`, with its alias editable.
- Everything sent to the bar uses `@<id>`, and its replies are matched by `<id>> ` at the start of a line.
- **Every page shows a board by its alias** (user, 2026-12-02), never by its ID. The alias is the one display name, and
  the box refuses a duplicate alias (case-insensitive). The box's own per-kind "prop name" setting goes away.
- A migration renames `bar` to `lbb2a828` in the box's config (show steps, targets), the same way `jaw:` became
  `ss5fb428:`. It runs with the bridge rename, as an MCP act, and the undo puts both back.
- The rules from docs/09 §9 apply: records keep the current bridge ID; reread the list when a reply is missing; the
  rename survives a power cut; never during a show.

## 5. Order

1. Build the bar's ID, alias, `caps` and pairing; test on the PC. **Flash the bar** (user approves). Check it with
   today's bridge and box: show, tracks, cue, `st`, and the new `caps`/`st id=` lines. It's still `bar`.
2. Build bridge v3; test on the PC. **Flash the bridge** (arranged with the SFX Box session, user approves). Check that
   `@bar` and untagged lines still work and the list survives a restart.
3. The SFX Box builds its side, deployed with the bar still called `bar`.
4. **The rename**, at a time the user picks, with checks like the Yeti's (docs/09 §11), then undo and redo.

Each step leaves everything working. If one fails, roll back that step only: the bar's last image is 584f2f4, the
bridge's v2 is f6068f1.

## 6. Open questions

1. **`dev=bar`, or something more general** like `dev=pixel`, in case a second kind of light board comes along? I
   propose `bar`: it's the command set, and that's what the box already calls it.
2. **The bar's alias to start with — answered by the user: "Light bar".** "Tiki mouth, Tiki, whatever the prop is or
   what I want to use to identify it is an alias. Same goes for the servo boards." So the default alias names the
   kind of device, and the user renames it per prop or season. The firmware keeps the Yeti's rule (no alias until one
   is set). The box shows "Light bar" for an empty one and sets it with `alias` when it adds the board or renames it.
3. **Should the box ever send untagged lines after step 3?** I propose no. The bridge keeps routing them for rollback
   only.

## 7. Flashed, 2026-12-02

Both flashes were approved by the user and arranged with the SFX Box session, with no show running. Records are in
`~/yeti-baseline/bar-5…6-*.txt` and `bridge-4…5-*.txt`.

**The bar (9ea6059, app only).** Over its USB port, every parameter matched the reading taken before the
flash, as did the saved length (144) and the stored track (clip 54387, 990 frames). New: `board: id=lbb2a828 alias=`,
`bridge: F0:9E:9E:B2:3D:38 (compiled in)`, `caps dev=bar v=1 leds=144 id=lbb2a828 alias=`, and `pair` over USB gave
`pair err radio-only`. Through the app (SFX Box session, 16:56–16:57):
- The Light bar tab's status loaded.
- A Live greeting pushed clip 7660 (`loaded`), cued it (`lead -40ms`) and released it, then pushed clip 54387.
- Hardware Check: "Bridge list matches". `.stats`: bar ok 32, failed 0; ss5fb428 ok 51, failed 0; nothing lost.

**The bridge (v3, 9ea6059, app only), with `sfx-box` stopped at 16:58.** Before: `v=2`, the list was bar then
ss5fb428, and the bar's new `bar> st id=lbb2a828 alias=` line came through v2. After:
- `.ver` → `-> bridge v=3 peers=2/16 line=240`.
- `.peer list`: bar (first) then ss5fb428, n=2. It survived the flash and a second restart, with `peer list: saved`.
- An untagged `st` and `@bar st` each gave `-> ok` (untagged, as before), `bar> st amb=...` and `bar> st id=lbb2a828 alias=`.
- `@ss5fb428 caps` → `-> ok @ss5fb428`, then `ss5fb428> caps ... alias=Yeti1`.
- `.stats`: ok 3, failed 0, nothing lost or late.

**Through the app with v3** (`sfx-box` restarted 16:59, checks driven by the user 17:13–17:14, no warnings or errors
in the journal):
- At startup the box opened the bridge and ran its Check, with 0 failed.
- Three Tiki greetings: each push `loaded` (clips 58968, 37706, 54387; ready in 1.7 s), cued at lead -40 ms and
  released.
- A Yeti1 greeting: the push to ss5fb428 loaded clip 325 (788 frames, 2.6 s), cued and released, and the next line
  (22550) was preloaded.
- Hardware Check: "Bridge list matches". `.stats`: sent ok 207, failed 0; bar ok 56, failed 0; ss5fb428 ok 151,
  failed 0; nothing lost, too long, late or stray; no radio restarts; peer list: saved.

**Passed.** **Next:** the box's side (§4), when the
user says go, then the rename at a time the user picks. Rollback: the bar 584f2f4, the bridge f6068f1 (v2).

## 8. The SFX Box's side, deployed 2026-12-02

Reported by the SFX Box session (SFX Box `e2b78eb`, approved by the user). At the startup Check (17:36), the box made
the bar's record from entry 0: kind bar, ID `lbb2a828`, bridge name `bar`. The bar's `caps` had an empty alias, so
the box sent `@bar alias Light bar`, which the bar saved. Every line to the bar now goes as `@<its bridge name> ...`;
none go untagged. The box reads the alias from `caps` and from the `st id=` line.

The rename is the box's MCP act `rename_board(to, board="bar")`, under the docs/09 §9 rules. The check is that every
other bridge entry is unchanged. A rollback that shows `bar` again counts as a mismatch. The box's smoke tests cover
the rename, the undo, the rollback mismatch and `@lbb2a828` tagging, against a fake bridge modelled on v3.

**Not renamed yet. Next:** the rename, at a time the user picks, with no show running. Check it as in docs/09 §11:
- `.ver` and `.peer list`, including after a restart (`lbb2a828` must still be the first line).
- `@bar st` refused.
- `-> ok @lbb2a828` and `lbb2a828> ...` replies.
- A push and cue.
- `.stats`.
- Then undo it and rename it again.

## 9. The bar's rename, 2026-12-02

The user approved the rename and stopping `sfx-box`. The SFX Box session ran it with `boards.rename_board(board="bar")`
from a script on the box, with `sfx-box` stopped. The full output is in `~/bar-rename-check.txt` on the box.

The order: rename, checks, bridge restart; undo, checks, restart; rename again, checks, restart.

| Check | Renamed to `lbb2a828` (both times) | After the undo (`bar`) |
|---|---|---|
| `.ver` | `v=3 peers=2/16 line=240` | — |
| `.peer list` | `-> peer lbb2a828 F0:9E:9E:B2:A8:28` **first**, then ss5fb428, n=2. Unchanged after each restart | `bar` first |
| The old name | `@bar st` → `-> unknown prop @bar — known: lbb2a828 ss5fb428` | `@lbb2a828 st` → unknown prop (known: bar ss5fb428) |
| The current name | `@lbb2a828 st` → `-> ok @lbb2a828`, `lbb2a828> st amb=fire … trk=990 clip=54387 idle`, `lbb2a828> st id=lbb2a828 alias=Light%20bar` | `@bar st` → untagged `-> ok`, then `bar> st …` and `bar> st id=lbb2a828 alias=Light%20bar` |
| `.stats` | sent ok 4, failed 0; `lbb2a828 ok 4 failed 0`; nothing lost | `bar ok 4 failed 0` |

Every check after a restart said "matches". `sfx-box` was restarted at 18:26, and its startup Check showed `lbb2a828 ok
1 failed 0 | ss5fb428 ok 1 failed 0`. The box's config: the bar's record has bridge_id=lbb2a828 and alias "Light bar",
with nothing pending.

**Passed. The bar is `lbb2a828` on the bridge.**

**Through the app, 2026-12-04:** the user ran a Live greeting after the rename, and it worked as expected (the user's
report). The box journal (sfx-box 005088b) shows two greetings, each pushed, cued and released, with **0 failed
sends to `@lbb2a828`** since 16:30:

| Time | What |
|---|---|
| 17:46:06.620 | Press 1: the bar held clip 0, so the box pushed clip 2550 ("Hey there good lookin"), look fire/solid |
| 17:46:08.239 | Loaded: 90 frames, 3 words in 1 phrase, ready after 1.6 s |
| 17:46:09.342 | Cued at 0.000 s (lead −40 ms) |
| 17:46:13.034 | Pushed the next line from the pool: clip 54387 (990 frames, 55 words in 6 phrases), then released |
| 17:46:23.150 | Press 2, a different line: the bar held 54387, so the box pushed clip 37706 |
| 17:46:24.843 | Loaded: 198 frames, 14 words in 2 phrases, ready after 1.7 s |
| 17:46:25.590 | Cued at 0.000 s (lead −40 ms) |
| 17:46:31.578 | Reloaded clip 54387 for the next visitor, then released |

In the same period, 299 sends to `@ss5fb428` (the Yeti) failed. They come from the box checking it every 30 s, and
the Yeti looked switched off. That is unrelated to the bar.

**Noticed during it:** `st` showed `leds=72`; it was 144 at the flash. That is on purpose (the user, 2026-12-04):
outdoors the bar ran 144 LEDs; indoors the extra 72-LED strip is unplugged, so the user set the length to 72. When the
extra strip goes back on, set `set leds 144` + `save` and check it with `ends`.
