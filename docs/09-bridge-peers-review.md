# Bridge review: standalone board design

Date: 2026-11-30. **Status: the SFX Box and Servo-Sensor-board sessions agree with this review. Their follow-up
points are in §6 and included below. The bar (584f2f4) and the bridge (f6068f1) are flashed; see §8.** The SFX Box design is the current version (§8b and
§8c, at `30e9aa4`). This page has the bridge details. Originally reviewed: the SFX Box repo's
`sfx-box-standalone-board-design.md` at `6f658d0`, with the Servo-Sensor-board repo's
`docs/10-standalone-review.md` at `bfb7022`. "§" numbers are sections of the design.

**Result: the approach works** (runtime peers, dot commands, IDs as names, text forwarded unchanged). **Agree on §1
below before phase 0 is built.** Checked by reading `bridge.ino`, `bridge_logic.h`, `bar.ino`, `jaw.ino`, the box's
`lightbar.py` and `jaw.py`, and the esp32 3.3.11 core. Nothing was tested on hardware. The existing bridge tests pass,
but they cover today's bridge only.

## 1. Agree before building

1. **`hello` broadcasts reach the light bar and the Yeti** (§2a). Neither `onRecv` checks who sent a packet. Each
   treats `hello` as a command and sends the bridge `ack hello ...`. Each also holds only one received line, so a
   `hello` can make it **drop a cue or track chunk** that arrives before its loop has read it.
   - **Fix:** `bar.ino` and `jaw.ino` check the sender's MAC in `onRecv`, **before** taking the one-line buffer. The
     bar accepts only its bridge. A paired board accepts only its own bridge. An unpaired board accepts only a
     `pair` line.
   - **Update the bar and the Yeti before powering any board that broadcasts `hello`.** Phase 0 doesn't include a bar
     update yet, so add it.
2. **`hello` doesn't include the full MAC, which `.peer add <id> <mac>` needs** (§2a). The ID has only its last 3
   bytes, and the first 3 differ between our boards (`F0:9E:9E`, `44:B1:76`). The bridge knows the MAC from the packet
   and should print it (format in §2 below).
3. **A separate tag for unknown boards isn't enough** (§8a.2). The box's light-bar code mostly ignores tags:
   `read_status` takes any line with `st amb=`, `set_param` any `ack set ...`, and an untargeted `push_track` any
   `trk ok`. `jaw.py` looks for `jaw>` **anywhere** in a line, so an alias containing `jaw>` would match too.
   - **Bridge:** never print an unknown sender's text, except a checked `hello`. Replace control characters in
     **every** received line, because a newline in a packet can fake a second line from another device.
   - **Box:** match the tag at the **start** of the line, for the bar (`bar> `) as well as the boards.
4. **Dropping a peer could send a command to the wrong servos.** Queued lines store the peer's **position in the
   table**. If `.peer drop` moves entries up or reuses a position, a line meant for one board could go to another.
   - **Fix:** never move entries. On drop, delete that peer's queued lines and clear its timing and counters. Refuse
     to change or drop a peer while a send to it is in progress (`-> peer err busy`). Include this in the tests.
5. **The radio callback can't safely read a table that changes.** `onRecv` runs in the WiFi task, looks up the sender
   and prints in several pieces. With runtime changes it could read a half-changed entry. Its output can already mix
   with `loop()`'s.
   - **Fix:** the callback only copies the MAC and data into a fixed queue. `loop()` does the lookup and prints each
     line with one write. Count any lines lost when that queue is full in `.stats`.
6. **"Keep the old `jaw` name until the box has migrated" needs a rule** (§6, §8a.11). One MAC can't have two reply
   tags.
   - **Fix:** one entry per MAC. If the MAC is already listed, `.peer add ss5fb428 44:B1:76:5F:B4:28` **renames** its
     entry. Until then it is `@jaw` / `jaw>`; afterwards it is only `@ss5fb428` / `ss5fb428>`.
     `.peer add jaw 44:B1:76:5F:B4:28` undoes it.
   - The box renames it, checks the bridge's list, then changes its own config. If that fails, it renames it back.
     **Restoring the box's snapshot doesn't undo the bridge's rename**, so going back must do both.
   - `bar` and `jaw` are saved as starting entries **once**. After that, the saved list is used, so a dropped `jaw`
     doesn't come back after a restart. `bar` stays entry 0 and can't be dropped, renamed or given another MAC.
7. **New boards could start out already paired** (§8a.12). If the firmware keeps its compiled-in bridge MAC as the
   default, every new board uses it and never sends `hello`.
   - **Fix:** use that default only when the board's own MAC is the Yeti's (`44:B1:76:5F:B4:28`) and no pairing has
     ever been saved. An explicit `unpair` must be saved too, so a restart doesn't pair the Yeti again.
8. **The warning about new boards near the bridge must include C3s** (§8a.2). It only names the S3, but any new XIAO
   running today's `jaw.ino` has the same problem. Rev A will be tested with a **C3 first**, so this matters there.
   Reusing the Yeti's XIAO is fine because the bridge knows its MAC. Until the bridge is updated, test a new XIAO
   with a no-radio sketch, or with the bridge off or out of range.
9. **An alias with spaces breaks the `key=value` format** (§2a). In `alias=Tiki Eyes v=2`, the box reads only `Tiki`.
   An alias containing `sens=11` could also be read as a real field.
   - **Fix:** percent-encode it in `hello`, `caps` and `st` (`alias=Tiki%20Eyes`), and reject control characters. Set
     a limit in **bytes**, such as 32 before encoding. Encoding can triple that, so check the whole line still fits
     in 240 bytes.

## 2. Proposed bridge commands

Existing commands and their output stay the same. IDs are lower case. In the replies below, `<mac>` is the full MAC.

| Command | Reply |
|---|---|
| `.ver` | `-> bridge v=2 peers=<used>/<max> line=240`. Today's bridge answers `-> unknown bridge command`, so the box can tell it's too old |
| `.peer add <id> <mac>` | `-> peer ok add <id> <mac>` once it works on the radio **and** is saved. It also renames (item 6). Repeating the same command is safe and doesn't write to flash |
| `.peer drop <id>` | `-> peer ok drop <id>`; if it isn't listed: `-> peer err unknown <id>` |
| `.peer list` | one `-> peer <id> <mac>` line per entry, then `-> peers end n=<n>`. The box uses this, not `.peers` |
| any error | `-> peer err <reason> ...`: `full`, `busy`, `name-used`, `bad-id`, `bad-mac`, `reserved`, `radio` or `save`. If the radio or save step fails, the bridge goes back to its previous state |

- **IDs:** `[a-z0-9]`, at most 15 characters, which fits `ss` plus a full MAC. `bar` is reserved; `jaw` is allowed only
  for the Yeti's MAC. A name already used by another MAC is refused. The bridge also refuses all-zero, broadcast and
  multicast MACs, and its own.
- **A new board:** `new> <mac> hello dev=jaw id=... alias=... v=2`, with the MAC taken from the packet. The bridge
  passes it on only if it matches that format and its ID is the short or full-MAC form of that MAC. Each MAC is limited to one line every 10 s,
  with a fixed-size list of recent MACs and an overall limit.
- **Anything else from an unknown MAC:** `new> <mac> other`, without its text. Each MAC is limited to one line every
  30 s, under the same overall limit. This also shows a paired board that the bridge has lost, when it next sends
  something, such as `caps` at power-up.
- **A known board that sends `hello`** keeps its own tag (`ss5fb428> hello ...`). It has lost its pairing, so the box
  should offer to pair it again. **The box must not pair it automatically.**

**Adding a board:** `.peer add`, wait for `peer ok`, send `@<id> pair <id>`, then wait for the **board's**
`<id>> paired ...`. `-> ok` only means the radio delivered the line. If no reply comes, send `pair <id>` again before dropping the board: it
may have paired and only its reply was lost. Repeating `pair <id>` from the same bridge must be safe.

**Removing a board:** send `unpair`, wait for the board's reply **or** an `<id>> hello` received after `unpair` was sent, then
send `.peer drop`. If the reply is lost, the board ignores another `unpair`, so its `hello` is the only confirmation. A board that is off can still
be dropped, but it stays paired to this bridge. It can be added again later.

**Keeping the lists in step:** after every connection, the box compares a complete `.peer list` with its own records,
**matching boards by MAC**. `.peer add` renames a MAC that is already listed. So the box adds a board by itself only if
**both its MAC and its ID are missing** from the list. If either is there with a different partner, it shows the
mismatch and changes nothing. Otherwise, a record saying `ss5fb428` would rename the Yeti before the agreed time. It
**asks before dropping** extra boards, so an old snapshot can't silently disconnect one. Do this outside shows. The bridge saves its list to flash only when it changes.

## 3. Other bridge changes for phase 0

1. **Limits:** 16 peers, including the bar. ESP-NOW allows 20, and the bridge doesn't need a broadcast peer. Encryption
   is limited further: `esp_now.h` says 6 encrypted peers, and this core's build setting is 7.
2. **Full-MAC IDs don't fit with a full-size line.** `@ss<12 hex> ` plus 240 characters is 256; today's buffer holds
   255. Make it bigger and test that exact length. The normal 8-character ID fits.
3. **USB output can be lost.** The send buffer is 256 bytes and the timeout is 0, so if the Pi falls behind, part of a
   line can be lost. A 16-entry `.peer list` is over 256 bytes. Set a bigger buffer before `Serial.begin()` and send
   long lists in parts from `loop()`. Keep the timeout at 0, only start a line if all of it fits, and count any
   dropped.
4. **Late send results:** after the 200 ms timeout, a late result can be credited to the next send. Check the
   destination MAC (`des_addr`), copying it inside the callback. That can't separate two sends to the **same** board,
   so after a timeout, also wait for the late result or restart ESP-NOW before sending to that board again.
5. **Errors should name the board:** add `@<id>` to the no-callback, too-long and queue-full messages for every board
   except the bar, keeping the current start of each message.
6. **Boards that are off can delay the others.** Only one send runs at a time, so each failed send holds up the rest,
   for up to 200 ms if no result arrives. All boards also share 16 queue slots.
   - **Box:** don't send regular `boxhold`, `pos` or status lines to a board known to be off. Check it occasionally
     instead, and spread the `boxhold` lines out.
   - **Bridge:** limit each board's share of the queue, so one can't fill it. **Measure cue delay with one board off**
     before adding cue priority. Do this before a two-prop conversation (§9a).
7. **Incoming size:** ESP-NOW v2 on this core can carry up to 1,470 bytes. Reject and count packets over 250 bytes
   instead of cutting them short. Boards should keep their lines to 240 bytes.
8. **Phase C2 needs a small bridge change.** Only `trk` lines always keep the 60 ms gap. The show-file transfer,
   `xfer`, must be added to `isBulk()`, or `.gap` could shorten its gap.

Other new commands, such as `boxhold`, `loop`, `play`, `run` and `wifi`, need no bridge changes if they fit in 240 bytes.

## 4. Pairing (open question 3)

**The user's decisions, 2026-11-30, recorded by the SFX Box session (design §10.3):** v1 pairing only needs to prevent
mistakes, and a dead bridge is replaced by copying its radio MAC. **Copying the MAC hasn't been tested. Test it during
phase 0 before relying on it.** Unpairing over USB is still the fallback for the servo boards. If copying doesn't
work, the bar needs reflashing with the new bridge's MAC. The notes below explain the choices.

- **Checking the MAC prevents mistakes, not attacks.** A MAC can be faked, and these packets aren't encrypted. An
  unpaired board also accepts the first bridge that sends `pair`. Don't call this secure. **Proposal:** use it for v1,
  and decide separately whether someone nearby deliberately moving the servos is a risk worth covering. Encryption
  would need a safe way to share keys and would limit the number of boards.
- **If the bridge's XIAO dies, every paired board refuses its replacement.** The bar's bridge MAC is compiled in too.
  Each board needs a way to unpair **without its old bridge**: USB for all of them, plus the S3's own page. Rev A has
  no setup button.
  - **Chosen, but not tested:** the new bridge uses the old one's radio MAC (`esp_wifi_set_mac`), so no board
    needs changing. The box's `BRIDGE_MAC` must still change, because it finds the bridge by its USB serial number.
    Never run both bridges with the same MAC. The new bridge
    starts without the old one's saved boards, so the box adds them again from its records.

## 5. Order for phase 0

1. Agree on §1 and §2, and update the design.
2. **Bar and Yeti:** add the sender check. The Yeti also gets its ID and pairing support. Check that both still work
   with today's bridge.
3. **Bridge:** build and test it here, then arrange the flash with the SFX Box session, which controls the Pi and the
   serial port. Check that the bar and `@jaw` / `jaw>` still work with **today's box software**.
4. **Box:** update it, rename the Yeti, and check the bridge's list. Then test going back.
5. **Only then** power a new board near the bridge, and add it from the Hardware page.

**Bridge tests needed:** the saved list after a restart, including a dropped `jaw`; save and radio failures; renaming
and undoing it; dropping a peer with lines queued or a send in progress; reusing an entry; newlines and fake tags;
too many unknown MACs; the longest line with the longest ID; a full USB buffer; and late send results.
Then compile it for the C3 and test it on the real bridge, because the fake radio can't check timing or the WiFi task.

## 6. Follow-up, 2026-11-30

From the Servo-Sensor-board session (its review §7, `f42e565`); all fine for the bridge:

1. **`pair <id>`:** the board accepts only its own short or full-MAC ID. `hello` can use either. If the same bridge
   later sends the other valid ID, the board should switch to it. Otherwise, the bridge and board could end up using
   different IDs after a rename.
2. **Lost `unpair` reply:** a later `hello` also confirms it. This works because a paired board never sends `hello`,
   and the bridge passes on a known board's `hello` under its own tag. A `hello` received before `unpair` was sent
   doesn't count.
3. **`boxhold on|off` replaces `hold on|off`.** Today's `jaw.ino` would read `hold on` as 0° and move Servo 1 to its
   low limit.
4. **Long replies from the bar:** `bar.ino` builds automatic acks the same way. The bridge sends at most 240
   characters, so the longest ack is 244. That still fits ESP-NOW's 250, so nothing fails today, but it's over the new
   240-byte limit. Limit the bar's replies to 240 bytes, and have it refuse received packets over 240 bytes. Do both
   in the phase 0 sender-check update.
5. **`xfer`** is the C2 transfer command. It will be added to `isBulk()` in C2.

## 7. Built, 2026-11-30

The bridge follows §1 to §3. It was tested on a PC and compiled for the C3 (72 % of program space) before it was
flashed. How it differs from the plan above:

1. **USB output (§3.3): it does not check for room first.** In core 3.3.11, `write()` is also what restarts stalled
   output, so skipping it could silence the bridge for good. Each line is one `write()` instead. While a host is
   connected and the timeout is 0, a write that fits the buffer is queued whole or not at all, and lost lines are
   counted. Only `.peer list` waits for room. It reads no more input until it finishes, and gives up after 500 ms
   without progress.
2. **Queue:** 24 lines in total, and at most 16 for each prop. The bar can still queue 16, as before.
3. **`xfer` is already in `isBulk()`,** so phase C2 won't need a new bridge. No board uses it yet.
4. **Two extra rules for `.peer`:** `new` is also a reserved ID, because `new>` is the tag for unknown boards. A
   badly formed command gets `-> peer err usage ...`.
5. **Unknown boards, in total:** at most 8 `hello` lines and 4 `other` lines in 10 s. They are counted separately, so
   a flood of `other` can't hide a `hello`.
6. **Control characters inside a line from the host are refused:** `-> control character in line, not sent`, plus
   ` @<id>` for any prop except the bar. The check comes before trimming, so a zero byte can't cut a line short.
7. **If a drop deletes queued lines,** `-> <n> queued line(s) deleted @<id>` comes just before `-> peer ok drop <id>`.
8. **A missing send report** makes that prop wait up to 300 ms for it. Then ESP-NOW is restarted, and the bridge says
   `-> ESP-NOW restarted`. If ESP-NOW fails to start, it tries again every 2 s.
9. **An older bug is fixed.** A prop that had been sent nothing for about 25 days looked as if it was still in its
   gap, and could be blocked until about day 50.
10. **A saved list that can't be read** is not overwritten. The bridge starts with the bar and `jaw`, and says so at
    boot and in `.stats`, until a `.peer` command saves a new list.

**Not built:** copying a dead bridge's radio MAC (§4). **Not measured:** cue delay with one board off (§3.6).

**Flashing it, and what to check** (agreed with the SFX Box session). Do this with no show running and after the
user approves it. Nothing is renamed, and **`full` is never used**:

1. **The SFX Box session** records the bar's `st` and the Yeti's `caps` through the app, and checks for new
   undervoltage warnings. Then it stops `sfx-box`, checks that nothing else has the bridge's port open, and says the
   port is free. The app has no other way to release the port.
2. **This session** flashes the bridge (app only). **The service stays stopped**, so `send.sh` can safely open the port:

   ```bash
   ./flash.sh bridge bridge
   ./send.sh bridge .ver ".peer list" .stats st "@jaw caps" .stats
   ./send.sh bridge .ver ".peer list"
   ```

   - Expect 2 peers, a saved list, and no restarts or lost lines.
   - `st` must get `-> ok` and a `bar>` reply. `@jaw caps` must get `-> ok @jaw` and a `jaw>` reply.
   - The second connection restarts the bridge, so it checks the saved list.
   - **If a send says `NO SEND CALLBACK`, send reports aren't being matched.** Treat that as a failure.
3. **If anything fails,** flash 4dff6ef and check `st` and `@jaw caps` again, with the service still stopped. Either way,
   tell the SFX Box session when the port is free and what happened.
4. **The SFX Box session** starts the service. It checks `st`, `caps`, a track push to each prop, a greeting, a Yeti
   line and both Yeti sensors.

**Later, in a session of its own:** with the Yeti off, send it a line and expect `-> DELIVERY FAILED @jaw`. Check that
the bar still answers, and measure the cue delay.

## 8. Flashed, 2026-11-30

f6068f1, app only, hash verified, with `sfx-box` stopped. There were no undervoltage warnings during the flash or
these checks.

**Passed on the real bridge,** through `send.sh`, with the service still stopped:
- `.ver`, `.peer list` and `.stats` gave the expected replies.
- `st` got `-> ok` and the bar's reply. `@jaw caps` got `-> ok @jaw` and the Yeti's reply. **So send reports are
  matched by MAC on real hardware.** No reports were late or stray, the radio never restarted, and nothing was lost.
- **The saved list is kept in real flash.** The starting list is also the default, so finding it after a restart
  proves nothing. A made-up board was added instead: it was still listed after one restart. Once dropped, it was
  still gone after another. Adding it twice was accepted, and `.peer drop bar` was refused.

**Passed with the SFX Box's current app** (checked by its session, with the user watching):
- The bar's `st` and the Yeti's `caps` were the same as before the flash.
- A track loaded on each: clip 54387 (990 frames) on the bar and clip 31319 (980 frames) on the Yeti. The Yeti's next
  track loaded after its line (clip 19865, 640 frames).
- The bar's greeting was cued, and the light followed the voice. The Yeti's line was cued, and its mouth moved.
- Both Yeti sensors were logged as active and then clear, and they triggered the visit. The Hardware page's live
  display wasn't confirmed separately.
- There were no failed asks and no new undervoltage warnings. **This doesn't rule out messages such as
  `-> ESP-NOW restarted` or `new> ...`:** the box doesn't log bridge lines that nothing asked for. Its session has been
  asked to log them in phase 0.

**Not checked yet:** a real unknown board, including whether the bar ignores one; renaming the Yeti and back; a board
that is off; cue delay; a missing send report; copying the bridge's radio MAC.

## 9. Before the box's part of phase 0, 2026-11-30

This session agreed to the SFX Box session's plan: build it, deploy it with the Yeti still called `jaw`, and rename the
Yeti later, at a time agreed with the user. It asked for these rules:

- **The box's records keep each board's current bridge ID,** and the lists are compared as in §2. Only the agreed
  rename and its undo may change the Yeti's ID on the bridge.
- **If a reply is missing, read the list again** before retrying or undoing, because the change may have worked.
- **The rename must survive a power cut.** "Rename in progress" and the snapshot are saved before `.peer add`. If that
  record is there at startup, the box shows both sides and asks whether to finish or undo. Until that's settled, it
  blocks new shows and sends to the Yeti.
- **Adding, pairing and unpairing boards stay off, on the server too,** until the unknown-board test passes and the
  user turns them on. `strangertest` sends a valid `hello` but can't be paired, so it must never be added.
- **`show` is not a backup of what's saved.** It reports the settings in use, which may be unsaved. A copy counts as
  saved only if it was read right after `saved params`, with no changes in between. Never send `save` just to make a
  backup.
- **The unknown-board test comes after that deploy,** so the box's new logs can record it.

**Where it stopped, 2026-11-30** (box details reported by its session): the box's part is deployed and checked (SFX Box
`22ce4f1` and `2fefbb8`), with the Yeti still `jaw` on the bridge. The box shows its records as matching the bridge's
list. Its ID in the box's records is `ss5fb428`, and the user has named it "Yeti". Adding boards is still off on the
server. **Next, in order:** the unknown-board test (`firmware/README.md`, "Testing with a stranger"; the spare C3 hasn't
been flashed), then the user decides whether to turn on adding boards. The Yeti's rename needs a separate time, agreed
with everyone. Merge `claude/stranger-test` after the test passes. If it fails, ask the user first.

## 10. Unknown-board test, 2026-12-02

Run with `strangertest` on the user's spare C3 (44:B1:76:5F:B9:C8, `ss5fb9c8`), as in `firmware/README.md`. The output
is in `~/yeti-baseline/stranger-*.txt`. There were no undervoltage warnings during it.

| Part | Result |
|---|---|
| 1. With the service stopped, the stranger sent to the bar and the bridge | **Passed.** Every unicast was `delivered`. The bar ignored `st` and `set yellow 0.41`: its only replies were to the bridge, and `y` stayed 0.40. The bridge passed on the real hello once, as `new> 44:B1:76:5F:B9:C8 hello ...`, and showed one `other` line. It hid the other 7 fake lines and refused 251 bytes. No fake text reached the host. The Yeti ignored the broadcast hello |
| 2. 1,237 noise packets in 25 s | **Passed.** The bar answered 4 of 4 `st` and the Yeti 4 of 4 `caps`, with none lost and no restarts. 939 were counted as not shown; the rest arrived before or during the bridge's restart |
| 3. With the service running, hello floods while the show was opened and a greeting played (box logs) | **Passed.** Both tracks loaded (`— loaded`), the greeting was cued, and the Yeti answered `caps`. The bridge showed `new>` about every 10 s, and the box never added it. Its `.stats`: 104 sent, 0 failed, 0 lost, 3,911 not shown. The user confirmed that the light followed the voice |

**Two notes for next time:** closing a `send.sh` running on the workstation leaves its script running on the box, still
holding the board's port. Stop that script on the box, then send the board `stop`. Also, broadcasts are never
confirmed, so part 3 can't show that the bar received the flood.

## 11. The Yeti's rename, 2026-12-02

The user pressed **Use ID** on the Hardware page at about 14:08, with no show running and the Yeti on. The box logged
`renamed jaw to ss5fb428; 2 sensor names changed`, and nothing was left pending. Checks reported by the SFX Box
session, with `sfx-box` stopped (with the user's OK) and the bridge's port opened directly. Opening the port restarted
the bridge, so the `.stats` counts below start from 0.

| Check | Result |
|---|---|
| `.ver` | `-> bridge v=2 peers=2/16 line=240` |
| `.peer list`, after the restart | `bar F0:9E:9E:B2:A8:28`, `ss5fb428 44:B1:76:5F:B4:28`, `peers end n=2`. **The rename survived the restart** |
| `.stats` after 2 sends | sent ok 2, failed 0; bar ok 0; ss5fb428 ok 2, failed 0; lost 0, too long 0, unknown not shown 0; usb lines lost 0, late 0, stray 0, radio restarts 0; peer list: saved |
| `@jaw st` | `-> unknown prop @jaw — known: bar ss5fb428`. The old name is gone |
| `@ss5fb428 caps` | `-> ok @ss5fb428`, then `ss5fb428> caps dev=jaw v=1 servos=4 driven=4 sensors=2 sens=00 id=ss5fb428 alias=Yeti1` |
| Service restarted at 14:13 | Its `.stats` has an `ss5fb428 ok 2 failed 0` row, and `caps` answers every 10 s under `ss5fb428` |

The alias `Yeti1` was set by the user earlier and has nothing to do with the rename. `dev=jaw` is the board's type, not
its bridge ID, so it stays.

**Then, with the show and the Yeti (14:15–14:21):**

| Check | Result |
|---|---|
| Sensors, show closed | Sensor 1 alone, sensor 2 alone and both together each arrived as `ss5fb428> ev sensor`, logged as "servo board: sensor N active/clear" |
| Show push (14:15:41) | `Yeti: loaded 'nervous Ah hello there friend I am Yeti.wav' as clip 9031 … — loaded`. The Tiki (bar) track loaded too, and a second Yeti push (clip 325) loaded after the first greeting |
| Cue | "Yeti Speaks" fired twice, `tripped by ss5fb428:both`, each time `cued clip 9031 at 0.000s (lead -40ms)` with a release at the end. The user confirmed the mouth moved both times |
| `.stats` at show close (14:17:08) | sent ok 95, failed 0; bar ok 24; ss5fb428 ok 71, failed 0; lost 0, too long 0, unknown not shown 0; usb lines lost 0 |
| Yeti power cycle | `caps` came back as `ss5fb428> … id=ss5fb428 alias=Yeti1` |
| **Undo rename** (about 14:19:54) | The bridge and the box went back to `jaw`. The sensor names went back to `jaw:1only` and `jaw:both`, `caps` answered as `jaw> … alias=Yeti1`, and nothing was left pending |
| **Second rename** (about 14:20:57) | Back to `ss5fb428`, with 2 sensor names changed. `caps` answers as `ss5fb428>`, and nothing is pending |

**Passed. The Yeti is `ss5fb428` on the bridge for good.** The `@jaw` refusal and the list-after-restart check weren't
repeated for the second rename. It uses the same code path as the first, which passed both. The box compares its records
with the bridge's list each time the service starts, so the next restart checks that the saved list is right.

**Follow-up, 14:29:** after the service restarted (SFX Box `2a1342c`), the Hardware card read "Bridge: v2 · 2/16 boards ·
matches", with nothing in red, and `.stats` showed `ss5fb428 ok 1 failed 0`. That confirms the second rename was saved.
At the user's request, the SFX Box session then removed the **Use ID** and **Undo rename** buttons and their web route.
The rename can now be run only through the box's MCP command. Adding boards stays off.

## 12. A second servo board added: ss8f9540, 2026-12-14

The rev A board (XIAO ESP32-S3, MAC 3C:0D:0D:8F:95:40) was added through the app with the user's go at about 14:32, running
jaw.ino phase 0 (Servo-Sensor-board b0952d2). It was the first add through the box's `boards.add_board` (rules 1, 2 and
4 above). Taken from the box's journal (the SFX Box session); this repo had no part in it.

- **Hello as received:** `new> 3C:0D:0D:8F:95:40 hello dev=jaw id=ss8f9540 alias= v=2`, at 14:32:02 and 14:32:40.
- **`.stats` before** (14:30:25): `lbb2a828 ok 0 failed 1`, `ss5fb428 ok 0 failed 1`, received lost 0, too long 0.
  The bar and the Yeti were off, so those failures are expected.
- **`.stats` after** (14:33:25): the same, plus `ss8f9540 ok 0 failed 0`. The bar's and the Yeti's counts are unchanged.
- **Power cycle:** the S3 was still paired after one (Servo-Sensor-board README 8b2c4a4).
- `.ver` and `.peer list` from that day were not kept.
- **Later, 2026-12-15, at the box's 13:35:46 service restart** (nothing was stopped for it): `.stats` showed
  `lbb2a828 ok 0 failed 1 | ss5fb428 ok 0 failed 0 | ss8f9540 ok 0 failed 0`, with nothing lost or late on either
  side, no radio restarts, and the peer list saved. After the box connected, the Yeti (off) gained one failed send.
  The box checks `.ver` and `.peer list` on every connect and logs only a mismatch. None was logged, so the bridge
  holds lbb2a828 (entry 0), ss5fb428 and ss8f9540, as the box expects. The raw reply lines aren't kept; they show on
  Hardware > Radio bridge.

The S3 needs nothing different from the bridge: jaw.ino runs WIFI_STA on channel 1, sends on WIFI_IF_STA, and its ID
comes from the STA MAC. **Watch for this when the S3 gets its own pages (phase E):** an access point must stay on
channel 1 in AP+STA mode, and ESP-NOW must stay on the STA interface. Otherwise the board's hello no longer matches
its sending MAC, or sends fail with nothing printed. The servo-board session has a proof test planned: with the AP up
and a phone joined, the box still gets `caps` and sensor events.
