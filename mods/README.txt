Super Mario Bros. (SDL2) - PNG Mod Packs
========================================
Toggle live in-game: F3 (next pack) / Shift+F3 (previous pack)
Or start directly:     mario_sdl2.exe --mod hd_smooth_2x

Included packs:
  template_1x   - Exact original 128x128 RGBA sheets (use as a drawing template)
  hd_smooth_2x  - Sample 256x256 (2x HD) pack generated with Scale2x + shading

Create your own pack:
  1. Copy mods/template_1x to mods/my_pack
  2. Edit any PNG (16x16 grid of tiles, 256 tiles total):
       128x128 = 1x (8x8 px/tile)
       256x256 = 2x HD (16x16 px/tile)
       512x512 = 4x HD (32x32 px/tile)
  3. Lookup priority (most specific first):
       <theme>/<bg|spr>_p<0..3>.png
       <theme>/<bg|spr>.png
       <bg|spr>_p<0..3>.png
       <bg|spr>.png
     Missing files fall back cleanly to the original CHR tiles.
