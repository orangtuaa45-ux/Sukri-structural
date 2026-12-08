
// BE-Structural Offset Finder for MCBE 1.26.66
// Run: frida -U -n com.mojang.minecraftpe -s find_atlas_offset.js
'use strict';

const TAG = '[BE-Structural]';
const SIG_RENDER_LEVEL = 'FF 83 07 D1 EE AB 00 FD ED 33 16 6D EB 2B 17 6D E9 23 18 6D FD 7B 19 A9';

function scanPattern(pattern) {
  const ranges = Process.enumerateRangesSync({ protection: 'r-x', coalesce: true });
  for (const range of ranges) {
    if (range.size < 0x1000) continue;
    try {
      const m = Memory.scanSync(range.base, range.size, pattern);
      if (m.length > 0) return m[0].address;
    } catch(e) {}
  }
  return null;
}

const renderLevelAddr = scanPattern(SIG_RENDER_LEVEL);
if (!renderLevelAddr) {
  console.log(TAG + ' RenderLevel not found yet, try after game loads world');
} else {
  console.log(TAG + ' RenderLevel @ ' + renderLevelAddr);
  Interceptor.attach(renderLevelAddr, {
    onEnter(args) {
      const lr = args[0];
      console.log(TAG + ' LevelRenderer* = ' + lr);
      for (let off = 0x80; off <= 0x500; off += 8) {
        try {
          const ptr = lr.add(off).readPointer();
          if (ptr.isNull()) continue;
          const w0 = ptr.readPointer();
          if (w0.isNull()) continue;
          try {
            const namePtr = ptr.add(0x28).readPointer();
            if (!namePtr.isNull()) {
              const name = namePtr.readCString(32);
              if (name && name.includes('terrain')) {
                console.log(TAG + ' ATLAS @ LevelRenderer+0x' + off.toString(16) + ' name="' + name + '"');
              }
            }
          } catch(e2) {}
        } catch(e) {}
      }
      Interceptor.detachAll();
    }
  });
  console.log(TAG + ' Waiting for render frame...');
}
