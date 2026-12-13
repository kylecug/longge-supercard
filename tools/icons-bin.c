// Host tool: writes the menu icon tiles (src/res/icons.h) as a raw binary, bundled as an asset
// (ICON) so the 6KB of tiles do not take EWRAM.
#include <stdio.h>
#include <stdint.h>
#include "../src/res/icons.h"
int main(int argc, char **argv) {
  if (argc < 2) return 1;
  FILE *f = fopen(argv[1], "wb");
  if (!f) return 1;
  fwrite(icons_img, 1, sizeof(icons_img), f);
  fclose(f);
  (void)icons_pal;
  return 0;
}
