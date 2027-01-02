# GD Code+

## Download

Get **`shene.gd-code-plus.geode`** (v1.6.0) and install it in Geode:

- [Download from this repository](https://github.com/shenekhalil36-alt/GDC-for-geode/raw/main/shene.gd-code-plus.geode)
- [Download from the v1.6.0 release](https://github.com/shenekhalil36-alt/GDC-for-geode/releases/download/v1.6.0/shene.gd-code-plus.geode)

**GD Code+** is Shene Khalil's Geode mod for Geometry Dash. It adds a circular **+** button to the **My Levels** screen. From there you can pick a `.GDC` file or write GDC+ in the built-in **Code Editor** (Shene's coding language for GD levels and triggers), choose a level, and the mod opens Geometry Dash's editor and places the compiled blocks and triggers there.

- Mod ID: `shene.gd-code-plus`
- Version: v1.6.0
- Developer: Shene Khalil
- Geode: 6.2.0
- Geometry Dash: 2.2091 (Android 64-bit & 32-bit)

## Install on Android (Geode Launcher)

The mod file is **`shene.gd-code-plus.geode`**. Its name matches the mod ID, which is what Geode expects. It contains both the 64-bit (arm64-v8a) and 32-bit (armeabi-v7a) builds.

You need Geometry Dash 2.2091 with Geode 6.2.0 (or a compatible newer Geode) installed through Geode Launcher.

**If your phone turns the download into a `.bin` file, or the file picker won't show `.geode` files**, download `shene.gd-code-plus-geode.zip` instead. It contains only `shene.gd-code-plus.geode`. Unzip it with a file manager (tap the zip and choose Extract).

### Option 1: copy it into the mods folder

1. Get `shene.gd-code-plus.geode` onto the phone (unzip the zip if needed).
2. To find the mods folder from inside the game, open the **Geode** menu, go to **Settings**, and use **Open Mods Folder**.
3. Using a file manager, copy `shene.gd-code-plus.geode` into:

   `/storage/emulated/0/Android/media/com.geode.launcher/game/geode/mods/`

   Keep the file name exactly `shene.gd-code-plus.geode`. Don't rename it, and don't leave it inside the zip.
4. Restart Geometry Dash. GD Code+ should appear in Geode's list of installed mods.

### Option 2: install from inside Geode

1. Open the **Geode** menu in Geometry Dash and go to the installed mods list.
2. Use the **+** (install from file) button and choose `shene.gd-code-plus.geode`.
3. Restart the game when asked.

If the mod doesn't load, check Geode's installed mods list for an error message. A "made for an older/newer version of Geode" message means the installed Geode version doesn't match 6.2.0.

## Using it in Geometry Dash

1. Open **Create → My Levels**.
2. Tap the circular **+** button in the top-right corner. The button appears only on the My Levels screen.
3. In the GD Code+ popup:
   1. **Pick .GDC File**: opens the system file picker, filtered to `.gdc` / `.GDC` files. The file is loaded into the editor buffer right away, so you can place it immediately or open the Code Editor to tweak it.
   2. **Code Editor**: opens the built-in GDC+ editor. You can type lines, tap a numbered line to edit it, **Paste** a full program from the clipboard, **Copy**, load a **Template**, **Clear**, **Save .GDC** to export the editor contents to a `.GDC` file, then **Done**. No external `.GDC` file is required.
   3. **Choose a level**: use the ◀ ▶ arrows to step through your local created levels. The list also includes **+ New Level**, which creates a fresh level.
   4. **Mode**: tap the mode button to switch between
      - **Replace Level**: the editor clears the level's existing objects, applies the GDC+ header (platformer mode, colours, speed, song), then places the compiled blocks and triggers.
      - **Append to Level**: the level keeps its current objects, and the compiled GDC+ blocks and triggers are placed after them. A platformer GDC+ file still turns platformer mode on.
   5. **Place in Level**: the mod compiles the current GDC+ code (from a picked file or the Code Editor) and opens that level in Geometry Dash's editor with the objects already placed. It does not read or rewrite the level's saved data. Tap **Save** in the editor pause menu to keep the placed objects.
   6. **Log**: shows the last Place in Level steps from `last-run.log`, which is useful if something fails on Android.
4. A popup tells you how many blocks and triggers were placed. If the code has a mistake, it shows the exact GDC+ error with its line and column, and the editor is not opened.

Notes:
- A new level is created only after the code compiles, then opened in the editor with the GDC+ name, header, and objects.
- GDC+ group names are numbered from 1. Named `item` counters are also numbered from 1. In **Append** mode those group and item IDs can overlap IDs already used in the level. Use **Replace**, or give the existing objects different IDs, if that matters.
- Save your `.GDC` files somewhere the file picker can reach, such as Downloads. You can also skip files entirely and write or paste GDC+ in the **Code Editor**.
- In the Code Editor, tap **Save .GDC** to write the current code to a `.GDC` file. If the editor is empty, the mod asks you to add code first. The save picker suggests `my_level.GDC` and filters for `.gdc` / `.GDC`. After a successful save, the editor stays open so you can keep editing or place the same code.
- Code from the editor is remembered the next time you open GD Code+.
- Android (64-bit & 32-bit) is supported.

## Ready-made Android build

- `shene.gd-code-plus.geode`: built with Geode SDK 6.2.0 for GD 2.2091, with both Android ABIs inside. Download it from the [repository file](https://github.com/shenekhalil36-alt/GDC-for-geode/raw/main/shene.gd-code-plus.geode) or the [v1.6.0 release](https://github.com/shenekhalil36-alt/GDC-for-geode/releases/download/v1.6.0/shene.gd-code-plus.geode).

## Building the .geode files yourself

### Option A: GitHub Actions (builds every platform)

1. Create a GitHub repository and upload the contents of this folder (including `.github/workflows/build.yml`).
2. Push, or open the **Actions** tab and run **Build GD Code+**.
3. When it finishes, open the workflow run and download the **GD Code+ (.geode files)** artifact. It contains the Android32 and Android64 builds.

The workflow uses the official [`geode-sdk/build-geode-mod`](https://github.com/geode-sdk/build-geode-mod) action, which installs the current Geode SDK. `mod.json` targets Geode 6.2.0 / GD 2.2091.

### Option B: Geode CLI locally

1. Install the [Geode CLI](https://docs.geode-sdk.org/getting-started/) and Geode SDK 6.2.0: `geode sdk install 6.2.0`, then `geode sdk install-binaries`. Geode 6.2.0 needs Clang 19 or newer; for Android that means NDK r28 or newer.
2. From this folder run:
   - Android 64-bit: `geode build --platform android64`
   - Android 32-bit: `geode build --platform android32`
3. The result is `shene.gd-code-plus.geode` in the build folder.

## Testing the compiler

The GDC+ compiler (`src/gdc_compiler.hpp`, `src/gdc_compiler.cpp`) is plain C++17/20 with no dependencies.

```bash
g++ -std=c++20 -Isrc tests/test_compiler.cpp src/gdc_compiler.cpp src/level_pack.cpp -lz -o /tmp/test_compiler
/tmp/test_compiler
```

The tests compile the four examples from the GDC+ project (`/workspace/gdc-plus/examples`) and check that the level strings are byte-for-byte identical to the reference Python compiler `gdcplus.py`. They also cover coordinates, variables and math, loops, if/else, functions, nested groups, the original triggers, spawn chaining, header settings, GD 2.2 objects/triggers, named items, `examples/chess.GDC` compile + gzip/Base64 pack round-trip, and malformed / huge / deeply nested inputs that must not crash. Set `-DGDC_PLUS_DIR=/path/to/gdc-plus` if that project is somewhere else.

`tests/test_android_exceptions.cpp` checks that syntax errors, unknown names, `return` inside `fn`, a 50,000-object loop, and `examples/chess.GDC` compile without throwing. That matters on Android, where Geode 6.2.0's `can_catch` hook crashes on non-polymorphic C++ exceptions.

`tests/parity_fuzz.py` is a differential fuzzer. It feeds thousands of random GDC+ programs to both compilers and compares the output and the error messages.

## Files

- `mod.json`, `CMakeLists.txt`: Geode mod metadata and build setup
- `src/gdc_compiler.hpp`, `src/gdc_compiler.cpp`: the GDC+ compiler
- `src/level_pack.hpp`, `src/level_pack.cpp`: gzip + URL-safe Base64 helpers used by the compiler tests. The mod does not pack or unpack level strings.
- `src/main.cpp`: the circular **+** button on My Levels, the GD Code+ popup, the built-in Code Editor (including **Save .GDC**), and placing compiled objects in the editor
- `examples/chess.GDC`: playable platformer chess with a trigger-based bot opponent
- `examples/chess_simple.GDC`: free-move platformer chess (no rules enforced); JUMP cycles SELECT / MOVE X / MOVE Y / CAPTURE
- `examples/chess_colour.GDC`: full chess engine using direct GDC+ colours
- `examples/decorated_level.GDC`: neon night city level using the colour syntax
- `tests/`: compiler tests
- `.github/workflows/build.yml`: GitHub Actions build
- `shene.gd-code-plus.geode`: prebuilt Android package

## GDC+ language (Geometry Dash 2.2091)

Classic GDC+ still works: `block`, `spike`, `move`, `spawn`, `group`, loops, and the original triggers.

### Level header

```
level "My Level" {
    speed: 1x;
    bg: #1A120C;
    ground: #2A1C12;
    platformer: true;
    color1: #F0D9B5;
    color2: #B58863;
}
```

- `platformer: true` writes `kA22,1`, so the level uses Left / Right / Jump instead of auto-scroll.
- `two_player: true` writes `kA10,1`, which turns on Geometry Dash 2-player mode so Player 2 controls are active. It can be combined with `platformer: true`.
- `color1` … `color99` set extra colour channels. British spelling `colour1` … `colour99` works the same way.
- `blend1` … `blend99` (or `blending1` …) turn on Geometry Dash channel blending / glow for that channel.

### Visual objects

- `tile(x, y, color: 1, z_order: 1)` places object **211**, a solid colourable square.
- `color:` / `colour:` and `detail:` accept a channel number **or** a colour value. See **Colours** below.
- `text(x, y, "YOUR TURN", scale: 0.5)` places object **914**. The string is stored in key **31** as Base64 (`A` → `QQ==`).
- `obj(id, x, y, ...)` places any Geometry Dash object ID.
- `z` is Z-layer (key 24). `z_order` is Z-order (key 25).

### Camera, player, input

- `camera_static(at: 0, target: cam, time: 0)` — trigger **1914**, target group key **71**.
- `camera_zoom(at: 0, zoom: 1.15, time: 0)` — trigger **1913**, zoom key **371**.
- `hide_player(at: 0)` / `show_player(at: 0)` — triggers **1612** / **1613**.
- `event(at: 0, on: left_down, group: go)` — trigger **3604**. Event IDs: `jump_down` 69, `left_down` 71, `right_down` 73 (and the matching `*_up` release events).
- `event(..., player: 0)` filters by player with Extra ID 2 (key **525**): `0` both players (default), `1` Player 1, `2` Player 2. GD does not have separate Player 2 event IDs; the same `on:` names are used with `player: 2`.
- `touch(at: 0, group: go)` — trigger **1595**.

### Items and branching

```
item cursor;
item turn;
pickup(at: 0, item: cursor, count: 3, override: true);
instant_count(at: 0, item: cursor, target: go, count: 3, cmp: eq, activate: true);
item_edit(at: 0, item: cursor, a: cursor, b: turn, op: add);
item_compare(at: 0, a: cursor, b: turn, cmp: eq, true: yes, false: no);
```

- Named `item` declarations allocate Item IDs from 1, the same way `group` allocates Group IDs.
- `pickup` is trigger **1817** (key 80 item, 77 count, 139 override).
- `instant_count` is trigger **1811** (80 item, 51 target, 77 count, 88 `eq`/`gt`/`lt`, 56 activate).
- `item_edit` is trigger **3619**.
- `item_compare(at, a, b: 0, cmp: eq, true: 0, false: 0)` is trigger **3620**. `a` and `b` are items (or `0`). `cmp` is `eq`, `gt`, `gte`, `lt`, `lte` or `neq` (key **482**). If the comparison is true, group `true` is spawned (key **51**); otherwise group `false` is spawned (key **71**).
- `multi: true` writes Multi Trigger key **87**. Triggers inside `group { ... }` get `87,1` automatically, and spawn-targeted groups also get spawn-triggered `62,1` plus `87,1`, so state machines can run more than once.

### Collision blocks and 2-player

```
blockid hit;
blockid wall;
collision_block(2, 1, id: hit, dynamic: true);
collision_block(4, 1, id: wall);
collision(at: 0, a: hit, b: wall, target: onhit, activate: true);
collision(at: 1, a: wall, target: p1touch, player1: true);
instant_collision(at: 2, a: hit, b: wall, true: touching, false: apart);
```

- `blockid NAME;` declares a collision Block ID, allocated from 1 like items and groups. A numeric Block ID `0..9999` can be used anywhere a block id is expected.
- `collision_block(x, y, id: NAME, dynamic: false, ...)` places object **1816**. `id` writes Block ID key **80**. `dynamic: true` writes Dynamic key **94**. Usual object modifiers (`group`, `scale`, `color`, `no_touch`, ...) still work.
- `collision(at, a, b, target, activate: true, player1: false, player2: false, between_players: false, on_exit: false, group: ...)` is trigger **1815**. Keys: Block A **80**, Block B **95**, target group **51**, activate **56**, trigger on exit **93**, P1 **138**, P2 **200**, PP **201**. If `player1` or `player2` is true, `b` is optional and that player hitbox is used. `between_players: true` checks Player 1 against Player 2.
- `instant_collision(at, a, b, true: GROUP, false: GROUP, player1: false, player2: false, between_players: false)` is trigger **3609**. It checks once when spawned: `true` uses key **51**, `false` uses key **71**. The same P1/P2/PP keys apply. `b` is optional when `player1` or `player2` is true.

### Colours

Every object builder (`block`, `tile`, `text`, `spike`, `obj`, `saw`, pads, orbs, portals, coins) accepts `color:` / `colour:` and `detail:` as either a channel number or a colour value.

Colour values:

- Hex: `#RGB`, `#RGBA`, `#RRGGBB`, `#RRGGBBAA`
- Named: `red`, `green`, `blue`, `yellow`, `orange`, `purple`, `pink`, `cyan`, `white`, `black`, `gray` / `grey`, `brown`, `gold`, `lime`, `navy`, `teal`

The compiler allocates one free colour channel per unique colour (skipping channels already defined in the level header, within GD channels 1..999), writes that channel into the level colour string (`kS38`), and sets the object's colour ID. The same colour reused later keeps the same channel. `#RRGGBBAA` / `#RGBA` alpha becomes the channel opacity. Geometry Dash has no per-object opacity modifier, so use alpha hex instead of `opacity:` on an object.

```
level "Sunset" {
    bg: navy;
    ground: #1A120C;
    colour1: #F0D9B5;
    blend2: true;
}
let SKY = #4AA8FF;
tile(0, 0, color: SKY, detail: gold, blending: true);
spike(2, 0, colour: #FF2BD680);
block(3, 0, color: 1);
colour_trigger(at: 4, channel: bg, colour: orange);
pulse(at: 5, target: bg, color: lime);
```

- `color: 1` still means colour channel 1.
- `blending: true` or `glow: true` sets the GD channel blending flag so the colour glows.
- `color_trigger` / `colour_trigger` and `pulse` accept hex and named colours.
- Bad colours such as `#12` or `#GGHHII` are compile errors with line and column.

### Play chess

1. Place `examples/chess.GDC` with **Replace Level**, then tap **Save** in the editor.
2. Play the level in Platformer mode.
3. **LEFT / RIGHT** moves the gold cursor, **JUMP** selects a white piece and then plays the move.
4. The bot answers with its own trigger search: it scores captures, prefers centre squares, and only plays legal replies from the current board.

The example uses a cream/brown `tile` board, lettered pieces, a cursor, and a `YOUR TURN` / `BOT TURN` / `CHECKMATE` HUD. It stays under 8,000 objects so Geometry Dash 2.2091 on Android can load it.

`examples/chess_simple.GDC` is a smaller free-move board: pieces can go anywhere, captures hide a piece, and JUMP cycles SELECT / MOVE X / MOVE Y / CAPTURE. Restart the level to reset the board.

`examples/chess_colour.GDC` is the full legal-move engine from `examples/chess_engine_100k.GDC`, recoloured with direct hex values (`#F0D9B5` light squares, `#B58863` dark squares, and the rest of the chess palette). LEFT / RIGHT move the cursor over all 64 squares. JUMP selects a white piece, then JUMP plays the move. The bot replies as Black.

`examples/decorated_level.GDC` is a classic neon night city: coloured blocks and tiles, glow/blending, colour triggers, pulses, and a playable spike/jump path to the finish.
