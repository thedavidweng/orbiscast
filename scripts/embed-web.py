#!/usr/bin/env python3
"""Build the web pages.

Usage: embed-web.py <output directory>

Writes the C headers the daemons include (include/) and the files the PS4 app installs (pages/).
ORBISCAST_GOOGLE_CLIENT_ID and ORBISCAST_GOOGLE_CLIENT_SECRET fill in web/oauth.js.
"""

import os
import sys
from pathlib import Path

WEB = Path(__file__).resolve().parent.parent / "web"
VIEWER = WEB / "viewer"


def read(path):
    return path.read_text(encoding="utf-8")


def fill(text, marker, value):
    if text.count(marker) != 1:
        sys.exit(f"expected {marker} once")
    return text.replace(marker, value)


def c_string(name, text):
    for char, escaped in (("\\", "\\\\"), ('"', '\\"'), ("\r", ""), ("\n", "\\n"), ("?", r"\?")):
        text = text.replace(char, escaped)
    return f'static const char {name}[] = "{text}";\n'


out = Path(sys.argv[1])
include, pages = out / "include", out / "pages"
include.mkdir(parents=True)
pages.mkdir()

index = fill(read(VIEWER / "index.html"), "<!-- orbiscast_panel.html -->\n", read(WEB / "orbiscast_panel.html"))
overlay = read(WEB / "overlay.html")
app = read(WEB / "app.html")
oauth = read(WEB / "oauth.js")
for name in ("ORBISCAST_GOOGLE_CLIENT_ID", "ORBISCAST_GOOGLE_CLIENT_SECRET"):
    oauth = fill(oauth, f"@{name}@", os.environ[name])

viewer = fill(index, "/*PBS_MUX*/", read(VIEWER / "h264-mux.js"))
for marker, script in (("/*PBS_CONTROLLER*/", "controller.js"), ("/*PBS_VIDEOJS*/", "vendor/videojs-player.js")):
    viewer = fill(viewer, marker, read(VIEWER / script).replace("</script", "<\\/script"))

for name, text in (("index.html", viewer), ("overlay.html", overlay), ("app.html", app), ("oauth.js", oauth)):
    (pages / name).write_text(text, encoding="utf-8")

(include / "webui.h").write_text("#pragma once\n" + c_string("PBS_H264_HTML", viewer), encoding="utf-8")
(include / "orbiscast_pages.h").write_text(
    "#pragma once\n"
    + c_string("OC_OVERLAY_HTML", overlay)
    + c_string("OC_APP_HTML", app)
    + c_string("OC_OAUTH_JS", oauth),
    encoding="utf-8",
)
