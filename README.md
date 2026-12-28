# GD Code+

## Download

Get **`shene.gd-code-plus.geode`** (v1.0.0) and install it in Geode:

- [Download from this repository](https://github.com/shenekhalil36-alt/GDC-for-geode/raw/main/shene.gd-code-plus.geode)
- [Download from the v1.0.0 release](https://github.com/shenekhalil36-alt/GDC-for-geode/releases/download/v1.0.0/shene.gd-code-plus.geode)

**GD Code+** is Shene Khalil's Geode mod for Geometry Dash. It adds a **GD Code+** button to your created levels. From there you can pick a `.GDC` file or write GDC+ in the built-in **Code Editor** (Shene's coding language for GD levels and triggers), choose a level, and the mod converts the code into real Geometry Dash blocks and triggers.

- Mod ID: `shene.gd-code-plus`
- Version: v1.0.0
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

1. Open **Create → My Levels**, or open one of your levels so you are on its **Edit** screen.
2. Tap the **GD Code+** button in the top-right corner.
3. In the GD Code+ popup:
   1. **Pick .GDC File**: opens the system file picker, filtered to `.gdc` / `.GDC` files. The file is loaded into the editor buffer right away, so you can convert immediately or open the Code Editor to tweak it.
   2. **Code Editor**: opens the built-in GDC+ editor. You can type lines, tap a numbered line to edit it, **Paste** a full program from the clipboard, **Copy**, load a **Template**, **Clear**, **Save .GDC** to export the editor contents to a `.GDC` file, then **Done**. No external `.GDC` file is required.
   3. **Choose a level**: use the ◀ ▶ arrows to step through your local created levels. The list also includes **+ New Level**, which creates a fresh level. If you opened the popup from a level's Edit screen, that level is already selected.
   4. **Mode**: tap the mode button to switch between
      - **Replace Level**: the level becomes the compiled GDC+ level, including the GDC+ header (background/ground colours, speed, song).
      - **Append to Level**: the level keeps its current header and objects, and the compiled GDC+ blocks and triggers are added after them.
   5. **Convert & Export**: the mod compiles the current GDC+ code (from a picked file or the Code Editor) with the built-in GDC+ compiler, writes the result into the level, and updates the level's object count.
4. A popup tells you how many blocks and triggers were written or added. If the code has a mistake, it shows the exact GDC+ error with its line and column, and the level is not changed.

Notes:
- A new level always receives the full compiled GDC+ level, including its header.
- GDC+ group names are numbered from 1. In **Append** mode those group IDs can overlap groups already used in the level. Use **Replace**, or give the existing objects different group IDs, if that matters.
- Save your `.GDC` files somewhere the file picker can reach, such as Downloads. You can also skip files entirely and write or paste GDC+ in the **Code Editor**.
- In the Code Editor, tap **Save .GDC** to write the current code to a `.GDC` file. If the editor is empty, the mod asks you to add code first. The save picker suggests `my_level.GDC` and filters for `.gdc` / `.GDC`. After a successful save, the editor stays open so you can keep editing or convert the same code.
- Code from the editor is remembered the next time you open GD Code+.
- Android (64-bit & 32-bit) is supported.

## Ready-made Android build

- `shene.gd-code-plus.geode`: built with Geode SDK 6.2.0 for GD 2.2091, with both Android ABIs inside. Download it from the [repository file](https://github.com/shenekhalil36-alt/GDC-for-geode/raw/main/shene.gd-code-plus.geode) or the [v1.0.0 release](https://github.com/shenekhalil36-alt/GDC-for-geode/releases/download/v1.0.0/shene.gd-code-plus.geode).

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
g++ -std=c++20 -Isrc tests/test_compiler.cpp src/gdc_compiler.cpp -o /tmp/test_compiler
/tmp/test_compiler
```

The tests compile the four examples from the GDC+ project (`/workspace/gdc-plus/examples`) and check that the level strings are byte-for-byte identical to the reference Python compiler `gdcplus.py`. They also cover coordinates, variables and math, loops, if/else, functions, nested groups, all 9 triggers, spawn chaining, header settings and error line/column reporting. Set `-DGDC_PLUS_DIR=/path/to/gdc-plus` if that project is somewhere else.

`tests/parity_fuzz.py` is a differential fuzzer. It feeds thousands of random GDC+ programs to both compilers and compares the output and the error messages.

## Files

- `mod.json`, `CMakeLists.txt`: Geode mod metadata and build setup
- `src/gdc_compiler.hpp`, `src/gdc_compiler.cpp`: the GDC+ compiler
- `src/main.cpp`: the buttons, the GD Code+ popup, the built-in Code Editor (including **Save .GDC**), and writing the compiled level
- `tests/`: compiler tests
- `.github/workflows/build.yml`: GitHub Actions build
- `shene.gd-code-plus.geode`: prebuilt Android package
