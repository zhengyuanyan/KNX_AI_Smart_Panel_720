KNX Smart Panel 720 font resources

Directory layout of the internal resource image ("littlefs" partition):
  /fonts/ui_font_16.bin   LVGL binary font, 16 px, 2 bpp, 1,397,504 bytes
  /fonts/ui_font_20.bin   LVGL binary font, 20 px, 4 bpp, 3,476,216 bytes
  /fonts/ui_font_28.bin   LVGL binary font, 28 px, 2 bpp, 3,160,496 bytes
  /audio/tone.wav         Bluetooth notification tone (WAV, 44.1 kHz, 16-bit,
                          mono, 63,548 bytes, ~0.72 s). It is copied to the
                          external W25Q128 LittleFS volume as /audio/tone.wav
                          on first use (and re-copied whenever this file
                          differs), and played once per A2DP connection by
                          ESP32P4/components/bt_audio/tone.c. Drop a different
                          44.1 kHz 16-bit mono/stereo WAV here, rebuild this
                          image and reflash to change the sound; without any
                          tone file the built-in melody from melody.c is used.
  /audio/touch_click.wav  Touch sound of the panel speaker (WAV, 44.1 kHz,
                          16-bit, stereo, 17,684 bytes, 100 ms). Copied to the
                          external W25Q128 LittleFS volume as
                          /audio/touch_click.wav at boot and played by
                          ESP32P4/components/touch_sound on every touch, with
                          the TC8002D amplifier keyed on only while it sounds.
                          Drop a different 44.1 kHz 16-bit mono/stereo WAV here,
                          rebuild this image and reflash to change the click.
  /weather/weather_*.json Lottie animations of the home page weather card
                          (8 files, 2.4 - 9.6 KB each: sunny, partly_cloudy,
                          cloudy, rainy, snowy, thunderstorm, foggy, windy;
                          96x96, 30 fps, 60 frames = 2 s loop). They are copied
                          to the external W25Q128 LittleFS volume as
                          /weather/weather_*.json at boot (same size + CRC32
                          manifest scheme as the fonts, one manifest per
                          directory) and played by gui/ui_widgets/ui_lottie.c
                          (ThorVG) at 12 fps. Rebuild this image and reflash to
                          change or add an animation; the firmware only looks
                          up the eight names above.

Character coverage of all three files (23,205 code points each, RLE compressed,
no kerning, generated from Noto Sans SC Regular plus one glyph from DejaVu Sans):
  0x0020-0x007E  ASCII
  0x00A0-0x02FF  Latin-1, Latin Extended-A/B, IPA, spacing modifiers
  0x0370-0x04FF  Greek, Cyrillic
  0x2000-0x206F  General punctuation (dashes, quotes, ellipsis, ...)
  0x20A0-0x20CF  Currency symbols
  0x2100-0x214F  Letterlike symbols (degree sign variants, numero sign, ...)
  0x2150-0x218F  Number forms
  0x2190-0x21FF  Arrows
  0x2200-0x22FF  Mathematical operators
  0x2300-0x23FF  Miscellaneous technical
  0x2460-0x24FF  Enclosed alphanumerics
  0x2500-0x259F  Box drawing, block elements
  0x25A0-0x25FF  Geometric shapes
  0x2600-0x27BF  Miscellaneous symbols, dingbats
  0x3000-0x303F  CJK symbols and punctuation
  0x3040-0x312F  Hiragana, Katakana, Bopomofo
  0x3200-0x33FF  Enclosed CJK letters/months, CJK compatibility
  0x4E00-0x9FEF  CJK Unified Ideographs
  0xF900-0xFAFF  CJK Compatibility Ideographs
  0xFE30-0xFE6F  CJK compatibility forms, small form variants
  0xFF00-0xFFEF  Halfwidth and fullwidth forms

  GB2312  : 7540 / 7540 characters present (100 %)
  GBK     : 21791 / 21791 characters present (100 %)
  Rare CJK Unified ideographs U+9FF0..U+9FFF (16 code points, not part of
  GB2312/GBK) are absent because Noto Sans SC has no glyphs for them; any
  missing character falls back to the built-in LVGL font/placeholder, so a
  different string never requires re-flashing a font.

Storage: the three font files use 8,034,216 bytes of the 16 MB W25Q128 LittleFS
volume, the tone 63,548 bytes and the weather animations 45,727 bytes (the
whole volume is 16,384 KB, 8,356 KB of it free). The volume size is taken from
the chip capacity read at boot, so the
8 MB W25Q64 of the previous board revision also works; there the volume is
nearly full and an update of an existing font removes the stored copy first
(the next boot restores it from this internal /fonts image if power is lost in
between). After the W25Q64 -> W25Q128 change the first boot formats the new
16 MB volume once (LittleFS rejects a volume formatted for another capacity)
and provisions all fonts again from this internal image.

At boot the firmware verifies the font files (and the weather animations) stored
on the external W25Q128 SPI flash (LittleFS volume, managed by
components/font_storage) against a manifest with size and CRC32 - one manifest
per directory (/fonts/manifest.txt, /weather/manifest.txt). Missing, outdated
or damaged files are copied from this internal directory to the W25Q128 through
a temporary file, verified by reading it back and atomically renamed into place.
LVGL then loads the fonts from the W25Q128 (drive L:) and reads each glyph
bitmap from the flash on demand - no font or glyph cache is kept in RAM (only
fixed 2 KB read-ahead per open font file in PSRAM plus the LittleFS working
buffers). The weather JSONs are read into a PSRAM buffer when the card switches
to another weather animation.

Measured on the panel (W25Q128, SPI2, CONFIG_BOARD_W25Q128_SPI_FREQ_MHZ):
  first boot after flashing new fonts : 8 MB are provisioned (one time, the
                                        fonts appear afterwards)
  every later boot                    : CRC check + LVGL font load (a few
                                        seconds; see the boot log summaries
                                        "/fonts check: ... (xxxx ms)" and
                                        "/weather check: ... (xxxx ms)")
  set CONFIG_FONT_STORAGE_VERIFY_ON_BOOT=n to skip the 9 s CRC pass
  (file sizes are still checked; font_storage_verify_and_repair() can be
  called at runtime instead)

To add or update fonts, drop the files into resources/fs/fonts/, rebuild the
resource image and the W25Q128 content will be updated automatically on the next
boot:

  python tools/build_littlefs.py

`idf.py flash` writes the resource image to the "littlefs" partition together
with the application (see CMakeLists.txt).

To regenerate the full-coverage .bin fonts from the source fonts:

  powershell tools/gen_fonts.ps1 -WorkDir <dir with NotoSansSC-Regular.otf and DejaVuSans.ttf>

Font sources (SIL Open Font License 1.1 / DejaVu Fonts License, permissive;
only rasterised glyph bitmaps are embedded into the .bin files):
  https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf
  https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.zip
  (DejaVuSans.ttf from the archive, needed only for U+2252)
