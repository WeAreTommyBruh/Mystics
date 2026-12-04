# Making mods for Mystics

Mods can replace textures with PNGs or write game data to emulated EE RAM. Each player builds Mystics from their own USA disc image (SLUS-20414).

## Install and enable a mod

Create a folder for the mod under `userdata/mods/` next to the game executable. Folder names can use letters, numbers, underscores, and hyphens.

```text
userdata/
  mods/
    enabled.txt
    menu-art/
      textures_index.tsv
      images/
        menu.png
    gameplay-tweak/
      patches.txt
```

List the folder names you want to enable in `userdata/mods/enabled.txt`, one per line. A `#` starts a comment.

```text
menu-art
gameplay-tweak
```

Restart Mystics after changing the list or editing a mod. The first mod in the list has priority. For textures, the loader checks enabled mods before the legacy pack in `userdata/textures/`. For data patches applied at the same time, a higher-priority mod writes last. Put a more specific mod above a general one if they overlap.

Remove a line and restart to disable one mod. Start the standalone game with `--no-mods` to skip this list for one launch. The startup log under `userdata/logs/` records enabled mods and patch errors.

## Make a texture mod

1. Use a GPU renderer. Start Mystics with `PS2_TEX_DUMP` pointing to an empty directory, then visit the menu or area whose textures you want to change.

   Linux

   ```sh
   PS2_TEX_DUMP=texture-dump ./Legaia2
   ```

   Windows PowerShell

   ```powershell
   $env:PS2_TEX_DUMP = "texture-dump"
   .\Legaia2.exe
   Remove-Item Env:PS2_TEX_DUMP
   ```

2. Close the game and open the dump's `textures_index.tsv`. Find the texture by inspecting its PNG. A PNG can be a sheet of several icons or text glyphs, so keep its layout and transparency when drawing your replacement.
3. Put your replacement PNG in your mod folder. Keep the original dimensions or scale both axes by the same factor of 2, 4, or 8.
4. Copy just the matching index row to your mod's `textures_index.tsv`. Keep the original texture key, width, and height. Set the timestamp and file size to zero and change the last column to the path of your replacement inside the mod folder. Separate the six fields with tabs.

   ```text
   # key_hex	width	height	mtime_ns	size_bytes	rel_path
   YOUR_TEXTURE_KEY	256	128	0	0	images/menu.png
   ```

   Replace the example key and dimensions with the values from your dump. Paths are relative to the index. Use forward slashes on both platforms.

5. Enable the folder, restart, and revisit the same area. Texture mods load from the enabled list independently of the **HD textures** option, which still controls the legacy pack.

An existing PCSX2 pack can be converted with `port/map-textures.py` and the matching original texture dumps. See [HD texture packs](../README.md#hd-texture-packs).

## Make an EE data patch

Create `patches.txt` in your mod folder. Each data line has four space-separated fields.

| Field | Accepted values |
| --- | --- |
| Timing | `boot` runs once before the game starts. `frame` runs on every vertical blank. |
| Address | A hexadecimal physical EE RAM address from `00000000` through `01FFFFFF`. Use an address aligned to the write size. |
| Width | `1`, `2`, `4`, or `8` bytes in decimal. |
| Value | Hexadecimal data that fits the write size. |

Use `#` for full-line or inline comments. For example, the form for writing a one-byte value of `01` each frame is `frame ADDRESS 1 01`. Replace `ADDRESS` with the verified address of a game data field for the USA build. Stock PCSX2 patch files use a different format. Writes to translated executable instructions do not replace the compiled code.

Test data patches with a copy of your memory card. A mod can change state the game later saves. If a patch line is invalid, Mystics skips that mod and logs the file and line number.

## Share a mod

Package your mod folder with the index and your original replacement art, your patch file, and a short description of the supported game version and installation steps. Share only files you have permission to distribute. Leave the game disc, extracted originals, generated game code, executables, memory cards, and save states out of the package.
