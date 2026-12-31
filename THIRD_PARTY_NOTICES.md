# Third-party notices

BiliMusic is an independent, unofficial project. It is not affiliated with,
endorsed by, or sponsored by Bilibili (哔哩哔哩), RealNetworks, or the NanoApps
project. "Bilibili" and "哔哩哔哩" are trademarks of their respective owner.

The original source code and documentation of BiliMusic are released under the
MIT License (see `LICENSE`). The following third-party components are included
in, required by, or were referenced while building this project.

## Acknowledgements and references

We are very grateful to these projects and their authors:

- **Folio 7 / Reader Next** — by wxhwxhwxh2002
  (https://github.com/wxhwxhwxh2002/nano7-reader). BiliMusic's RAW_SURFACE
  full-screen drawing architecture, RetailOS native text rendering approach
  (`rn_platform.h`), theme tokens, the four day/night palettes, and many UI and
  interaction details were extensively referenced and adapted from Folio 7.
- **NanoNCM** — by NGF-ME and contributors
  (https://github.com/NGF-ME/NanoNCM). The NetEase Cloud Music client for
  NanoApps; BiliMusic's client structure, UI and interaction design, and its
  playback/login flows were extensively informed by NanoNCM's implementation
  and experience.
- **NanoApps** — https://github.com/nfzerox/NanoApps — the firmware/SDK that
  makes homebrew apps on the iPod nano 7 possible.
- **NanoNET / BT PAN** — https://github.com/NGF-ME/NanoNET (NGF-ME and
  contributors) — BiliMusic's runtime networking dependency: the NanoNET
  service and the BT PAN settings app provide Bluetooth PAN networking and
  HTTP(S) access. They are not vendored in this repository.
- **bilibili-API-collect** — https://github.com/SocialSisterYi/bilibili-API-collect
  (SocialSisterYi and contributors) — the community API documentation whose
  parameter and error-code references were used for coin, like, comment and
  other endpoints.
- **DeepKey** — https://github.com/CopyDeep/deepkey (GPL-3.0). The interaction
  ideas for the nine-key IME (cycling pinyin choices, syllable locking,
  separator, candidate narrowing and backspace rollback) were informed by its
  public implementation and tests. No DeepKey Kotlin/Android code, RIME
  runtime or GPL dictionary data is copied or linked; the C pinyin engine,
  UI and device-dictionary reader in this repository are independent.
- **RealNetworks / Helix Community** — the fixed-point HE-AAC decoder.
- **Project Nayuki** — the QR Code generator library.
- **Deepseek-一只爱吃大白饭的鱼** — the code, UI/icon refinements,
  debugging and documentation of this project were developed by kin214king
  in collaboration with Deepseek-一只爱吃大白饭的鱼. Our thanks for the
  assistance.

## NanoApps SDK (runtime/build dependency, not vendored)

- Source: https://github.com/nfzerox/NanoApps
- License: MIT License
- Copyright: nfzerox, Merquice, Raphmatt, Nikita Shimkus and contributors
- The application is compiled against the NanoApps SDK and runs on the
  NanoApps resident firmware. The SDK itself is not included in this
  repository; `biliaac/Makefile` includes `../../sdk/hb_app.mk` when the app is
  placed at `NanoApps/apps/biliaac/`.

## NanoNET / BT PAN (runtime dependency, not vendored)

- Source: https://github.com/NGF-ME/NanoNET
- BiliMusic depends at runtime on the **NanoNET** HTTP(S) service
  (`/Library/NanoNet/nanonet.hbapp`) and the **BT PAN** settings app
  (`Apps/BT PAN.nanoapp`, identity `hb.btpan`), both from NanoNET, to reach
  Bilibili over Bluetooth PAN tethering.
- Neither NanoNET nor BT PAN is included in this repository. See NanoNET's
  README and `THIRD_PARTY_LICENSES` for their own licenses and third-party
  components (note that NanoNET's README states its bundled btstack is limited
  to non-commercial use).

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

## FLAC decoder

- Files: `biliaac/flacdec.c`, `biliaac/flacdec.h`
- Copyright (c) 2026 Sini. MIT License.
- A small native FLAC frame decoder adapted for BiliMusic (memory-only input,
  no stdio/malloc, 16/24-bit stereo frames, strict bounds checks for DASH
  samples). The original copyright and SPDX MIT license identifier are
  preserved in the file header.

## Build scripts

- `tools/build_app_windows.py` is a Python port of the build rules in
  `sdk/hb_app.mk` from NanoApps (MIT License), written for building a single
  app on Windows without `make`/bash. It invokes `tools/mkrelocapp.py` from the
  NanoApps checkout.

## Artwork

- **Home-screen icon** (`assets/icon.png`, `assets/icon_source.png`,
  `dist/BiliMusic.nanoapp/icon.bin`): modified from the Bilibili
  International edition app icon (a pink tile with the "bilibili" wordmark
  and a music-note speech bubble). The 1254×1254 source (black background)
  was un-matted to transparent and scaled to an 88×88 visible area at offset
  (12, 6) in the 112×112 NanoApps icon tile, matching the BT PAN icon's
  footprint. The Bilibili wordmark/logo and related marks belong to Bilibili.
- **In-app like / favourite / coin glyphs** (`biliaac/bili_icon_assets.h`):
  alpha masks derived from Bilibili's official icon pack (thumbs-up, star and
  coin icons), tinted at draw time.
- **In-app level badges** (`biliaac/bili_level_assets.h`): official Bilibili
  level badge artwork (LV0..LV7) rasterised from the official SVG pack.

The Bilibili icon, wordmark and level-badge artwork is the property of
Bilibili (哔哩哔哩) and is not covered by this project's MIT license. It is
included only for this unofficial, non-commercial client. This project is not
affiliated with, endorsed by, or sponsored by Bilibili; if the rights holder
objects, those files should be removed or replaced.

## Bilibili web endpoints

The app talks to public Bilibili web endpoints (recommend/popular feeds,
search, playurl, comments, coin, QR login, favourites, likes, follow, etc.)
using the user's own account credentials. Those services and their content
belong to Bilibili and their respective authors. This project does not grant
any rights to Bilibili content or services; users are responsible for complying
with Bilibili's terms of service and applicable law.
