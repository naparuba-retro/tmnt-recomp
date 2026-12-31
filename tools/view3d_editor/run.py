#!/usr/bin/env python3
"""Editor of the tables of shapes of the 3D view (streets).

    python run.py            reads the ROM, starts the editor and opens the browser
    python run.py --help     the options

The ROM is read from port/rom, else from the rom folder above the port (or --rom-dir). The pictures made from it go to build/ (ignored by git). Each save
writes port/data/view3d_N.txt, which the game reads again each time the 3D view is turned on (key V twice)."""
import argparse
import json
import mimetypes
import os
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlparse

ROOT = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, ROOT)

import streets  # noqa: E402

BUILD = os.path.join(ROOT, "build")
WEB = os.path.join(ROOT, "web")
MAX_BODY = 1024 * 1024


def export(rom):
    """build/cells_N.png (the cells of a level, 16 a row), build/map_N.png (its street) and build/streets.json."""
    from PIL import Image

    os.makedirs(BUILD, exist_ok=True)
    levels = []
    for s in streets.streets(rom):
        images = {c: streets.cell_image(rom, s["tab"], s["pal"], c) for c in s["cells"]}
        atlas = Image.new("RGB", (16 * 32, (len(s["cells"]) + 15) // 16 * 32))
        for i, c in enumerate(s["cells"]):
            atlas.paste(images[c], ((i % 16) * 32, (i // 16) * 32))
        atlas.save(os.path.join(BUILD, "cells_%d.png" % s["level"]))
        picture = Image.new("RGB", (s["w"] * 32, s["h"] * 32))
        for y, row in enumerate(s["map"]):
            for x, c in enumerate(row):
                picture.paste(images[c], (x * 32, y * 32))
        picture.save(os.path.join(BUILD, "map_%d.png" % s["level"]))
        levels.append({"level": s["level"], "w": s["w"], "h": s["h"], "map": s["map"], "cells": s["cells"],
                       "collision": [streets.cell_collision(rom, s["tab"], c) for c in s["cells"]]})
    with open(os.path.join(BUILD, "streets.json"), "w", encoding="utf-8") as f:
        json.dump(levels, f)


class Handler(BaseHTTPRequestHandler):
    server_version = "View3dEditor/1"
    levels = range(1, 6)

    def log_message(self, fmt, *args):
        pass

    def send_bytes(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def send_json(self, obj, code=200):
        self.send_bytes(code, json.dumps(obj).encode("utf-8"), "application/json; charset=utf-8")

    def refuse(self, code, text):
        self.send_bytes(code, text.encode("utf-8"), "text/plain; charset=utf-8")

    def host_ok(self):
        """The server only listens on 127.0.0.1; requests whose host or origin is not local are refused too."""
        if (self.headers.get("Host") or "").split(":")[0] not in ("127.0.0.1", "localhost"):
            return False
        origin = self.headers.get("Origin")
        return not origin or urlparse(origin).hostname in ("127.0.0.1", "localhost")

    def serve_file(self, base, rel):
        path = os.path.normpath(os.path.join(base, rel))
        if not path.startswith(base + os.sep) or not os.path.isfile(path):
            return self.refuse(404, "not found")
        ctype = mimetypes.guess_type(path)[0] or "application/octet-stream"
        if ctype.startswith("text/") or ctype in ("application/javascript", "application/json"):
            ctype += "; charset=utf-8"
        with open(path, "rb") as f:
            self.send_bytes(200, f.read(), ctype)

    def table_level(self, path):
        name = path[len("/api/table/"):] if path.startswith("/api/table/") else ""
        return int(name) if name in [str(n) for n in self.levels] else 0

    def do_GET(self):
        if not self.host_ok():
            return self.refuse(403, "forbidden")
        path = unquote(urlparse(self.path).path)
        if path == "/":
            return self.serve_file(WEB, "index.html")
        if self.table_level(path):
            return self.send_json(streets.load_table(self.table_level(path)))
        if path.startswith("/web/"):
            return self.serve_file(WEB, path[5:])
        if path.startswith("/build/"):
            return self.serve_file(BUILD, path[7:])
        return self.refuse(404, "not found")

    def do_POST(self):
        if not self.host_ok():
            return self.refuse(403, "forbidden")
        level = self.table_level(urlparse(self.path).path)
        if not level:
            return self.refuse(404, "not found")
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0 or n > MAX_BODY:
            return self.send_json({"error": "bad body"}, 400)
        try:
            table = streets.clean_table(json.loads(self.rfile.read(n).decode("utf-8")))
        except (ValueError, TypeError, AttributeError, UnicodeDecodeError) as e:
            return self.send_json({"error": "bad table: %s" % e}, 400)
        streets.save_table(level, table)
        self.send_json({"file": os.path.relpath(streets.table_path(level), streets.PORT), "table": table})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom-dir", help="folder of the ROM of the game")
    ap.add_argument("--port", type=int, default=8766)
    ap.add_argument("--no-browser", action="store_true")
    a = ap.parse_args()
    export(streets.load_rom(a.rom_dir))
    server = ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    url = "http://127.0.0.1:%d/" % a.port
    print("3D view editor: %s   (Ctrl+C to stop)" % url, flush=True)
    if not a.no_browser:
        threading.Timer(0.5, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
