# 10. The light bar gets an ID like the servo boards — proposal, 2026-12-02

**The user's request (2026-12-02):** treat the light bar the same way as the servo board. It gets an ID like the
servo board's, starting with `lb` instead of `ss`, and appears on the SFX Box's Hardware page the same way the `ss`
boards do.

The SFX Box design already planned for this: "The light bar is a peer like any other, so it can join the same scheme
later" (`sfx-box-standalone-board-design.md` §2a). This document is that later. It follows the Yeti's rules
(§2a, §8b, `docs/09-bridge-peers-review.md`) and changes only what has to differ for the bar.

**Status: proposal.** Nothing is built or flashed. It needs the SFX Box session's agreement on the parts it parses
(§2, §3), and the servo-board session's check that the rules match its board's.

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
- **`alias <text>`**, saved to NVS straight away (it isn't a tuning parameter, so it doesn't wait for `save`, and
  `forget` doesn't clear it).
- **Pairing:** `pair <id>`, `unpair`, and an unpaired bar broadcasts `hello dev=bar id=lbb2a828 alias=... v=2`, at boot
  and every 30 s, the same as the Yeti. The same rules apply: a paired bar takes lines only from its bridge; an unpaired
  one takes only `pair`; an `unpair` is saved and survives a restart; it stops listening once the reply has gone or
  after 1 s.
- **Today's bar starts out paired** with today's bridge (F0:9E:9E:B2:3D:38), but only this bar and only if nothing was
  ever saved. That's the same exception the Yeti has. Any other bar starts unpaired and says hello.
- Everything else (tracks, cue, fire, settings, `save`/`forget`) is unchanged.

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
| `hello` checked | `dev=jaw id=ss…` | `dev=jaw id=ss…` or `dev=bar id=lb…`, with the same checks (ID must match the sender's MAC) |
| A second light bar | can't be added (no hello) | added like any board, in entries 1–15 |
| `.ver` | `v=2` | `v=3` |

The saved list keeps its format (version 1), so a rollback to v2 still reads it: v2 ignores entry 0's saved name and
calls it `bar` again. The box would then see `bar` instead of `lbb2a828` and must treat that as a mismatch, not
quietly rename it back.

## 4. The SFX Box (its session owns this)

- One record per board, the bar included: link state, track, alias. The bar gets a Hardware card like an `ss` board's,
  filled from `caps`, with its alias editable.
- Everything sent to the bar uses `@<id>`, and its replies are matched by `<id>> ` at the start of a line.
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
2. **The bar's alias to start with:** the box's current name for it ("Tiki"?). The box sets it after the rename.
3. **Should the box ever send untagged lines after step 3?** I propose no. The bridge keeps routing them for rollback
   only.
