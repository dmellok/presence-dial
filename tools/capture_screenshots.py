#!/usr/bin/env python3
"""Capture sync-dial web UI + on-device screenshots into docs/screenshots/.

Run with:

    tools/.venv/bin/pip install Pillow requests   # one-time
    tools/.venv/bin/python tools/capture_screenshots.py

Both halves of the job are independent so a flake in one doesn't block the
other:

  * Web UI tabs (Home / Slots / Activity / Settings) — captured via Chrome
    headless, one shot per tab. The page uses hash routing (#home, #slots,
    …) so we just point Chrome at the right URL; no click automation.
  * Device frames — pulled as 24-bit BMPs from /api/screenshot.bmp and
    /api/debug/screenshot.bmp?scene=boot, then converted to PNG with Pillow.

All shots land in `docs/screenshots/` alongside an `index.md` cheat-sheet
the README can link to. Re-running overwrites the existing files.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

try:
    import requests
except ImportError:  # pragma: no cover
    sys.exit("missing dependency: pip install requests")

try:
    from PIL import Image
except ImportError:  # pragma: no cover
    sys.exit("missing dependency: pip install Pillow")


ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "docs" / "screenshots"


def resolve_host(host: str) -> str:
    """Return an IPv4 for `host`, resolving via ping (so .local works fast).

    Chrome's mDNS path on macOS takes seconds per lookup which blows the
    capture loop's timeout budget. A one-shot ping forces mDNSResponder to
    populate the cache and gives us a plain dotted-quad we can hand to
    Chrome / requests / curl, all of which skip mDNS entirely once they see
    a numeric address.
    """
    if re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", host):
        return host
    try:
        out = subprocess.run(
            ["ping", "-c", "1", "-W", "2000", host],
            capture_output=True, text=True, timeout=4,
        ).stdout
    except subprocess.TimeoutExpired:
        sys.exit(f"timed out resolving {host}; is the device on the network?")
    m = re.search(r"\(((?:\d{1,3}\.){3}\d{1,3})\)", out)
    if not m:
        sys.exit(f"could not resolve {host} via mDNS")
    return m.group(1)


def find_chrome() -> str:
    """Return a path to a Chrome/Chromium executable, or exit with help."""
    env_override = os.environ.get("CHROME_BIN")
    if env_override and Path(env_override).exists():
        return env_override
    candidates = [
        "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
        "/Applications/Chromium.app/Contents/MacOS/Chromium",
        "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
        shutil.which("google-chrome"),
        shutil.which("chromium"),
        shutil.which("chromium-browser"),
    ]
    for c in candidates:
        if c and Path(c).exists():
            return c
    sys.exit(
        "Chrome/Chromium not found. Install Chrome or set CHROME_BIN to a "
        "headless-capable browser binary."
    )


def chrome_capture(
    chrome: str,
    url: str,
    out_path: Path,
    *,
    width: int = 540,
    height: int = 1500,
    wait_ms: int = 2500,
) -> None:
    """Drive Chrome in headless mode to render `url` and dump a PNG.

    The page makes a couple of network round-trips on load (/api/slots,
    /api/glyphs, /api/noto-glyphs) plus pulls the Phosphor + Noto Emoji
    webfonts from CDN. `--virtual-time-budget` gives JS that long to
    settle. We deliberately do NOT pass `--run-all-compositor-stages-
    before-draw` — the page has continuous transitions on the live arc
    preview, which would otherwise keep Chrome waiting forever.
    width=420 mimics a portrait phone viewport (matches the UI's design
    target).
    """
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as user_data_dir:
        cmd = [
            chrome,
            "--headless=new",
            "--disable-gpu",
            "--hide-scrollbars",
            "--no-sandbox",
            "--disable-features=Translate,MediaRouter",
            "--no-first-run",
            "--no-default-browser-check",
            f"--user-data-dir={user_data_dir}",
            f"--window-size={width},{height}",
            f"--virtual-time-budget={wait_ms}",
            f"--screenshot={out_path}",
            url,
        ]
        # Chrome's network task can stay busy after the screenshot has
        # already been written (background fetches, font caching, etc.), so
        # `subprocess.run` may TimeoutExpired even on a successful capture.
        # Treat a present, non-trivial PNG as success regardless of how the
        # process exited.
        proc = None
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=25)
        except subprocess.TimeoutExpired:
            # Kill any lingering chrome children so the next call doesn't
            # contend on the same user-data-dir / ports.
            subprocess.run(["pkill", "-f", f"--user-data-dir={user_data_dir}"],
                           capture_output=True)
        if not out_path.exists() or out_path.stat().st_size < 1024:
            if proc:
                sys.stderr.write(proc.stderr or proc.stdout or "")
            raise RuntimeError(f"chrome failed to produce {out_path}")


def trim_trailing_blank(path: Path, *, threshold: int = 20, pad: int = 32) -> None:
    """Crop dead vertical space below a web screenshot's content.

    Chrome's `--screenshot` flag dumps the full window viewport (which we
    deliberately oversize to give the page room to lay out), so a tab
    with only a couple of cards leaves hundreds of pixels of background
    underneath. We greyscale + threshold the image and use Pillow's
    `getbbox` to find the last non-background row, then crop from the
    top down to that row + a small `pad` for breathing room. Width and
    top remain untouched so the page chrome stays aligned across shots.
    """
    im = Image.open(path).convert("RGB")
    w, h = im.size
    # Anything brighter than `threshold` after L conversion counts as content.
    bbox = im.convert("L").point(lambda v: 255 if v > threshold else 0, mode="L").getbbox()
    if not bbox:
        return
    _, _, _, bottom = bbox
    new_h = min(h, bottom + pad)
    if new_h < h:
        im.crop((0, 0, w, new_h)).save(path)


def fetch_bmp_as_png(url: str, out_path: Path, *, timeout: float = 15.0) -> None:
    """Fetch a 24-bit BMP from `url` and write a PNG conversion to disk."""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    r = requests.get(url, timeout=timeout, headers={"Cache-Control": "no-store"})
    r.raise_for_status()
    img = Image.open(__import__("io").BytesIO(r.content))
    img.save(out_path, "PNG")


def write_index(out_dir: Path, captured: list[tuple[str, Path]]) -> None:
    """Drop a small index.md so the README can cherry-pick links."""
    rel = lambda p: p.relative_to(ROOT).as_posix()
    lines = ["# Generated screenshots", "",
             "Re-run `tools/capture_screenshots.py` to refresh.", ""]
    for label, path in captured:
        lines.append(f"## {label}")
        lines.append("")
        lines.append(f"![{label}]({path.name})")
        lines.append("")
        lines.append(f"`{rel(path)}`")
        lines.append("")
    (out_dir / "index.md").write_text("\n".join(lines))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--host", default="you.local",
        help="device hostname or IP (defaults to you.local; override per device)",
    )
    parser.add_argument(
        "--out", default=str(OUT_DIR),
        help="output directory for PNGs (defaults to docs/screenshots/)",
    )
    parser.add_argument(
        "--skip-web", action="store_true",
        help="skip the Chrome-headless web UI captures",
    )
    parser.add_argument(
        "--skip-device", action="store_true",
        help="skip the /api/screenshot.bmp device captures",
    )
    args = parser.parse_args()

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    ip = resolve_host(args.host)
    base = f"http://{ip}"
    print(f"capturing from {args.host} ({ip}) → {out_dir}")
    captured: list[tuple[str, Path]] = []

    if not args.skip_web:
        chrome = find_chrome()
        # (label, hash) — hash drives the in-page tab router.
        WEB_TABS = [
            ("Home tab",     "home"),
            ("Slots tab",    "slots"),
            ("Activity tab", "activity"),
            ("Settings tab", "settings"),
        ]
        for label, frag in WEB_TABS:
            # `?capture=1` tells the web UI to skip its SSE connection (which
            # otherwise keeps Chrome's `load` event from firing) and paint a
            # static representative preview into the Home tab's disc.
            url = f"{base}/?capture=1#{frag}"
            out = out_dir / f"web-{frag}.png"
            print(f"  · {label:<14} {url}")
            try:
                chrome_capture(chrome, url, out)
                trim_trailing_blank(out)
                captured.append((label, out))
            except Exception as e:
                sys.stderr.write(f"    FAILED: {e}\n")

    if not args.skip_device:
        # (label, url-path, output-name)
        DEVICE_SCENES = [
            ("Device · dial", f"{base}/api/screenshot.bmp",                    "device-dial.png"),
            ("Device · boot", f"{base}/api/debug/screenshot.bmp?scene=boot",   "device-boot.png"),
        ]
        for label, url, name in DEVICE_SCENES:
            out = out_dir / name
            print(f"  · {label:<14} {url}")
            try:
                fetch_bmp_as_png(url, out)
                # Give the device a moment to unpause dial::tick after the
                # boot capture before we ask for the next one.
                time.sleep(0.3)
                captured.append((label, out))
            except Exception as e:
                sys.stderr.write(f"    FAILED: {e}\n")

    if captured:
        write_index(out_dir, captured)
        print(f"\nwrote {len(captured)} shot(s) to {out_dir}/")
    else:
        print("\nno shots captured")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
