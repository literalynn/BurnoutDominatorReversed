# Mods

Each folder here is a mod. The launcher's *Mods* page lists them, turns them on and off, and can download some. A change applies the next time the game starts.

A mod holds:

- **Textures**, as `.dds` files named the way PCSX2 names its replacement textures (`2f0c...-8a51...-00005dd3.dds`), anywhere in its folder. A texture pack made for PCSX2 whose images are `.dds` files works as it is: put its folder here.
- `mod.json`, if you like, for the launcher's list: `{"name": "My mod", "author": "Me", "description": "What it changes."}`. Without it, the folder's name is shown.

A mod is off while its folder has a file named `off`. When two mods replace the same texture, the last one in alphabetical order is used.

In the portable installation, this folder is `mods` next to `BurnoutDominator.exe`.
