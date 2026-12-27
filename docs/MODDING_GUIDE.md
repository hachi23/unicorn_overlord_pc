# Android mods · Experimental

[Android setup](ANDROID_EXPERIMENTAL.md) · [PC authoring guide](https://github.com/hachi23/unicorn_overlord_pc/blob/main/docs/MODDING_GUIDE.md)

The APK has two independent mod paths. Mission mods change a verified set of gameplay records. PC data packs replace game archives. PC gameplay JSON, XML patches and native environment settings do not run in this APK.

## Mission mods

On the native renderer with **CUSA36381 01.04**, the loader translates two specific releases. Choose one at a time. Both change overlapping tables. The loader checks the patch and the original game records before changing the in-memory game image. It leaves the installed game files untouched.

| Mod release | Translated data writes | Coverage |
|---|---:|---|
| [True Overlord 1.1.2](https://gamebanana.com/mods/725798) | 1,850 | Equipment, gear defaults, squads, class skills and skill conditions |
| [Smart Enemies 2 (261103)](https://gamebanana.com/mods/718970) | 6,888 | Squads, tactics presets, class skills and skill conditions |

Both releases also include six instructions for accessory placement. The port implements their effect in the game’s unit initializer. A specified accessory replaces the default in its assigned slot. Empty slots retain their defaults. The weapon slot is unchanged. The counts exclude those instructions and 30 Smart Enemies padding words that overlap PC name pointers.

**Experimental pre29.** Use the original Smart Enemies ZIP or extract the True Overlord RAR. On the verified game screen open **Mods → Mission mod → Choose file** and select the ZIP or the original `exefs/main.pchtxt`. If the picker hides the extension, append `.txt` to the filename without editing the contents. Tap **Build ARM64 code on this phone** once for fixed accessory placement. Switching between these two mods reuses that build. **Mission mod → Disable** restores the original build if it already exists.

Keep a backup of your saves. Check a fresh mission because existing saves can contain previously created units. Modified files, other releases and HK 1.05 are outside the verified mission patch list.

## Moving Switch data mods from PC to Android

Use the PC loader to merge your enabled data mods in load order, including loose scripts, converted textures and translations. Use the same game version on both devices. Disable executable patches and gameplay hooks for this export.

```sh
python3 scripts/mods.py path/to/CUSA36381 --mods-dir data/mods --config data/mods.json --out out --android-pack my-mods.uomod
```

Copy the resulting private pack to the phone and open **Mods → Import PC data pack**. Android reconstructs changed archives from the installed game and the pack, checks their SHA-256 digests, then switches to the new files. Allow enough space for a copy of each changed archive during import. **Disable data pack** removes these copies. If the marker is damaged or the overlay belongs to another game folder, the launcher uses the verified game. Choose **Remove inactive data pack** to reclaim space. A mission mod and a data pack can be active together.

The pack may contain game data. Keep it private. The importer accepts the PC loader's merged CPK output. It does not run arbitrary Switch instructions or select a new in-game language. Some Switch textures lack a compatible PS4 template and are skipped during conversion.
