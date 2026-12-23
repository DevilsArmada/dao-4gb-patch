# Dragon Age: Origins 4GB Patch (Steam)

An unofficial community patch that helps reduce random crashes to desktop in **Dragon Age: Origins – Ultimate Edition** on Steam. It lets the game use 4 GB of memory instead of 2 GB (Large Address Aware), without permanently changing your game's program file.

## How to use it

1. Back up your saves: copy the folder `Documents\BioWare\Dragon Age` somewhere safe.
2. Download the zip from the **Releases** page and extract **all** of it to a normal folder, such as your Desktop.
3. Start Steam and sign in.
4. Double-click **`DAO-4GB-Patch.exe`**. It finds the game, sets everything up and starts it.
5. The first time, it asks if you want a **borderless window**. Choose Yes if you often switch to other windows with Alt+Tab.

Start the game this way every time. Pressing Play in Steam starts it without the 4 GB fix. Leave the small patch window open while you play; it closes by itself.

## Requirements

- Your own copy of Dragon Age: Origins – Ultimate Edition on Steam. No game files are included.
- 64-bit Windows 10 or later
- A graphics card and driver that support Vulkan 1.3

GOG, EA app and disc versions are not supported.

## Graphics settings

The first time it runs, the patch sets the game to your main monitor's resolution. It does this once. After that, whatever you choose in the game's Options menu is kept. If the game is set to windowed mode, the patch leaves the resolution alone unless you turn on borderless.

### Borderless window (optional)

The game fills your main monitor with no window outline, and stays visible when you Alt+Tab instead of minimizing. To turn it on or off, use the tick box in the patch window. The change applies the next time you start the game.

- Keep the patch window open. It minimizes itself, and it removes the outline again if the game brings it back.
- The mouse can move freely to your other monitors. If it slips off the game while you play, tick **Keep mouse on the game screen** in the patch window. Alt+Tab still frees it.
- The game's gamma slider only works in full screen.
- If you pick a resolution lower than your monitor's, the game becomes a smaller picture in the middle of the screen. To fill the screen at a lower resolution, use full screen instead.
- On a brand new install, start the game once first. Borderless works from the second start.

## What it changes

| Where | Change |
|---|---|
| Game's `bin_ship` folder | Adds `d3d9.dll` (DXVK) and `dxvk.conf`. If a `d3d9.dll` is already there, neither file is added |
| Game's `bin_ship` folder | Adds a temporary `DAOrigins_laa.exe` while you play, then deletes it |
| `Documents\BioWare\Dragon Age\Settings` | Sets the resolution once, and switches between windowed and full screen if you turn borderless on or off. Remembers your choice in `dao-4gb-patch.ini`. Keeps a copy of your old settings as `DragonAge.ini.before-4gb-patch` |

`DAOrigins.exe` itself is not modified. Steam still has to be running and signed in to an account that can play the game.

## How to remove it

1. Close the game.
2. In Steam, right-click the game, then **Manage > Browse local files**, and open `bin_ship`.
3. Delete `d3d9.dll`, `dxvk.conf`, and `DAOrigins_laa.exe` if it is there. Do not delete `DAOrigins.exe`. If you had your own `d3d9.dll` before using this patch, keep it.
4. Delete the patch folder.

To get your old settings back, delete `DragonAge.ini` in the settings folder and rename `DragonAge.ini.before-4gb-patch` to `DragonAge.ini`.

## What was tested

**Player report:** one player whose game used to crash after about 10 minutes has since played for multiple hours in one night with the patch.

**Our own tests:**

One PC: Windows 10, Intel i7-8700, RTX 2080 SUPER, Steam version 1.05.

- 19 minutes at 3440x1440 with the highest detail settings, loading areas from five origin stories about 15 times. No crash.
- During the last part, almost all of the normal 2 GB was deliberately blocked. The game kept running using the extra memory.
- About 1,970 MB of memory space was still free at the lowest point. Without the patch, a separate 31-minute run on the same PC dropped to 24 MB.

Borderless window (added in 1.1.0) had a short check on the same PC, with two monitors: loading a save, switching windows, changing resolution, and turning it off again all worked. Display scaling above 100% has not been tested.

The unpatched game did not crash during our own test, so we have not proved that this stops every crash. Apart from the player report above, long sessions have not been tested. Denerim, Ostagar, Awakening, other mods, Windows 11, and AMD or Intel graphics have not been tested.

## If something goes wrong

- **"Steam is not running":** start Steam, sign in, and try again.
- **Slow first start:** Steam or the game's own setup may ask for Windows permission first.
- **Black screen or graphics errors:** update your graphics driver. If that doesn't help, delete `d3d9.dll` and `dxvk.conf` from `bin_ship`, and also from the patch folder so they are not added again.
- **Antivirus warning:** the patch is unsigned and changes the game's memory as it starts, which some antivirus programs flag. The full source is here, and checksums are on the Releases page. If you are not comfortable with it, don't run it.

## How it works

The launcher makes a temporary copy of the game's program with the Large Address Aware setting on. It starts that copy under Steam and presents the original file details to Steam's launch check, then deletes the copy when you quit. It does not provide access to a game you don't own.

[DXVK](https://github.com/doitsujin/dxvk) runs the game's DirectX 9 graphics through Vulkan, which left larger unbroken pieces of memory in our tests.

To build it yourself, run `build\compile.bat` with Visual Studio 2022 and the C++ tools installed.

## Disclaimer

**Use at your own risk.** This software is provided "as is", without warranty of any kind. The authors are not liable for any damage or loss, including crashes, lost saves, or problems with your game, computer or accounts. See [LICENSE](LICENSE).

This is a free, unofficial fan project. It is not affiliated with, endorsed by or supported by BioWare, Electronic Arts or Valve. Dragon Age is a trademark of its owner, and the name is used only to say which game this patch is for.

## Credits

- [FEAR2VR](https://github.com/praydog/FEAR2VR) by praydog (MIT): the launch technique this is based on
- [DXVK](https://github.com/doitsujin/dxvk) by Philip Rebohle and contributors (zlib)

Full licence texts are in [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES).
