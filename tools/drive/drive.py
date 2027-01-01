"""Use the editor from Python: the program itself, on the real GPU, without a screen.

    cmake --build build --target lpt2d-drive
    EGL_PLATFORM=surfaceless python tools/drive/scenarios.py

`Editor` starts `lpt2d-drive` (window.cpp) and has a mouse, a keyboard and eyes: widgets are found by
what is written on them, objects by their id. Every step is a line of `log.jsonl` with the state of the
editor after it, the time of its frames and what the GPU complained about.
"""

from __future__ import annotations

import json
import os
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class Gone(Exception):
    """The editor ended, by itself or by a crash."""


class Missing(Exception):
    """No such widget or object to be seen."""


class Editor:
    def __init__(self, shot: str | Path = "", out: str | Path = ".scratch/drive", size=(1920, 1080), home=None):
        self.out = Path(out).resolve()
        self.out.mkdir(parents=True, exist_ok=True)
        home = Path(home).resolve() if home else self.out / "home"  # settings and trash stay in it
        home.mkdir(exist_ok=True)
        self.log = open(self.out / "log.jsonl", "a")
        command = [ROOT / "build/lpt2d-drive", "--width", str(size[0]), "--height", str(size[1])]
        env = {k: v for k, v in os.environ.items() if k != "XDG_CONFIG_HOME" and k != "XDG_DATA_HOME"}
        self.process = subprocess.Popen(
            [*map(str, command), *([str(shot)] if shot else [])], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=open(self.out / "stderr.txt", "a"), text=True, env={**env, "HOME": str(home)})
        self.state = self._answer("start")

    def _answer(self, line: str) -> dict:
        reply = self.process.stdout.readline()
        if not reply:
            self.log.write(json.dumps({"do": line, "ended": self.process.wait()}) + "\n")
            self.log.flush()
            raise Gone(f"after {line!r}: exit {self.process.returncode}")
        self.state = json.loads(reply)
        kept = {k: v for k, v in self.state.items() if k not in ("found", "items", "points")}
        self.log.write(json.dumps({"do": line, **kept}) + "\n")
        self.log.flush()
        return self.state

    def do(self, line: str) -> dict:
        """One command of window.cpp; the state after it."""
        try:
            self.process.stdin.write(line + "\n")
            self.process.stdin.flush()
        except BrokenPipeError:
            pass
        return self._answer(line)

    def end(self) -> int:
        self.process.stdin.close()
        return self.process.wait(30)

    # ── The hand ──

    def move(self, x, y):
        return self.do(f"move {x} {y}")

    def click(self, x, y, button=0, double=False, keys=""):
        self.move(x, y)
        self.do("frames 1")
        for key in keys.split():
            self.do(f"press {key}")
        for _ in range(2 if double else 1):
            self.do(f"down {button}")
            self.do(f"up {button}")
        for key in keys.split():
            self.do(f"release {key}")
        return self.do("frames 2")

    def drag(self, *points, button=0, steps=8, keys="", drop=True):
        """Down at the first point, through the others, up at the last."""
        self.move(*points[0])
        self.do("frames 1")
        for key in keys.split():
            self.do(f"press {key}")
        self.do(f"down {button}")
        for (x0, y0), (x1, y1) in zip(points, points[1:], strict=False):
            for i in range(1, steps + 1):
                self.move(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps)
        if drop:
            self.do(f"up {button}")
        for key in keys.split():
            self.do(f"release {key}")
        return self.do("frames 2")

    def key(self, chord: str):
        """A chord such as ctrl+shift+z."""
        keys = chord.split("+")
        for key in keys:
            self.do(f"press {key}")
        for key in reversed(keys):
            self.do(f"release {key}")
        return self.do("frames 2")

    def type(self, text: str):
        return self.do(f"type {text}")

    # ── The eyes ──

    def find(self, what: str, window: str = "", nth: int = -1) -> tuple[float, float, float, float]:
        """The rectangle of a widget: by its label, or by its ids as `lamp|##row`. Of several, the last drawn."""
        for _ in range(4):  # what has just opened is drawn a frame or two later
            found = [f for f in self.do(f"find {what}")["found"] if f["visible"] and window in f["window"]]
            if found:
                break
            self.do("frames 1")
        else:
            raise Missing(what)
        self.widget = found[nth]
        return tuple(self.widget["rect"])

    def sees(self, what: str, window: str = "") -> bool:
        try:
            self.find(what, window)
            return True
        except Missing:
            return False

    def middle(self, what: str, window: str = "", nth: int = -1) -> tuple[float, float]:
        x0, y0, x1, y1 = self.find(what, window, nth)
        return (x0 + x1) / 2, (y0 + y1) / 2

    def scroll_to(self, what: str, over: tuple[float, float]):
        """Turn the wheel over a point until the widget can be seen there."""
        self.move(*over)
        for turn in [0] + [3] * 12 + [-1] * 60:
            if any(f["visible"] and f["rect"][3] - f["rect"][1] > 10 for f in self.do(f"find {what}")["found"]):
                return
            self.do(f"wheel {turn}")
            self.do("frames 2")
        raise Missing(what)

    def press(self, what: str, window: str = "", nth: int = -1, **how):
        """Click a widget."""
        return self.click(*self.middle(what, window, nth), **how)

    def fill(self, what: str, text: str):
        """Type a value into a field: Ctrl and a click open a number."""
        x0, y0, x1, y1 = self.find(what)
        self.click(x0 + 0.25 * (x1 - x0), (y0 + y1) / 2, keys="ctrl")
        self.key("ctrl+a")
        self.type(text)
        return self.key("enter")

    def on(self, object_id: str, edge=False) -> tuple[float, float]:
        """A point of the screen on an object."""
        points = self.do(f"place {object_id}").get("points")
        if not points:
            raise Missing(object_id)
        if edge or len(points) < 3:
            return tuple(points[0])
        return sum(p[0] for p in points) / len(points), sum(p[1] for p in points) / len(points)

    def idle(self, seconds=30):
        """Wait for the finished picture and for the last edit to be an undo step."""
        return self.do(f"idle {seconds}")

    def shot(self, name: str) -> Path:
        self.do("frames 2")
        path = self.out / f"{name}.png"
        self.do(f"shot {path}")
        return path

    def picture(self, name: str) -> Path:
        """The picture as the preview has it, without the interface."""
        path = self.out / f"{name}.png"
        self.do(f"picture {path}")
        return path
