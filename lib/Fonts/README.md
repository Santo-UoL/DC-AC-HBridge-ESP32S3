# Fonts

`FreeSans*.h` are copied from the Adafruit GFX Library 1.12.6 (`Fonts/`, BSD licence, glyphs from
GNU FreeFont). The only change is that the `#include <Adafruit_GFX.h>` line was removed: the
`GFXfont` / `GFXglyph` types come from Arduino_GFX's `gfxfont.h`, which is the same file with the
same include guard. Include these headers only after `Arduino_GFX_Library.h`.
