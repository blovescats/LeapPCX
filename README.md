# LeapPCX - Broken (for now) Leapster emulation attempt
Around late-March 2026, I tried to vibe-code a standalone emulator that would boot LeapFrog Leapster games on a PC, heavily relying on [the toadster172 MAME fork](https://github.com/toadster172/mame/tree/leapster) (which is the only thing that can run Leapster games on PC as of 2026) as a reference. At the time, I had no idea what I was getting into, and I have decided to give up around August as I have issues to fix but I can't figure out how to make the trace starting point consistent between MAME and LeapPCX (and even if I did, I would be staring into WinMerge and hoping that something becomes clear). This GitHub repo is just so other people can work on my now abandoned codebase and fix both copyToScreen and carts not booting, as I have described in the document mentioned below. I highly doubt anyone will be willing to work on my codebase, but if someone fixes those 2 issues, then I will pick LeapPCX back up to implement sound, a better UI, etc.

Check `my-findings-and-info.md` for info on the current state of the emulator / what it can run, hardware specs of the Leapster, and useful info for whoever ends up fixing this code. `windows-code-compiling-guide.md` contains instructions on how to build the Windows version (which will run on WinXP SP1+, even though at this time LeapPCX will never run at full speed on any desktop CPU as of 2026 until I implement ARCompact JIT).

## Controls
Eventually I will implement remapping, and I already built the code in a way that a remapping option should become easy to implement, but for now you will have to deal with the following: I chose the 123/WASD/KL layout just because I like to layout control mappings in the approximate layout of the original console, while I also made sure to also have the arrow keys/ZX/shift/ctrl/alt because that would be the mapping layout you see as default on almost all emulators.
| Leapster button | Mapped keyboard keys |
| --------------- | -------------------- |
| D-Pad           | WASD or arrow keys   |
| A               | X or L               |
| B               | Z or K               |
| Home            | Ctrl or 1            |
| Hint            | Shift or 2           |
| Pause           | Pause/Break or 3     |

## Contact
If you need assistance from the me, feel free to either ping with `@brandontechnerd` in the LFHacks `#emulation-projects` channel; DM me on Discord with that same @, DM Reddit `u/fjfjgbjtjguf`, or submit an issue here.
