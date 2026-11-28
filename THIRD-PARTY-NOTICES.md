# Third-party software and credits

engine9000 (`e9k-debugger`, `ami9000`, `geo9000`, `mega9000`) is built on the work of many people. This file
lists what a binary release contains besides engine9000's own code, under which licence, and where the source
is. The licence texts are in the `licenses/` folder of a binary package. Code that is compiled into
engine9000's own files (MAME, z80dasm, miniz, tree-sitter, tinyfiledialogs, libretro API) is credited in
README.md, "Additional copyright information".

## engine9000

- `e9k-debugger`, `e9ui`, `e9k-lib`, tools: Copyright © 2026 Enable Software Pty Ltd
  (https://github.com/alpine9000/engine9000-public). GNU General Public License version 2 (`COPYING`).
- Remote control, time travel, symbol modules, frame statistics and the Amiga core changes on the
  `feature/remote-control` branch: Copyright © 2026 Mark Green. Same licence.
  Modified upstream files say so in their headers.

## Emulator cores

| File | Based on | Authors | Licence |
|---|---|---|---|
| `system/ami9000.dll` | PUAE / libretro-uae (https://github.com/libretro/libretro-uae), from UAE and WinUAE | Bernd Schmidt, Toni Wilen and the UAE/WinUAE/PUAE contributors | GPL version 2 (`licenses/ami9000-puae`) |
| `system/geo9000.dll` | Geolith (https://github.com/libretro/geolith-libretro) | Rupert Carmichael | BSD 3-Clause (`licenses/geo9000-geolith`) |
| `system/mega9000.dll` | PicoDrive (https://git.libretro.com/libretro/picodrive) | notaz, fDave, Chui, irixxxx and contributors (see mega9000/AUTHORS) | PicoDrive licence: **no sale or commercial use**; modified versions must come with their complete source (`licenses/mega9000-picodrive`) |

## Tools

- `system/v-hunk-objdump.exe`, `system/v-hunk-addr2line.exe`: engine9000's hunk tools; the line-debug
  support follows the format by Frank Wille (vasm/vlink, http://sun.hasenbraten.de/vasm/). Thanks to Frank.
- `system/load9000`, `system/load9013`, `system/z80_srcmap.exe`: engine9000.

## Fonts

- Roboto Mono (`assets/RobotoMono-*.ttf`): Christian Robertson / Google. Apache License 2.0
  (`licenses/fonts/Apache-2.0-RobotoMono.txt`).
- Pixel Operator (`tools/profileui/static/PixelOperator*`): Jayvee Enaguas. CC0 1.0
  (`licenses/fonts/CC0-PixelOperator.txt`).

## Windows runtime libraries

The Windows build links these libraries from MSYS2 (https://www.msys2.org). The packages, versions and licences
are those of the build machine; each licence text is in `licenses/<package>`. Source: the project URL, or the
MSYS2 source package `https://repo.msys2.org/mingw/sources/mingw-w64-<package>-<version>.src.tar.zst`
(recipes: https://github.com/msys2/MINGW-packages).

| DLL | Package (version) | Project | Licence |
|---|---|---|---|
| SDL3.dll | sdl3 3.4.20 | SDL, https://libsdl.org | Zlib |
| SDL2.dll | sdl2-compat 2.32.74 | SDL 2 on SDL 3, https://github.com/libsdl-org/sdl2-compat | Zlib |
| SDL2_image.dll | sdl2-image 2.8.12 | https://github.com/libsdl-org/SDL_image | Zlib |
| SDL2_ttf.dll | sdl2-ttf 2.24.0 | https://github.com/libsdl-org/SDL_ttf | Zlib |
| libfreetype-6.dll | freetype 2.15.0 | https://freetype.org | FreeType License (FTL) or GPL-2.0-or-later |
| libharfbuzz-0.dll | harfbuzz 15.1.0 | https://harfbuzz.github.io | MIT |
| libgraphite2.dll | graphite2 1.3.15 | https://github.com/silnrsi/graphite | LGPL-2.1-or-later |
| libglib-2.0-0.dll | glib2 2.90.1 | https://gitlab.gnome.org/GNOME/glib | LGPL-2.1-or-later |
| libintl-8.dll | gettext-runtime 1.0 | https://www.gnu.org/software/gettext/ | LGPL-2.1-or-later (library) |
| libiconv-2.dll | libiconv 1.19.1 | https://www.gnu.org/software/libiconv/ | LGPL-2.1-or-later |
| libpcre2-8-0.dll | pcre2 10.49 | https://pcre.org | BSD-3-Clause |
| libpng16-16.dll | libpng 1.6.59 | http://www.libpng.org | libpng licence |
| libjpeg-8.dll | libjpeg-turbo 3.2.1 | https://libjpeg-turbo.org | IJG / BSD-3-Clause / Zlib |
| libtiff-6.dll | libtiff 4.7.2 | https://libtiff.gitlab.io/libtiff/ | libtiff (MIT-like) |
| libwebp-7.dll, libwebpdemux-2.dll, libsharpyuv-0.dll | libwebp 1.6.0 | https://developers.google.com/speed/webp | BSD-3-Clause |
| libavif-16.dll | libavif 1.4.2 | https://github.com/AOMediaCodec/libavif | BSD-2-Clause |
| libaom.dll | aom 3.15.3 | https://aomedia.org | BSD-2-Clause |
| libdav1d-7.dll | dav1d 1.5.4 | https://code.videolan.org/videolan/dav1d | BSD-2-Clause |
| librav1e.dll | rav1e 0.8.1 | https://github.com/xiph/rav1e | BSD-2-Clause |
| libSvtAv1Enc-4.dll | svt-av1 4.3.0 | https://github.com/AOMediaCodec/SVT-AV1 | BSD-3-Clause-Clear |
| libjxl.dll, libjxl_cms.dll | libjxl 0.13.0 | https://jpeg.org/jpegxl/ | BSD-3-Clause |
| libhwy.dll | highway 1.4.0 | https://github.com/google/highway | Apache-2.0 or BSD-3-Clause |
| liblcms2-2.dll | lcms2 2.20 | https://www.littlecms.com | MIT |
| libLerc.dll | lerc 4.1.1 | https://github.com/Esri/lerc | Apache-2.0 |
| libyuv.dll | libyuv | https://chromium.googlesource.com/libyuv/libyuv | BSD-3-Clause |
| libjbig-0.dll | jbigkit 2.1 | https://www.cl.cam.ac.uk/~mgk25/jbigkit/ | GPL-2.0 |
| libdeflate.dll | libdeflate 1.26 | https://github.com/ebiggers/libdeflate | MIT |
| libbrotlicommon.dll, libbrotlidec.dll, libbrotlienc.dll | brotli 1.2.1 | https://github.com/google/brotli | MIT |
| libbz2-1.dll | bzip2 1.0.8 | https://sourceware.org/bzip2/ | bzip2 licence (BSD-like) |
| liblzma-5.dll | xz 5.8.4 | https://tukaani.org/xz | 0BSD (liblzma) |
| libzstd.dll | zstd 1.5.7 | https://facebook.github.io/zstd/ | BSD-3-Clause or GPL-2.0-or-later |
| zlib1.dll, libz-1.dll | zlib 1.4 | https://zlib.net | Zlib |
| libreadline8.dll | readline 8.3.003 | https://tiswww.case.edu/php/chet/readline/rltop.html | GPL-3.0-or-later |
| libtermcap-0.dll | termcap 1.3.1 | https://www.gnu.org/software/termutils/ | GPL-2.0-or-later |
| libgcc_s_seh-1.dll, libstdc++-6.dll | gcc 16.2.0 runtime | https://gcc.gnu.org | GPL-3.0-or-later with GCC Runtime Library Exception 3.1 |
| libwinpthread-1.dll | mingw-w64 winpthreads | https://www.mingw-w64.org | MIT and BSD-3-Clause |

## Not included

No Amiga Kickstart ROMs, Neo Geo BIOS files or games: they are copyrighted and must come from your own
legally obtained copies (for example Amiga Forever / Cloanto for Kickstarts).

## Source code

The complete corresponding source of a binary release (engine9000 and its cores, including the mega9000
submodule) is available for the commit named in the package. If you received a package without it, ask the
person who gave it to you; GPL version 2 section 3 applies.
