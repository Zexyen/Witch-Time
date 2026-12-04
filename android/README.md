# Witch Time for Android

In progress: on an AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) the game reaches its title and first menus, with
sound, at 1280x720 and a steady 30 fps. Nothing past them has been played yet. AArch64 (arm64-v8a), Android 10 or newer, a GPU with
Vulkan 1.1 (the Adreno 740 is the only one tried).

The app (`WitchTime-<version>-android.apk`) holds the runtime and the libraries it uses, nothing from the game. You give
it your own dump of the game on the phone, and it makes the game ready itself at its first start. A phone's processor is
the console's (AArch64), so the game's own code runs there as it is: nothing is translated or compiled, and no PC is
needed (see "The game's code" below).

1. Install the app and start it once. It asks for your dump and names the two folders it looks in:
   - `Android/data/com.zexyen.witchtime/files/dump` on the phone's shared storage (reachable from a PC over USB), or
   - `WitchTime/` at the top of the shared storage, after you allow the app to read it (the button on that screen).
2. Put the dump there: a folder with `exefs/` and `romfs/`, or the game's `.nsp` / `.xci` files (the update too) with your
   `prod.keys` beside them. The game's data needs about 15 GB free; a `romfs/` folder is moved, not copied, and files
   are extracted from an `.nsp` / `.xci`, which you can delete afterwards.
3. Start the app again. It places the game's files in its folder (`targets/`), writes the tables the game runs with
   (`build/game.tbl`, about 20 seconds on an AYN Thor) and starts the game. The first start of the game prepares its
   shaders behind a progress screen, several minutes on the Thor; they are kept for the next starts.

The runtime's log is `build/run/witch-time-game.log` in the app's folder, saves go to `build/userdata`. After an update of
the app the tables are made again by themselves (a few seconds); the game's files are not touched.

A PC with Witch Time set up can also lay the same folder out, with the game's data hard-linked instead of copied:
`build/wtbuild android` writes `build/android-export/` (`--out <folder>` for another place), whose `files/` goes to
`Android/data/com.zexyen.witchtime/files`; `--adb` copies it to a phone on USB.

`config/env.txt` (optional, `KEY=value` lines) sets environment variables for the runtime, as a shell does on a PC: the
`WT_*` test switches. Copying with `adb push`: it cannot make folders inside the app's folder, so make them with
`adb shell mkdir -p` first.

## The game's code

On a PC the game's code is translated to C and compiled for the PC's processor. On Android nothing is translated: the runtime
maps the game's `main` and `sdk` where the console does and runs them (`runtime/native.c`; the approach is
[nxnative](https://github.com/seedds/nxnative)'s, which runs Switch games on Apple chips). What it changes in the mapped code:

- reads of the thread pointer (a register Android's own C library uses) read the game's instead;
- exclusive loads and stores get acquire / release ordering, which a newer processor than the console's needs;
- the port's own changes to the game (the host functions that replace some of the game's, the frame-rate and screen-size
  sites, the Options rows), which `wtbuild` writes as lines of `build/game.tbl` and the runtime applies when the game starts;
- calls out of the game's code (the SDK's functions) enter the runtime, which is the same as on a PC; the few SDK
  functions the port runs from your `sdk` run in place too.

`build/game.tbl` also holds what the runtime needs to know of your dump (offsets, the SDK's fixed answers); the app makes
it with the `wtbuild` it carries (`wtbuild phone`, `tools/wtbuild/src/android.rs`). The app's own game library
(`libgame.so`) holds none of it.

A game library built on a PC the PC's way still works: `wtbuild compile --target android`, then `wtbuild link --target
android` (translated code, about 100 MB, a long compile; it needs `WitchTime-<version>-android-prebuilt.zip` unpacked into
the Witch Time folder). The app uses `build/game.so` in its folder instead of its own when it is there.

## Controls

A controller works as on a PC: one paired over Bluetooth or USB, or a handheld's built-in controller. Without one the
app shows touch controls over the game: a stick where the left thumb lands, a drag on the right half for the camera, and
the Switch's buttons where a Switch has them (RS is the right stick press, lock-on). `touch_controls` in
`config/controllers.ini` decides: `auto` (the default) shows them only while no controller is connected and hides them
when one connects, `on` always, `off` never. The app reads it when it comes back to the front. The touch controls are a
controller of their own to the game ("Witch Time touch controls"), so `controllers.ini` can remap them like any pad.

Uninstalling asks whether to keep the app's data: keep it, or the folder above, with the game data, is deleted.

## Screens of other shapes

The game takes the screen's shape when it starts: a 20:9 phone or a foldable's cover screen shows more at the sides, a
foldable's inner screen more above and below, with health, gauges and score at the screen's corners (Options, PC Settings,
HUD Layout: Centered keeps them in a 16:9 area). The shape is read once: after folding or unfolding the game goes on in the
old shape with black bars until it is started again. The touch controls stay clear of a camera cutout and get smaller on a
screen shorter than 400 dp or narrower than 700 dp.

## Performance

The threads that make a frame (the game's own, the render thread, the refresh clock) run on every core but the slowest
class, and Windows thread priorities are nice values (`WT_PCORES=0`: left to the system). On the Thor in a Shibuya fight at
720p that took the 1 % lows from about 44 to 47-48 fps and the CPU time per frame from 26.7 to 24.5 ms. The app is
`profileable`, so `simpleperf record --app com.zexyen.witchtime` works on the release build.

## The GPU driver

On an Adreno GPU the app runs on the Mesa Turnip driver it carries, not the phone's. On the Adreno 740 of the AYN Thor the stock
driver hands some fragment stages wrong inputs from their vertex stages, and most of the world goes missing in a fight (the same
scene is whole on Turnip). Set `gpu_driver = system` in `config/graphics.ini` to use the phone's driver. If Turnip does not reach
its first frames, the next start uses the phone's driver by itself.

The Turnip build has only been tested on the Thor, where it is slower than the stock driver: the GPU stays at the bottom of its clock
range, 401 MHz. The title runs at about 24 fps and a fight's opening at about 20-22. The Thor's performance modes in its system
settings raise that floor, at the cost of heat and battery: 27 fps in the fight at 550 MHz, 29-32 at 615 MHz (the title 30).

## Building the app

```
SDL_TAG=... FFMPEG_TAG=... GLSLANG_TAG=... VULKAN_HEADERS_TAG=... OPUS_TAG=... \
TURNIP_TAG=... TURNIP_ZIP=... TURNIP_SHA256=... ADRENOTOOLS_COMMIT=... android/build_deps.sh <ndk r29> <deps>
LLVM_ROOT=<ndk>/toolchains/llvm/prebuilt/linux-x86_64 CPATH=... WTBUILD_GLSLANG_LIBS=... \
    build/wtbuild runtime --target android --out prebuilt-android
gradle -p android assembleRelease -Pwitchtime.deps=<deps> -Pwitchtime.prebuilt=$PWD/prebuilt-android
```

The tags, `CPATH` and `WTBUILD_GLSLANG_LIBS` are those of job `android` in `.github/workflows/release.yml`, which is the
reference. The runtime build needs SDL3, FFmpeg and libopus copied into `prebuilt-android/` first. The APK is signed with the
debug key for now, so a newer build may need the old one uninstalled first (keep the data when asked).

`SetupActivity.java` is the first screen (the dump, `wtbuild phone`). `WitchTimeActivity.java` is SDL's activity, which
loads `libSDL3.so`, then the game library, then `libwitchtime.so`, whose
`SDL_main` (`runtime/wt_main.c`) sets up the paths and runs the game. `TouchControls.java` is the touch layer (dusklight's
touch controls were the reference); it registers with SDL through `org/libsdl/app/TouchPadBridge.java`, since SDL's
controller natives are package-private.
