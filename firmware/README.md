# firmware/

Two sketches, two ends of one radio link, versioned together — see the note in
`../CLAUDE.md` for why the bridge lives here rather than in the SFX Box's repo.

| | |
|---|---|
| `metercheck/` | Steady DC on D10 so a multimeter can prove the level shifter. **Run this before the strip is ever connected.** |
| `bringup/` | Five staged hardware questions, with the strip attached. |
| `pixelcheck/` | Whole-strip primaries and fixed markers, held. For when `bringup` raises a question about one pixel or one channel — it removes motion from the answer. |
| `bar/` | The light bar — the ambience renderer. **Tunable live over serial.** **Flashed 2026-12-02 (9ea6059): an `lb` ID (lbb2a828), alias, `caps` and pairing, following the servo board's rules (docs/10-light-bar-id.md). Settings and track unchanged; greetings work through the app.** The radio code is in `link.h` (ported from the servo board's `jaw.ino`, with `ident.h` copied from it), tested by `bar/test/run.sh`. It only accepts packets from its paired bridge, and limits lines to 240 bytes both ways. `show` counts the packets it refuses. Before: 584f2f4. |
| `jaw/`, `jawcheck/` | **Moved to [Servo-Sensor-board](https://github.com/schubbydoo/Servo-Sensor-board)** (2026-11-26): the servo/sensor remote's firmware. `flash.sh`, `send.sh` and `monitor.sh` here still know the `jaw` target's MAC; that repo has its own copies. |
| `strangertest/` | **For a spare C3 only.** Plays an unknown board, to test what the bar and the bridge accept. Run 2026-12-02. See "Testing with a stranger". |
| `bridge/` | The SFX Box's radio — serial ⇄ ESP-NOW, to one or more props. **Working for the bar and the servo board.** **v3 flashed 2026-12-02 (9ea6059):** the bar (entry 0) can be renamed to its `lb` ID and back, and light bars' hellos are accepted (docs/10). v2 (f6068f1, 2026-11-30) added boards at runtime and kept unknown boards apart. Both passed their direct checks and the app's. See below. Before v2: 4dff6ef. |

---

## Where the boards are

**Both XIAOs are plugged into the SFX Box's USB, not into a PC.** That was not
the original plan and it is better than the original plan: the box is a Linux
machine with a shell on it, so building, flashing and reading serial need no
human in the loop. The only step that needs a person is looking at the strip.

Two identical boards enumerate as `ttyACM0` and `ttyACM1` in whatever order they
were plugged in, so **nothing here addresses a board by `ttyACM` number** — that
flashes a different board depending on what happened at boot. The ESP32-C3's USB
descriptor carries its MAC, so `/dev/serial/by-id/` gives each one a name that
survives replugging, renumbering and reboots.

| Board | MAC | Why it matters |
|---|---|---|
| **bar** | `F0:9E:9E:B2:A8:28` | the renderer, in the light bar |
| **bridge** | `F0:9E:9E:B2:3D:38` | on the Pi's USB; **this is the peer address the bar transmits to** |

Read a board's MAC without flashing it:

```bash
esptool --port /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_<MAC>-if00 \
        --after no-reset read-mac
```

Both addresses appear in exactly one place each in `flash.sh` and `monitor.sh`.
Swap a board, change them there.

---

## More than one prop on the bridge

*Written 2026-11-12 and flashed 2026-11-14 (4dff6ef). **The parts marked v2 were flashed 2026-11-30
(f6068f1).** What has been checked on the real bridge, and what hasn't, is in
`docs/09-bridge-peers-review.md` §8, with the design and the agreed replies.*

A line is for the light bar unless it says otherwise. Nothing that worked before changes:

```
./send.sh bridge "amb water"        # the bar — exactly as before
./send.sh bridge "@bar amb water"   # the bar, said explicitly
./send.sh bridge "@jaw st"          # the jaw prop
```

The `@name` is stripped before the line goes out, so every prop understands the same commands.
Replies are tagged by who sent them: the bar's stay exactly as they were (`bar> ...`, `-> ok`),
and any other prop is named (`jaw> ...`, `-> ok @jaw`).

**The list of props (v2)** is kept in the bridge's flash, up to 16 including the bar. A first boot saves
the bar and the Yeti (as `jaw`), so nothing changes until the box changes it. After that the saved list is
used as it is, and a dropped `jaw` stays dropped. The bar is always entry 0, and its MAC is compiled in
(`BAR_MAC`). The Yeti's is `YETI_MAC` in `bridge_logic.h`, and is also in `flash.sh` and `send.sh`.

**Bridge commands** (typed at the bridge, never forwarded): `.stats` counts · `.peers` the table ·
`.mac` · `.gap` shows the pacing, `.gap 30` sets it. New in v2:

| Command | What it does |
|---|---|
| `.ver` | `-> bridge v=3 peers=2/16 line=240` (v2 before 2026-12-02) |
| `.peer add <id> <mac>` | Adds a prop. If that MAC is already listed, **renames** it. Repeating it is safe, writes nothing, and mends a prop that isn't on the radio or a list that isn't saved |
| `.peer drop <id>` | Drops it and deletes its queued lines |
| `.peer list` | `-> peer <id> <mac>` for each, then `-> peers end n=<n>`. Without the `end` line, the list is incomplete |

A change is `-> peer ok ...` only once it works on the radio **and** is saved. Otherwise it is
`-> peer err <reason>` and nothing changes. The reasons are `full`, `busy`, `name-used`, `bad-id`, `bad-mac`,
`reserved`, `unknown`, `radio`, `save` and `usage`. **`busy` is temporary**: a send to that prop has not
finished, so try again. `.peer add` does not pair a board; that is `pair <id>`, sent to the board.

**Boards that aren't on the list (v2)** used to be shown as `bar>`. Now their text is never printed, except
for a checked `hello`. Both lines are limited, so a noisy board can't flood the port:

```
new> <mac> hello dev=jaw id=<ss id> alias=<alias> v=2
new> <mac> hello dev=bar id=<lb id> alias=<alias> v=2        (v3: a light bar)
new> <mac> other
```

**Control characters (v2).** A line from the host with one inside it is refused, because a servo board
ignores such a line while the radio still reports `-> ok`. Blanks and line endings at the ends are still
trimmed. In what a prop says, each one is replaced with `?`, so a newline can't fake another prop's line.

**If the radio doesn't report a send (v2)**, only that prop waits, so a late report can't be taken for its
next line's result. If there is still no report after 300 ms, ESP-NOW is restarted (`-> ESP-NOW restarted`).

**Going back to 4dff6ef:** check it out in a separate worktree and run its `./flash.sh bridge bridge` (app only,
**never `full`**). It ignores the saved list and knows only `bar` and `jaw`. So **if the Yeti has been renamed,
the box must go back too**, and any other added boards stop working until v2 is back.

**Pacing.** The bridge no longer sleeps after each line, which used to stall everything — a cue
for one prop waited behind a position update for another. Each prop now has its own gap, and a
line for one can go out while another is inside its gap. **The gap itself is unchanged at 60 ms**,
because that is what the bar was proven against and nobody has measured less. Two reasons it is
there: the bar holds one received line and drops anything that arrives before it has taken it, and
ESP-NOW loses *both* packets if a second is queued before the first completes. `trk` lines (and, in
v2, the planned `xfer` lines) always keep 60 ms, even if `.gap` is lowered. To go faster, measure: set `.gap 30`, push a track, and
check that `trk ok` still comes back.

**Two behaviour changes worth knowing.** A line longer than 240 characters is now *refused*
rather than clipped (the old bridge sent the stump, which silently corrupted a track chunk). And
the `-> ok` reply is printed when the radio reports back, a few milliseconds after the line, not
before the bridge moves on.

**Tests that need no board:**

```bash
./bridge/test/run.sh
```

It runs the rules in isolation, then the real `bridge.ino` against a fake radio, fake flash and a fake
USB port, including pretend restarts. It can't check real timing, the WiFi task or real flash.
It proves the logic. It does **not** prove the sketch compiles on the real ESP32 core — only
`./flash.sh bridge bridge` does, so do that before flashing anything to the box.

### Testing with a stranger

`strangertest/` runs on a **spare C3** and plays a board that nobody knows. It checks, on real radios, that the bar
ignores everyone but its bridge, and that the bridge never shows a stranger's words as the bar's. **Written
2026-11-30; run 2026-12-02.** Its radio stays off until it is told to send. It never sends to the Yeti directly, and
`flash.sh` won't put it on the bar, the bridge or the Yeti. The commands are in the sketch's header.

Use a bare C3 with its antenna fitted, plugged into the box. Its MAC is in its name under `/dev/serial/by-id/`.
**Agree on a time with the SFX Box session first.** Flashing the spare goes through the box, and part 1 needs
`sfx-box` stopped, with the bridge's port free.

```bash
./flash.sh strangertest c3:AA:BB:CC:DD:EE:FF full     # full is for a spare board only, never the others
./send.sh c3:AA:BB:CC:DD:EE:FF mac                    # expect radio=off
```

**Part 1: what each one accepts (service stopped).** Keep ONE connection to the bridge open throughout, because
opening another restarts it and clears its counts. In one terminal:

```bash
./send.sh bridge .stats st "@jaw caps" "~60" st "@jaw caps" .stats
```

During the 60 s, in another:

```bash
./send.sh c3:AA:BB:CC:DD:EE:FF hello bar fake badhello big "~3"
```

| Look for | Expected |
|---|---|
| **Every packet to the bar or the bridge** (except the 251 bytes) | `delivered`. If not, that check has shown nothing: move the board closer and run it again |
| **The bar ignores it** | The only `bar>` lines are the answers to the two `st` lines sent through the bridge. The last one still says `y=0.40`, with the same `trk=` and `clip=`. If there is another `bar>` line or it says `y=0.41`, the check failed; send `set yellow 0.40` through the bridge |
| **The bridge shows the real hello** | One `new> <mac> hello ... alias=Stranger%20Test v=2`, with this board's MAC |
| **The bridge hides the rest** | At most one `new> <mac> other` every 30 s. **`FAKE`, `FFFF` and `ev sensor 1 1 60001` never appear** |
| **The Yeti ignores the hello** | The only `jaw>` lines are the two `caps` answers (and any real sensor events) |
| **The counts** | `unknown not shown` goes up, with no restarts. `too long` goes up by 1 only if the 251 bytes were delivered; the sender may refuse to send them |

**Part 2: during a flood.** This checks that strangers can't crowd out real messages.

```bash
./send.sh c3:AA:BB:CC:DD:EE:FF "noise 30" "~32"       # service still stopped: text to the bridge
./send.sh bridge "~2" st "~1" "@jaw caps" "~1" st .stats     # at the same time, in another terminal
./send.sh c3:AA:BB:CC:DD:EE:FF "flood 30" "~32"       # service running: hello broadcasts
```

- **Noise:** the bar and the Yeti must answer every time. The bridge can hold 16 received packets at once, so
  `received: lost` should stay 0.
- **Flood:** before it starts, open the show, so the tracks are loaded, then **stop the show**. Start the flood, then
  **open the show again**: closing it makes the app send both tracks again, even if the boards already have them. Then
  play a greeting. Start another flood if it ends first. In the app's log, both loads must end in `— loaded`
  (`already loaded` means nothing was sent, so it doesn't count). The light must follow the voice. `hello`
  broadcasts are never confirmed, so run `hello` in part 1 first, to show that they get through.

A flood also uses up radio time, so a late or lost message doesn't prove that the sender check failed. Run it again
without the flood, then with the board further away, before blaming the firmware.

Afterwards, **unplug the spare**. Its radio also goes off when it restarts.

**Stopping a flood early:** closing `send.sh` on the workstation does **not** stop its script on the box, which keeps
the spare's port and keeps sending flood commands. Stop that script on the box (`pgrep -f <the spare's MAC>`), then
run `./send.sh c3:<MAC> stop`.

**Run 2026-12-02: passed** (`docs/09-bridge-peers-review.md` §10).

---

## Build and flash

Build happens on the workstation, flashing happens on the box. The box gets
`esptool` in its own venv and nothing else — a 1 GB Arduino toolchain does not
belong on a machine whose day job is running a prop.

```bash
./flash.sh bringup bar          # build firmware/bringup, flash the light bar
./flash.sh bridge bridge        # build firmware/bridge,  flash the radio
./flash.sh bringup bar full     # full-chip image, for a board never flashed before

./monitor.sh bar                # follow serial until interrupted
./monitor.sh bar 30             # ...for 30 seconds
./monitor.sh bar 30 raw         # ...keeping the boot ROM and FastLED chatter

./send.sh bridge "amb water"    # over the AIR — this is the one you want
./send.sh bridge st             # one-line state, answered over the air
./send.sh bridge pwr            # estimated draw vs the cap, also over the air
./send.sh bridge "len 24"       # the bar is 24 inches this season
./send.sh bridge ends           # ...prove it: first and last pixel, 15s
./send.sh bar show              # every live parameter (resets the board, see below)
./send.sh bar "set breath 1.4"  # change one and watch it happen
./send.sh bar "speak 4"         # synthetic speech envelope, no radio needed
./send.sh bar "env 0.8"         # hold excitation, to judge the top end
```

### Tune over the RADIO, not over the bar's serial

**Opening the bar's serial port reboots it.** The C3's native USB-JTAG resets the
chip on connect, so every separate `send.sh bar "set ..."` applies one value to a
fresh set of compiled defaults and loses whatever came before. The live-tuning
loop does not work that way and never did.

Send through the bridge instead. That resets the *bridge*, which has no state
worth keeping, and the bar is never interrupted — so settings accumulate:

```
./send.sh bridge "set yellow 0.75"
./send.sh bridge "set brightness 90"
./send.sh bridge st
   bar> st amb=fire y=0.75 br=90 breath=1.10 rel=0.080 gain=1.20 env=0.00
```

`st` and `pwr` are the replies that come back over the air, and they exist because
`show` cannot: reading the bar's own serial to check what you just set reboots it
first, so the answer is always the defaults.

### Asking what it draws

All 144 pixels are lit as of 2026-09-12. The arithmetic said that would put the
approved look within a few percent of the 1500 mA cap; **measurement says it does
not — 887-1185 mA across 14 samples, never once `LIMITING`.** Either way, "is the
limiter dimming me?" is a question about the *look* that cannot be answered by
reading the source, because it depends on the frame on the strip right now:

```
./send.sh bridge pwr
   bar> pwr leds=144 br=110 allowed=110 wantMA=1181 capMA=1500 estMA=1181 headroom (+~45mA XIAO, not counted)
```

`wantMA` is what this frame would draw at `brightness`; `estMA` is what the cap
allows it. **`LIMITING` instead of `headroom` means the cap set the level of what
you are looking at, not `brightness`** — a dim that moves against the effect, so
the fix is a lower `brightness` rather than a higher `maxMA`. `st` carries `mA=`
with a `!` for the limiting case, so the routine one-liner shows it too.

`set maxMA <mA>` moves the cap live, which is what makes a USB meter usable.
**Measured 2026-09-12: the meter reads 5.05 V / ~0.80 A, BELOW `estMA`, not
above** — the model counts LEDs only at an assumed 5.0 V and does not know about
`setCorrection(TypicalLEDStrip)`, so it runs ~20-35 % high. That is the safe
direction: a real frame is further from the cap than `pwr` claims. Far *above*
would mean the model is wrong and the meter wins. Never set the cap above what
the supply delivers — a brownout part-way along a WS2812B run reads as random
colour, not as dimming.

One result worth knowing before you go hunting for peaks: **speech makes the bar
draw LESS.** Sampled during `speak`, the range was 427-987 mA — the lowest of the
session — because `blackout` darkens all 144 pixels between words while a word
flash brightens only a few.

### Telling it how long the bar is

The renderer draws whatever length it is told and **cannot notice it is wrong**. Since the
diffuser became flexible the bar gets contoured to each prop, so the length is a setting:

```
./send.sh bridge "len 24"       # inches — what a tape measure reads
   bar> len 24.1in leds=88 max=144
./send.sh bridge "set leds 88"  # the same thing, in the unit the strip has
./send.sh bridge ends           # pixel 0 and pixel 87, dim, 15s, nothing between
./send.sh bridge save           # or the next battery change forgets it
```

**A length below one pixel is refused, not clamped.** `String::toFloat()` answers 0.0 for
anything it cannot parse, so `len abc`, `set leds 0` and a stray character all arrive as zero —
and clamping zero up to 1 renders the fire into pixel 0 and blacks the other 143. That looks
*exactly* like a dead strip, which is the worst disguise a typo can wear: it sends you to the
wiring, the power and the level shifter before it occurs to you the firmware is doing as it was
told. It cost an evening of a working prop looking broken on 2026-09-12. The top end still
clamps — asking a 144-pixel build for 200 has an obvious right answer; zero does not.

**`ends` is the verification, and there is no other one.** The far marker should land at the
physical end of the diffuser: short of it, the number is low; no far marker at all and it is
high, addressing pixels that are not there. The near marker is amber and the far one blue
because the question is *where the far one is*, and both are deliberately dim — a white marker
blooms through a diffuser by enough to move the answer an inch.

**144 is MAX_LEDS**, the buffer size, and that one *is* a recompile. The whole buffer is clocked
out at any length, so a shorter bar buys no frame time; what it does buy is proportionally less
draw, which `pwr` reports without any arithmetic on your part.

Several commands in one connection also works — `send.sh bar "set a 1" "set b 2"
st` — which is the workaround when the radio is not an option.

**A compile is 60-90 s, which is why `send.sh` exists.** The fire has thirteen
parameters and every one is judged by eye; reflashing to try a number breaks the
comparison you are holding in your head. Nothing sent is persisted — the board
boots on its compiled defaults every time, deliberately, because a bar that lives
in a borrowed prop must not retain state that surprises its owner in March. When
a number is right, it goes back into `bar.ino` and gets committed.

Note the two-minute foreground limit on tooling here: run `flash.sh` in the
background or it can be killed mid-build. It was, once — during compile, so
nothing was written, but a kill during the write would be worse.

An app-only write is ~430 kB and a few seconds; `full` is 4 MB. Use `full` for a
board that has never been flashed or whose partition table changed.

`SFX_BOX` and `SFX_BOX_KEY` override the box's address and key.

### Workstation setup

```bash
curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | sh
arduino-cli core update-index
arduino-cli core install esp32:esp32     # large — several minutes
arduino-cli lib install FastLED          # 3.6+; 3.10.5 is what these were built against
```

### On the box, once

```bash
python3 -m venv ~/esptool-venv
~/esptool-venv/bin/pip install esptool
```

A venv rather than `pip install --user`: Debian 13 enforces PEP 668 and a bare
`pip install` fails with *externally-managed-environment*. The same rule the SFX
Box's own `CLAUDE.md` states.

---

## Board settings that matter

FQBN `esp32:esp32:XIAO_ESP32C3`. Defaults are correct; two are worth knowing:

- **USB CDC On Boot — leave it Enabled** (it is the default for this board).
  Disabled sends `Serial` to the UART pins instead of USB, and every
  `Serial.println` in these sketches prints into the void while the board looks
  hung.
- **Flash 4 MB, partition scheme default.** The bring-up sketch uses 32 % of
  program space, so there is room for the fire renderer, ESP-NOW, and a LittleFS
  partition of envelope tracks later.

---

## Using the Arduino IDE instead

Arduino IDE is installed on the Windows side and can do all of this, with two
caveats. The sketches live in WSL, so open them by UNC path
(`\\wsl.localhost\Ubuntu\home\shschubert\LED-Light-Bar\firmware\...`) rather
than copying them into `Documents\Arduino` — a second copy is a copy that
drifts, which is the same argument that keeps the bridge sketch in this repo.
And the boards are on the Pi now, so the IDE would only see them if one were
moved back to the PC.

---

## Order of operations

The strip is the expensive part and it is unforgiving: 5 V on the DIN pad kills
pixel 0 instantly. So the chain is proven from the XIAO outward, with the strip
connected last.

1. **`metercheck`, strip disconnected.** Rails, then D10 held LOW and HIGH while
   you probe U1 pins 2 and 3. Pin 3 at ~5 V while pin 2 is at 3.3 V proves the
   whole level-shifter stage at once — the D10 wire, 1OE actually grounded, VCC
   actually 5 V, and the part actually being an HCT rather than an HC.
2. **`bringup`, strip connected.** One pixel, then colour order, then a walk down
   the run, then the ends, then the whole strip under load. The walk now takes
   ~14 s rather than 6 (144 pixels at 90 ms), so that stage holds longer than the
   others; stage 4 — first and last pixel only — is the one that says whether
   the length matches the strip, and nothing in the firmware can tell
   otherwise. `bringup` tests MAX_LEDS — the whole buffer — because it is for a
   strip with no radio on it yet; once `bar` is running, `ends` asks the same
   question about the length actually set.
3. `bar` — the fire.

`metercheck` parks D10 as an input for its first ten seconds. Driving a pin into
an unpowered buffer pushes current through the input's clamp diode into a dead
VCC net, which TI rates at 20 mA and a bare GPIO can exceed. Small risk, free to
avoid: **power the TalentCell before or with USB, never after.**

## The speech protocol

Text over the link, base64 for the bulk. Everything except the track is small and infrequent.

```
trk begin <clip> <frames>      start a load; clears whatever was there
trk d <seq> <base64>           one chunk — 150 raw bytes, sequence CHECKED
trk end                        -> "trk ok <clip> <frames>" or "trk err ..."

cue <clip> <position_ms> <lead_ms>    at ACTUAL playback start
pos <position_ms>                     every ~2s; the bar EASES toward it
stop                                  release to idle
```

**The track is resident before playback starts and is never streamed.** 2 bytes per frame at
50 Hz is 100 B/s, so a 41 s greeting is 4.1 kB in 28 chunks. During the performance the link
carries a cue, a position update every couple of seconds, and nothing else — so packet loss
during a greeting is not a failure mode that exists.

**`cue` carries the position read from the playback handle at real playback start**, not from
when the engine decided to play. That is the whole of spec §5.7's one-clock rule. Measured at
±55 ms across 41 s with no accumulation.

Three things guard the transfer, and each caught a real bug:

- **the sequence number is checked against the byte offset**, not trusted — a dropped or short
  chunk shifts every later frame earlier and produces a track that plays perfectly and is
  silently out of time, which looks like bad sync rather than a lost packet
- **`trk end` verifies the byte count** — this caught a base64 decoder that dropped trailing
  partial groups, which worked by luck for any track whose last chunk was a multiple of 3
- **`push_track` requires a confirmation AND the absence of any error** — it once reported
  success beside a `trk err` in its own reply list

### THE TRACK LIVES IN RAM

**Any reflash or power cycle wipes it.** Re-push after flashing. In the field a battery blip
means a silently dark bar with no explanation — persisting it to flash is the most important
unbuilt thing here.

Corollary that cost a long diagnosis: **opening the bar's serial port reboots the C3**, so
`monitor.sh bar` destroys the track you were about to test. Use `send.sh bridge st` instead.

## Status

**Both sketches compile and run on the bar board, 2026-09-10.** The board boots,
FastLED claims the RMT peripheral on GPIO 10 with correct WS2812 bit timing, and
`bringup` cycles all five stages without resetting — including the full-strip
amber load. But **no strip has been connected yet**, so what any of it *looks*
like is still unknown, and the load stage so far proves only that the sketch does
not reset the board on its own.

**The full chain works and the effect is approved** (2026-09-10): the Tiki greeting plays,
the bar renders words in red over a breathing fire, and the two clocks agree to ±55 ms.
Compiled defaults are the approved values — `flashHue 0`, `flash 0.6`, `blackout 0.6`.

**Next, in order:** persist the track to flash; re-judge the palette on matte warm card;
then a `PIXEL` channel kind and a flow step on the box so this runs from the Show page
rather than from an SSH session.


---

## `jaw/` — the servo remote

**Moved to [Servo-Sensor-board](https://github.com/schubbydoo/Servo-Sensor-board)** on 2026-11-26 with its firmware, docs and drawings. The bridge stays
here: it forwards the board's text lines unchanged, so a change to the board's commands needs no bridge change,
only that repo and the SFX Box. The bridge does need the board on its list: today's has the Yeti's MAC compiled in, and v2 uses `.peer add`.
