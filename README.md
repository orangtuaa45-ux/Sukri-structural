# BE-Structural

Litematica-style schematic mod for Minecraft Bedrock Edition on Android (LeviLaunchroid).

**Author:** King_sukri  
**Based on:** BE-Matica (open source)

## Features
- Load `.mcstructure` and `.litematic` files
- Ghost outline with real block textures + adjustable opacity
- Easy Place — tap near a ghost block to auto-place on the right face
- Auto-select: moves blocks from inventory to hotbar automatically
- Materials panel showing what blocks you still need

## Build
```bash
export NDK=~/android-ndk-r28c
bash scripts/build.sh
# Output: release/BE-Structural.levipack
```

## Install
1. Transfer `BE-Structural.levipack` to Android
2. LeviLauncher → Package Management → Import
3. Enable mod, launch Minecraft

## License
See LICENSE.
