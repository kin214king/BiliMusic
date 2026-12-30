"""Build a NanoApps surface app on Windows, without make/bash.

This is a faithful Python port of sdk/hb_app.mk for the case that matters on
Windows: one app, cross-compiled with the Arm GNU Toolchain into a relocatable
.hbapp. It reads the app's own Makefile for APP_NAME / SRCS / the surface kind /
EXTRA_CFLAGS, so it stays honest to how the repo drives itself:

    winbuild\\build_app.py repos\\NanoApps\\apps\\nanobtfix

What hb_app.mk does that this reproduces exactly:
  * the ARM flags           -mcpu=cortex-a8 -mthumb -mfloat-abi=soft -mfpu=neon
  * the freestanding CFLAGS  (-nostdlib, -fno-builtin, -Os, gc-sections, ...)
  * the LVGL surface wiring  (HB_LV_SURFACE_APP + HB_LV_RELOC, sdk/lv_conf.h)
  * the LVGL source glob     (same subdirs, same depth, same exclusions)
  * the shared liblvgl.a     (lvgl/build_n7g, cached across apps)
  * the relocatable link     (-Wl,-q -Wl,-e,payload_entry -Wl,-Ttext,0 -mword-relocations)
  * mkrelocapp.py            (ELF -> HRL1 .hbapp with ABS32 relocs)

Differences forced by Windows: no shell, so recipes are executed directly; the
archive is built with chunked `ar` calls to stay under the 32 KB command line cap.
"""
import concurrent.futures
import os
import re
import subprocess
import sys
from pathlib import Path

SDK_LV_SUB = ("core display draw font indev layouts misc others stdlib themes "
              "tick widgets debugging").split()

LVGL_EXTRA = [
    "src/lv_init.c",
    "src/libs/bin_decoder/lv_bin_decoder.c",
    "src/libs/qrcode/lv_qrcode.c",
    "src/libs/qrcode/qrcodegen.c",
    "src/libs/barcode/lv_barcode.c",
    "src/libs/barcode/code128.c",
    "src/osal/lv_os.c",
    "src/osal/lv_os_none.c",
]
LVGL_EXCLUDE = {
    "lv_cmsis_rtos2.c", "lv_freertos.c", "lv_linux.c", "lv_mqx.c",
    "lv_pthread.c", "lv_rtthread.c", "lv_sdl2.c", "lv_windows.c",
}

# SDK sources, in hb_app.mk's order.
BASE_SDK = """hb_mipi hb_gpu hb_text hb_font hb_touch hb_touch_mb hb_button hb_fs
hb_ui hb_kb hb_audio hb_paged_list hb_brightness hb_rtc hb_battery hb_prefs
hb_accel hb_media hb_orientation hb_image hb_screenshot hb_heap hb_record
hb_sysfx hb_trace hb_shared hb_net hb_tether hb_nettest hb_statusicon hb_bt
hb_time hb_fpu hb_silver_app hb_silver_res
hb_silver_uitask hb_silver_icon hb_silver_gfx hb_compositor gl hb_reloc
hb_reloc_file hb_app_bundle""".split()


def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(1)


# gcc and ar need a writable temp dir; %TEMP% is not always writable under the
# harness policy, so every child process gets one inside the workspace.
_TOOL_TMP = Path(__file__).resolve().parent / "scratch" / "tmp"
_TOOL_TMP.mkdir(parents=True, exist_ok=True)
_TOOL_ENV = {**os.environ, "TMP": str(_TOOL_TMP), "TEMP": str(_TOOL_TMP)}


def q(path):
    """Windows path -> forward-slash form. Response files and GCC both treat
    backslash as an escape, so every path handed to the toolchain uses '/'."""
    return Path(path).as_posix()


def read_mk(path):
    """Parse the `VAR := value` / `VAR ?= value` lines of a NanoApps app Makefile."""
    out = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*(\?=|:=|=\s|\+=)(.*)$", line)
        if not m:
            continue
        key, op, val = m.group(1), m.group(2), m.group(3).strip()
        if op == "+=":
            out[key] = (out.get(key, "") + " " + val).strip()
        elif op == "?=":
            out.setdefault(key, val)
        else:
            out[key] = val
    return out


def lvgl_sources(lvgl):
    """The same set hb_app.mk's wildcard/foreach/filter-out lines produce."""
    src = lvgl / "src"
    files = []
    for d in SDK_LV_SUB:
        for depth in ("*.c", "*/*.c", "*/*/*.c", "*/*/*/*.c"):
            files += sorted((src / d).glob(depth))
    files += [lvgl / p for p in LVGL_EXTRA]      # paths are repo-root relative
    seen, keep = set(), []
    for f in files:
        if f.name in LVGL_EXCLUDE and f.parent.name == "osal":
            continue
        if f in seen or not f.is_file():
            continue
        seen.add(f)
        keep.append(f)
    return keep


class Builder:
    def __init__(self, repo, app_dir, jobs=None):
        self.repo = repo
        self.app = app_dir
        self.sdk = repo / "sdk"
        self.lvgl = repo / "lvgl"
        self.jobs = jobs or min(32, (os.cpu_count() or 4))
        self.cc = "arm-none-eabi-gcc"
        self.ar = "arm-none-eabi-ar"
        self.mk = read_mk(app_dir / "Makefile")
        self.name = self.mk.get("APP_NAME") or app_dir.name
        self.build = app_dir / "build"

    # ---------------------------------------------------------------- flags ---
    def configure(self):
        mk = self.mk
        self.lv_surface = mk.get("LV_SURFACE") == "1"
        self.raw_surface = mk.get("RAW_SURFACE") == "1"
        self.gl_surface = mk.get("GL_SURFACE") == "1"
        self.lvgl_enable = mk.get("LVGL_ENABLE") == "1" or self.lv_surface
        self.extra = mk.get("EXTRA_CFLAGS", "").split()

        self.arch = mk.get("HB_ARCH_FLAGS", "").split() or [
            "-mcpu=cortex-a8", f"-m{mk.get('HB_CODE_MODE', 'thumb')}",
            f"-mfloat-abi={mk.get('HB_FLOAT_ABI', 'soft')}",
            f"-mfpu={mk.get('HB_FPU', 'neon')}"]

        self.cflags = self.arch + (
            "-fno-pic -fno-builtin -ffreestanding -nostdlib -fno-jump-tables "
            "-fno-common -fno-exceptions -Os -Wall -Wextra -fdata-sections "
            "-ffunction-sections -fno-strict-aliasing").split()
        self.cflags += [f"-I{q(self.sdk)}", f"-I{q(self.sdk / 'freestanding')}"]

        if self.raw_surface:
            self.extra += ["-DHB_LV_RELOC"]
        if self.gl_surface:
            self.extra += ["-DHB_GL_SURFACE_APP", "-DHB_LV_RELOC"]
        if self.lv_surface:
            self.extra += ["-DHB_LV_SURFACE_APP", "-DHB_LV_RELOC"]
        self.cflags += self.extra

        self.sdk_srcs = [self.sdk / f"{n}.c" for n in BASE_SDK]
        # hb_app.mk appends the SURFACE sources to SRCS (the app group, linked
        # first) — not to SDK_SRCS. That ordering decides final placement, so it
        # must match or every address in the image shifts.
        surface = []
        if self.raw_surface:
            surface += ["hb_raw_surface.c", "hb_surface_input.c"]
        if self.gl_surface:
            surface += ["hb_gl_surface.c", "hb_surface_input.c"]
        if self.lv_surface:
            surface += ["hb_lv_surface.c", "hb_blob_mem.c", "hb_surface_input.c",
                        "hb_glyph.c", "generated/hb_glyphs.c"]
        self.app_srcs = [self.app / s for s in mk.get("SRCS", f"{self.name}.c").split()]
        self.app_srcs += [self.sdk / f for f in surface]

        if self.lvgl_enable:
            self.cflags += [
                "-DLV_CONF_INCLUDE_SIMPLE",
                f'-DLV_CONF_PATH="{q(self.sdk / "lv_conf.h")}"',
                f"-I{q(self.lvgl)}", f"-I{q(self.lvgl / 'include')}", f"-I{q(self.lvgl / 'src')}",
                "-Wno-unused-parameter", "-Wno-sign-compare",
                "-Wno-maybe-uninitialized", "-Wno-implicit-fallthrough",
                "-Wno-unused-variable", "-Wno-stringop-overread"]
            self.sdk_srcs += [self.sdk / f for f in (
                "hb_t9.c", "hb_swipe_row.c", "hb_status_bar.c",
                "hb_confirm.c", "hb_vlist.c")]
            if self.lv_surface:      # surface apps own the touch indev
                self.sdk_srcs = [s for s in self.sdk_srcs if s.name != "hb_ui.c"]

        self.cflags += ["-mword-relocations"]     # RELOC := 1
        self.ldflags = self.arch + [
            "-nostdlib", "-Wl,--gc-sections", "-Wl,--build-id=none", "-Wl,-q",
            "-Wl,-e,payload_entry", "-Wl,-Ttext,0"]

    def libgcc(self):
        r = subprocess.run([self.cc, *self.arch, "-print-libgcc-file-name"],
                           capture_output=True, text=True, env=_TOOL_ENV)
        if r.returncode:
            die("arm-none-eabi-gcc -print-libgcc-file-name failed:\n" + r.stderr)
        return r.stdout.strip()

    # --------------------------------------------------------------- compile --
    def _obj_path(self, src, root, out_root):
        try:
            return out_root / src.relative_to(root).with_suffix(".o")
        except ValueError:
            return out_root / "app" / (src.stem + ".o")

    def _compile_one(self, src, obj):
        if obj.exists() and obj.stat().st_mtime >= src.stat().st_mtime:
            return ("cached", src, "")
        obj.parent.mkdir(parents=True, exist_ok=True)
        cmd = [self.cc, *self.cflags, "-c", "-o", q(obj), q(src)]
        r = subprocess.run(cmd, capture_output=True, text=True, env=_TOOL_ENV)
        if r.returncode:
            return ("fail", src, (r.stdout or "") + (r.stderr or ""))
        return ("ok", src, (r.stdout or "") + (r.stderr or ""))

    def compile_all(self):
        tasks = []
        for src in self.app_srcs + self.sdk_srcs:
            if not src.is_file():
                die(f"missing source: {src}")
            tasks.append((src, self._obj_path(src, self.repo, self.build / "obj")))
        objs = []
        if self.lvgl_enable:
            for src in lvgl_sources(self.lvgl):
                obj = self._obj_path(src, self.lvgl, self.lvgl / "build_n7g")
                tasks.append((src, obj))
        total = len(tasks)
        print(f"==> compiling {total} sources with {self.jobs} jobs")
        done = 0
        warn = 0
        fails = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=self.jobs) as ex:
            futs = {ex.submit(self._compile_one, s, o): (s, o) for s, o in tasks}
            for fut in concurrent.futures.as_completed(futs):
                state, src, out = fut.result()
                objs.append(futs[fut][1])
                done += 1
                if out.strip():
                    warn += 1
                if state == "fail":
                    fails.append((src, out))
                if done % 50 == 0 or done == total:
                    print(f"    {done:4d}/{total}  compiled", flush=True)
        if fails:
            for src, out in fails[:3]:
                print(f"\n--- {src} ---\n{out[-4000:]}", file=sys.stderr)
            die(f"{len(fails)} source(s) failed to compile")
        print(f"    ok ({warn} file(s) emitted diagnostics)")

        if self.lvgl_enable:
            self._archive(self.lvgl / "build_n7g" / "liblvgl.a",
                          [o for s, o in tasks if self.lvgl in s.parents])
        return [o for _, o in tasks]

    def _archive(self, lib, objs):
        lib.parent.mkdir(parents=True, exist_ok=True)
        lib.unlink(missing_ok=True)
        chunk = 150
        for i in range(0, len(objs), chunk):
            part = objs[i:i + chunk]
            op = "crs" if i == 0 else "rs"
            r = subprocess.run([self.ar, op, q(lib), *map(q, part)],
                               capture_output=True, text=True, env=_TOOL_ENV)
            if r.returncode:
                die(f"ar failed: {r.stderr[-2000:]}")
        print(f"    ar {lib.name}  ({len(objs)} objects)")

    # ------------------------------------------------------------------ link --
    def link(self, objs):
        elf = self.build / f"{self.name}.reloc.elf"
        out = self.build / f"{self.name}.hbapp"
        libs = []
        if self.lvgl_enable:
            libs.append(q(self.lvgl / "build_n7g" / "liblvgl.a"))
        libs.append(q(self.libgcc()))
        cmd = [self.cc, *self.cflags, *self.ldflags, "-o", q(elf),
               *map(q, objs), *libs]
        print(f"==> linking {self.name}.reloc.elf ({len(cmd)} args)")
        direct = sum(len(a) + 3 for a in cmd)
        if direct <= 30000:                     # under the Windows command line cap
            r = subprocess.run(cmd, capture_output=True, text=True, env=_TOOL_ENV)
        else:
            rsp = self.build / "link.rsp"
            rsp.write_text("\n".join(f'"{a}"' if " " in a else a for a in cmd[1:]),
                           encoding="utf-8")
            r = subprocess.run([self.cc, f"@{q(rsp)}"], capture_output=True,
                               text=True, env=_TOOL_ENV)
        if r.returncode:
            print((r.stdout or "") + (r.stderr or ""), file=sys.stderr)
            die("link failed")
        if r.stderr.strip():
            print("    " + "\n    ".join(r.stderr.strip().splitlines()[-6:]))

        r = subprocess.run([sys.executable, str(self.repo / "tools" / "mkrelocapp.py"),
                            str(elf), str(out), "payload_entry"],
                           capture_output=True, text=True, env=_TOOL_ENV)
        print("    " + (r.stdout or r.stderr).strip())
        if r.returncode or not out.is_file():
            die("mkrelocapp failed:\n" + (r.stdout or "") + (r.stderr or ""))
        print(f"==> {out}  ({out.stat().st_size} bytes)")
        return out


def main():
    if len(sys.argv) < 2:
        die(__doc__)
    app = Path(sys.argv[1]).resolve()
    repo = app.parent.parent if (app.parent.parent / "sdk" / "hb_app.mk").is_file() else None
    if repo is None:
        die(f"cannot find the NanoApps repo above {app} (expected <repo>/apps/<app>)")
    jobs = int(sys.argv[2]) if len(sys.argv) > 2 else None
    b = Builder(repo, app, jobs)
    b.configure()
    print(f"==> {b.name}  repo={repo}")
    print(f"    surface: " + ("LVGL" if b.lv_surface else "GL" if b.gl_surface
                               else "raw" if b.raw_surface else "plain SDK"))
    objs = b.compile_all()
    b.link(objs)


if __name__ == "__main__":
    main()
