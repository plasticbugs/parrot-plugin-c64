Changes since 0.1.5:

- Disks. Open a `.d64` (or a `.zip` with one in it) and its first program loads and starts by itself, in a second or two.
- Hold both fire buttons and press 0 (L, R and ZR on a USB pad, Ctrl+F9 on a keyboard) for the disk page. It changes to the game's disk 2 while you play, and lists the disk's programs so you can start another one.
- Disks are only read. A game can't save to them.
- Some games run a fast loader or copy protection inside the disk drive. Those don't work, and the screen says so.
- The C64's ROMs in `/BIOS` can have any name, C64_Kernel.bin with an e too. The plugin knows them by what is in them.
- When a ROM is missing or is the wrong file, the screen says which one and why.

Source: https://github.com/plasticbugs/parrot-plugin-c64/tree/v0.1.6
