# Third-party notices

BiliMusic is an independent, unofficial project. It is not affiliated with,
endorsed by, or sponsored by Bilibili (哔哩哔哩), RealNetworks, or the NanoApps
project. "Bilibili" and "哔哩哔哩" are trademarks of their respective owner.

The original code of BiliMusic is released under the MIT License (see
`LICENSE`). The following third-party components are included in, or required
by, this repository:

## NanoApps SDK (runtime/build dependency, not vendored)

- Source: https://github.com/nfzerox/NanoApps
- License: MIT License
- Copyright: nfzerox, Merquice, Raphmatt, Nikita Shimkus and contributors
- The application is compiled against the NanoApps SDK and runs on the
  NanoApps resident firmware. The SDK itself is not included in this
  repository; `biliaac/Makefile` includes `../../sdk/hb_app.mk` when the app is
  placed at `NanoApps/apps/biliaac/`.

## Helix fixed-point HE-AAC decoder (vendored)

- Files: the 35 decoder files in `biliaac/` whose headers carry RealNetworks
  copyright and license blocks: `aaccommon.h`, `aacdec.c`, `aacdec.h`,
  `aactabs.c`, `assembly.h`, `bitstream.c`, `bitstream.h`, `buffers.c`,
  `coder.h`, `dct4.c`, `decelmnt.c`, `dequant.c`, `fft.c`, `filefmt.c`,
  `huffman.c`, `hufftabs.c`, `imdct.c`, `noiseless.c`, `pns.c`, `sbr.c`,
  `sbr.h`, `sbrfft.c`, `sbrfreq.c`, `sbrhfadj.c`, `sbrhfgen.c`, `sbrhuff.c`,
  `sbrimdct.c`, `sbrmath.c`, `sbrqmf.c`, `sbrside.c`, `sbrtabs.c`,
  `statname.h`, `stproc.c`, `tns.c`, `trigtabs.c`.
- Copyright: Portions Copyright (c) 1995-2005 RealNetworks, Inc. All Rights
  Reserved. Developed by RealNetworks, 2005 (fixed-point HE-AAC decoder).
- License: RealNetworks Public Source License (RPSL) or, at your option, the
  RealNetworks Community Source License (RCSL). The original license blocks in
  every file are preserved verbatim.
- A copy of the RPSL 1.0 text is included at `LICENSES/RPSL-1.0.txt`
  (obtained from the SPDX license list, https://spdx.org/licenses/RPSL-1.0.html).
- The Helix AAC decoder licensing does not include patent licenses for AAC;
  see the original decoder `readme.txt` and license for details.

## QR Code generator

- File: `biliaac/qrgen.c`
- Copyright (c) Project Nayuki. MIT License.
- Source: https://www.nayuki.io/page/qr-code-generator-library
- The full MIT permission notice is preserved in the file header.

## Templates and build scripts

- `tools/build_app_windows.py` is a Python port of the build rules in
  `sdk/hb_app.mk` from NanoApps (MIT License), written for building a single
  app on Windows without `make`/bash. It invokes `tools/mkrelocapp.py` from the
  NanoApps checkout.

## Artwork

- **Home-screen icon** (`assets/icon.png`, `dist/BiliMusic.nanoapp/icon.bin`):
  original artwork drawn from scratch by `tools/gen_icon.py` (a pink tile with
  a beamed music note). It is not a Bilibili icon or logo.
- **In-app like/favourite glyphs** (`biliaac/bili_icon_assets.h`): alpha masks
  derived from Bilibili's official icon pack (thumbs-up and star icons), tinted
  at draw time.
- **In-app level badges** (`biliaac/bili_level_assets.h`): official Bilibili
  level badge artwork (LV0..LV7) rasterised from the official SVG pack.

The Bilibili-derived artwork is the property of Bilibili (哔哩哔哩) and is not
covered by this project's MIT license. It is included only to render the
official in-app icons in this unofficial, non-commercial client. This project
is not affiliated with, endorsed by, or sponsored by Bilibili; if the rights
holder objects, those files should be removed or replaced.

## Bilibili web endpoints

The app talks to public Bilibili web endpoints (recommend/popular feeds,
search, playurl, comments, QR login, favourites, likes, follow, etc.) using
the user's own account credentials. Those services and their content belong to
Bilibili and their respective authors. This project does not grant any rights
to Bilibili content or services; users are responsible for complying with
Bilibili's terms of service and applicable law.
