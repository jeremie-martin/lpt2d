"""Things a person does with the editor, done, with what must hold after each.

    EGL_PLATFORM=surfaceless python tools/drive/scenarios.py [name ...]

Every scenario works on its own copy of `shots/` in its own folder, where its log, its screenshots and
the files it saved stay. What does not hold is printed and the rest goes on: read the log and look at the
screenshots, they say more than the checks do.
"""

from __future__ import annotations

import argparse
import json
import random
import shutil
import subprocess
import time
import traceback
from pathlib import Path

from drive import ROOT, Editor, Gone, Missing

SCENARIOS = {}


def scenario(run):
    SCENARIOS[run.__name__] = run
    return run


class Stage:
    """The folder of one scenario, and what was found wrong in it."""

    def __init__(self, name: str, out: Path, seed: int, rays: int, only="*", events=1500):
        self.folder, self.seed, self.only, self.wrong, self.checks = out / name, seed, only, [], 0
        self.events = events
        shutil.rmtree(self.folder, ignore_errors=True)
        shutil.copytree(ROOT / "shots", self.folder / "shots")
        for path in (self.folder / "shots").glob("*.json"):  # a finished picture is waited for many times
            shot = json.loads(path.read_text())
            shot["trace"]["rays"] = min(shot["trace"]["rays"], rays)
            path.write_text(json.dumps(shot, indent=2))

    def open(self, shot="two_blocks_lamps", **how) -> Editor:
        path = self.folder / "shots" / f"{shot}.json" if shot else ""
        self.editor = Editor(path, self.folder, **how)
        return self.editor

    def check(self, held, what: str):
        self.checks += 1
        if not held:
            self.wrong.append(what)
            print(f"    WRONG  {what}", flush=True)

    def note(self, what: str):
        print(f"    {what}", flush=True)


def pixels(path: Path):
    import numpy as np
    from PIL import Image

    return np.asarray(Image.open(path).convert("RGB")).astype(int)


def changed_box(before: Path, after: Path, more_than=6):
    """The share of the pixels that changed, and the rectangle they are in."""
    import numpy as np

    moved = np.abs(pixels(before) - pixels(after)).max(axis=2) > more_than
    if not moved.any():
        return 0.0, None
    y, x = np.nonzero(moved)
    return float(moved.mean()), (int(x.min()), int(y.min()), int(x.max()), int(y.max()))


def same_picture(before: Path, after: Path) -> bool:
    """Traced in other steps, lines are rounded to pixels otherwise: a few levels here and there."""
    return changed_box(before, after)[0] < 5e-4


def render(shot: Path, png: Path) -> Path:
    """The same shot by the command line."""
    subprocess.run([ROOT / "build/lpt2d-cli", "--scene", shot, "--output", png], check=True, capture_output=True, timeout=100)
    return png


def undo_all(e: Editor) -> int:
    steps = 0
    while e.state["can_undo"] and steps < 500:
        e.key("ctrl+z")
        steps += 1
    return steps


def redo_all(e: Editor) -> int:
    steps = 0
    while e.state["can_redo"] and steps < 500:
        e.key("ctrl+shift+z")
        steps += 1
    return steps


def there_and_back(s: Stage, e: Editor, what: str):
    """Undo to the start and redo to the end give the same documents (`start` is marked beforehand)."""
    e.idle(5)
    e.do("mark end")
    back = undo_all(e)
    s.check(e.do("same start")["same"], f"{what}: undoing everything ({back} steps) is not the start")
    s.check(not e.state["modified"], f"{what}: said to be modified after undoing everything")
    forth = redo_all(e)
    s.check(e.do("same end")["same"], f"{what}: redoing everything ({forth} of {back} steps) is not the end")


def tool(e: Editor, number: int):
    return e.press(f"${number}|##tool", "tools")


OBJECTS, FIELDS = (1720, 180), (1720, 700)  # over the list of objects, and over what is under the lists


def row(e: Editor, object_id: str, part="##row", **how):
    """Click an object's row in the list, or the box before it."""
    e.scroll_to(f"{object_id}|{part}", OBJECTS)
    return e.press(f"{object_id}|{part}", "objects", **how)


def go(e: Editor, chord: str, path) -> dict:
    """Ctrl+O and its like: a path typed into the dialog."""
    e.key(chord)
    e.key("ctrl+a")
    e.type(str(path))
    return e.key("enter")


@scenario
def gallery(s: Stage):
    """Every picture: opened, waited for, hovered, clicked, exported, and rendered by the command line."""
    shots = sorted((s.folder / "shots").glob(f"{s.only}.json"))
    e = s.open(shots[0].stem)
    for path in shots:
        go(e, "ctrl+o", path)
        s.check(e.state["file"] == str(path), f"{path.stem} did not open: {e.state['prompt_error']}")
        first = e.state
        done = e.idle(60)
        s.check(done["complete"] and not done["gl_errors"], f"{path.stem}: {done['gl_errors']}")
        x0, y0, w, h = done["view"]
        worst, seen = 0, set()
        for i in range(60):
            x, y = x0 + w * (0.08 + 0.84 * ((i * 7) % 60) / 60), y0 + h * (0.15 + 0.7 * i / 60)
            worst = max(worst, e.move(x, y)["worst_ms"])
            seen.add(e.state["hovered"])
        s.check(worst < 50, f"{path.stem}: a frame of {worst:.0f} ms while hovering")
        for i in range(5):
            e.click(x0 + w * (0.2 + 0.15 * i), y0 + h * (0.3 + 0.1 * i))
        s.check(not e.state["modified"], f"{path.stem}: clicking alone changed the shot")
        e.shot(path.stem)
        png = path.with_suffix(".png")
        go(e, "ctrl+e", png)
        e.idle(60)
        same = png.exists() and png.read_bytes() == render(path, path.with_suffix(".cli.png")).read_bytes()
        s.check(same, f"{path.stem}: the export is not the command line's file ({e.state['message']})")
        s.note(f"{path.stem:18} first {first['first_picture_s']:.2f} s, finished {done['finished_s']:.1f} s, worst frame hovering "
               f"{worst:.0f} ms, objects hovered {len(seen - {''})}, {done['resident_mb']:.0f} MB")
    e.end()


@scenario
def selecting(s: Stage):
    """Click, hover, several at once, a box, groups and their members, from the picture and from the list."""
    e = s.open()
    e.do("mark start")
    e.idle(20)
    e.move(*e.on("ball"))
    s.check(e.do("frames 2")["hovered"] == "ball", f"over the ball {e.state['hovered']!r} is hovered")
    e.shot("hover")
    e.click(*e.on("ball"))
    s.check(e.state["selection"] == ["ball"], "clicking the ball does not select it")
    e.shot("one")
    e.click(*e.on("lamp_top"), keys="shift")
    s.check(sorted(e.state["selection"]) == ["ball", "lamp_top"], f"shift click: {e.state['selection']}")
    e.shot("two")
    e.key("ctrl+g")
    group = e.state["selection"]
    s.check(len(group) == 1, f"grouping gives {group}")
    e.idle(5)
    e.shot("group")
    e.click(*e.on("ball"), double=True)
    s.check(e.state["group"] == group[0], "a double click does not enter the group")
    e.click(*e.on("ball"))
    s.check(e.state["selection"] == [f"{group[0]}/ball"], f"a member: {e.state['selection']}")
    e.shot("member")
    x, y = e.on("ball")
    e.drag((x, y), (x + 80, y - 60))
    e.key("esc")
    e.key("esc")
    s.check(e.state["group"] == "" and not e.state["selection"], "two Escapes do not leave the group")
    e.click(*e.on("ball"))
    e.key("ctrl+shift+g")
    s.check(len(e.state["selection"]) == 2, f"ungrouping leaves {e.state['selection']}")
    e.key("esc")
    x0, y0, w, h = e.state["view"]
    e.drag((x0 + 5, y0 + h - 10), (x0 + w * 0.45, y0 + h * 0.4))
    e.shot("box")
    s.check("ball" in e.state["selection"], f"a box round the ball: {e.state['selection']}")
    e.key("ctrl+a")
    s.check(len(e.state["selection"]) == e.state["objects"], f"all: {len(e.state['selection'])} of {e.state['objects']}")
    e.shot("all")
    e.key("esc")
    row(e, "lamp_top")
    s.check(e.state["selection"] == ["lamp_top"], "a row does not select its lamp")
    row(e, "lamp_top", "##shown")
    e.idle(20)
    s.check(e.state["hidden"] == ["lamp_top"], "its box does not hide it")
    e.shot("hidden")
    e.key("alt+h")
    s.check(not e.state["hidden"], "Alt+H does not show it")
    there_and_back(s, e, "selecting")
    e.end()


@scenario
def keyboard(s: Stage):
    """After each kind of action, on an English and on a French keyboard: 0 brings the frame back and Ctrl+Z takes the edit back."""
    e = s.open()
    e.do("mark start")
    x0, y0, width, height = e.state["view"]
    middle = x0 + width / 2, y0 + height / 2

    def field(tab, label, how):
        def act():
            e.key(tab)
            if tab == "1":
                row(e, "lamp_left")
            left, top, right, bottom = e.find(label)
            at = left + 0.3 * (right - left), (top + bottom) / 2
            if how == "dragged":
                e.drag(at, (at[0] + 40, at[1]))
            elif how == "double click":
                e.click(*at, double=True)
            else:  # typed into and left so
                e.click(*at, keys="" if label == "Id" else "ctrl")
                e.key("ctrl+a")
                e.type("0.7")
        return act

    def moved():
        x, y = e.on("lamp_left")
        e.drag((x, y), (x + 40, y + 10))

    actions = {
        "a lamp moved": moved,
        "a lamp clicked": lambda: e.click(*e.on("lamp_left")),
        "a row clicked": lambda: (e.key("1"), row(e, "lamp_top")),
        "a disc drawn": lambda: (tool(e, 3), e.drag(middle, (middle[0] + 40, middle[1]))),
        "the menu of a lamp left": lambda: (e.click(*e.on("lamp_left"), button=1), e.key("esc")),
        "a comparison ended": lambda: (e.press("Compare"), e.press("Last Saved"), e.key("esc")),
        "Super+A of the window manager": lambda: (moved(), e.do("lose super")),
        "Super+Shift+S of the window manager": lambda: (moved(), e.do("lose super shift")),
        "a neon being drawn": lambda: (moved(), tool(e, 10), *(e.click(middle[0] + 60 * i, middle[1] + 40) for i in range(3))),
    }
    for tab, label in (("3", "Exposure"), ("1", "Intensity"), ("1", "Id")):
        for how in ("dragged", "double click", "typed"):
            actions[f"{label} {how}"] = field(tab, label, how)
    for keys in ("english", "french"):
        e.do(f"keyboard {keys}")
        for zero in ("0", "shift+0"):
            for name, act in actions.items():
                act()
                if zero == "0":
                    e.move(*middle)
                    e.do("wheel 2")
                    e.do("frames 2")
                else:
                    e.drag(middle, (middle[0] + 60, middle[1]), button=2)
                s.check(e.state["free_view"], f"{keys}, {name}: the view does not move")
                e.key(zero)
                s.check(not e.state["free_view"], f"{keys}, {name}: {zero} does not bring the frame back")
                e.idle(1)
                for _ in range(8):
                    e.key("ctrl+z")
                s.check(e.do("same start")["same"], f"{keys}, {name}: Ctrl+Z does not take it back")
                e.key("esc")
                e.key("esc")
        for number, tab in enumerate(("scene", "lamps", "look", "shot"), 1):
            e.key(str(number))
            s.check(e.state["tab"] == tab, f"{keys}: {number} does not open the tab {tab}")
    e.end()


@scenario
def materials(s: Stage):
    """A material changed, shared, separated, dragged; the picture changes inside what wears it and nowhere else."""
    e = s.open()
    e.do("mark start")
    e.idle(20)
    before = e.picture("before")
    e.click(*e.on("ball"))
    s.check(e.state["material"] == "ball_glass", f"the ball shows {e.state['material']}")
    e.scroll_to("More", FIELDS)
    e.press("More")
    e.scroll_to("Fill", FIELDS)
    e.fill("Fill", "0.4")
    e.shot("fill")
    done = e.idle(20)
    s.note(f"fill: finished again after {done['finished_s']:.1f} s")
    share, box = changed_box(before, e.picture("after"))
    xs, ys = zip(*[(p[0], p[1]) for p in e.do("place ball")["points"]], strict=True)
    x0, y0, w, h = e.state["view"]
    cx, cy, zoom = e.state["camera"]
    wide = e.state["picture"][0]
    saved = json.loads((s.folder / "shots/two_blocks_lamps.json").read_text())
    bounds = saved["camera"].get("bounds")
    if bounds and box:
        left = x0 + w / 2 + (bounds["min"][0] - cx) * zoom if isinstance(bounds, dict) else x0 + w / 2 + (bounds[0] - cx) * zoom
        scale = wide / (e.state["view"][2] * 0.9)
        s.note(f"fill of the ball: {100 * share:.1f} % of the pixels changed, in {box}; the ball spans "
               f"{(min(xs) - left) * scale:.0f}..{(max(xs) - left) * scale:.0f}")
    s.check(0 < share < 0.2, f"a fill changed {100 * share:.1f} % of the picture")
    e.key("ctrl+z")
    e.idle(20)
    s.check(same_picture(before, e.picture("undone")), "undoing the fill does not give the picture back")

    # Shared: give the ball the rose glass, then its own copy again.
    e.key("esc")
    x, y = e.middle("rose_glass|##row", "materials")
    bx, by = e.on("ball")
    e.drag((x - 100, y), (bx, by), drop=False)
    e.shot("dragging")
    e.do("up 0")
    e.do("frames 2")
    s.check(e.state["material"] == "rose_glass" and e.state["selection"] == ["ball"], f"dropped: {e.state['material']}, {e.state['message']}")
    e.shot("shared")
    e.scroll_to("Separate", FIELDS)
    e.press("Separate")
    s.check(e.state["material"] not in ("rose_glass", "ball_glass"), f"separated: {e.state['material']}")
    e.idle(20)
    e.shot("separated")
    for kind in ("Mirror", "Splitter", "Diffuse", "Absorber", "Glass"):
        e.scroll_to("Kind", FIELDS)
        e.press("Kind")
        e.press(kind, "Combo")
        e.idle(20)
        s.check(not e.state["fault"] and not e.state["message_is_error"], f"{kind}: {e.state['fault']} {e.state['message']}")
        e.shot(f"kind_{kind}")
    e.key("n")
    e.key("shift+n")
    there_and_back(s, e, "materials")
    e.end()


@scenario
def tools(s: Stage):
    """Every tool of the bar; what is drawn moved, turned, scaled, duplicated, erased; all of it undone and redone."""
    e = s.open("")
    e.do("mark start")
    x0, y0, w, h = e.state["view"]

    def at(u, v):
        return x0 + w * u, y0 + h * v

    count = e.state["objects"]
    spots = {3: (0.2, 0.3), 4: (0.35, 0.3), 5: (0.5, 0.3), 6: (0.65, 0.3), 8: (0.3, 0.6), 9: (0.45, 0.6), 11: (0.6, 0.6)}
    for number, (u, v) in spots.items():
        tool(e, number)
        if number in (3, 8):
            e.move(*at(u, v))
            e.shot(f"tool_{number}")
        e.drag(at(u, v), at(u + 0.06, v + 0.07))
        s.check(e.state["objects"] == count + 1, f"tool {number} added {e.state['objects'] - count} objects")
        s.check(e.state["tool"] == "Select", f"after tool {number} the tool is {e.state['tool']}")
        count = e.state["objects"]
        e.idle(3)
        s.check(e.state["selection"], f"what tool {number} drew is not selected")
        s.check(not e.state["message_is_error"], f"tool {number}: {e.state['message']}")
        s.check(not e.state["fault"], f"tool {number} made what cannot be saved: {e.state['fault']}")
    tool(e, 7)
    for u, v in ((0.75, 0.6), (0.85, 0.6), (0.85, 0.75), (0.75, 0.75)):
        e.click(*at(u, v))
        e.do("frames 40")
    e.shot("path_open")
    e.click(*at(0.75, 0.6))
    s.check(e.state["objects"] == count + 1, "clicking the first point does not close the path")
    e.idle(3)
    count = e.state["objects"]
    path = e.state["selection"][0]
    e.shot("drawn")
    middle = e.on(path)
    e.drag(middle, (middle[0] - 60, middle[1] - 40))
    e.idle(3)
    for key, typed in (("g", "0.1"), ("r", "45"), ("s", "0.5")):
        e.move(*at(0.5, 0.5))
        e.key(key)
        for c in typed:
            e.do(f"press {c}")
            e.do(f"release {c}")
        e.shot(f"transform_{key}")
        e.key("enter")
        s.check(e.state["action"] == "", f"{key} does not end with Enter")
        e.idle(3)
    e.key("g")
    e.do("mark before")
    e.move(*at(0.2, 0.2))
    e.key("esc")
    s.check(e.do("same before")["same"], "Escape does not put a move back")
    e.key("ctrl+d")
    e.move(*at(0.5, 0.75))
    e.click(*at(0.5, 0.75))
    s.check(e.state["objects"] == count + 1, "no copy")
    e.key("ctrl+c")
    e.key("ctrl+v")
    s.check(e.state["objects"] == count + 2, "nothing pasted")
    e.key("del")
    s.check(e.state["objects"] == count + 1, "nothing deleted")
    e.idle(3)
    tool(e, 1)
    e.drag(at(0.15, 0.3), at(0.7, 0.32), steps=20)
    s.note(f"the eraser: {e.state['message']}")
    s.check(e.state["objects"] < count + 1, "the eraser takes nothing")
    tool(e, 2)
    e.drag(at(0.2, 0.2), at(0.5, 0.5), drop=False)
    e.shot("measure")
    e.do("up 0")
    e.key("q")
    there_and_back(s, e, "tools")
    e.end()


@scenario
def neon(s: Stage):
    """Neons drawn open, curved and closed; their fields, alone and in a group; saved, opened again, and by the command line."""
    e = s.open("two_blocks_ring")
    e.do("mark start")
    e.idle(20)
    x0, y0, w, h = e.state["view"]

    def at(u, v):
        return x0 + w * u, y0 + h * v


    def draw(*points, curved=False, close=False):
        tool(e, 10)
        for i, p in enumerate(points):
            if curved and 0 < i < len(points) - 1:
                e.drag(at(*p), at(p[0] + 0.03, p[1]))
            else:
                e.click(*at(*p))
            e.do("frames 60")
            time.sleep(0.35)  # two quick clicks are a double one
        if close:
            e.click(*at(*points[0]))
        else:
            e.key("enter")
        s.check(len(e.state["selection"]) == 1 and e.state["tool"] == "Select", f"no neon: {e.state['message']}")
        done = e.idle(20)
        s.check(not done["fault"] and not done["message_is_error"], f"{done['fault']} {done['message']}")
        return done["selection"][0]

    straight = draw((0.12, 0.3), (0.22, 0.36))
    curve = draw((0.12, 0.5), (0.2, 0.42), (0.28, 0.55), (0.36, 0.45), curved=True)
    ring = draw((0.7, 0.3), (0.8, 0.3), (0.75, 0.42), close=True)
    e.shot("drawn")
    e.click(*e.on(curve, edge=True))
    s.check(e.state["selection"] == [curve], f"a click on the neon selects {e.state['selection']}")
    for field, values in (("Width", ("0.05", "0", "nan")), ("Reach", ("0.2", "0", "inf")), ("Glow", ("5", "0")), ("Intensity", ("2", "0", "0.4"))):
        for value in values:
            e.scroll_to(field, FIELDS)
            e.fill(field, value)
            done = e.idle(20)
            s.check(not done["fault"] and not done["message_is_error"], f"{field} {value}: {done['fault']} {done['message']}")
            if value == values[0]:
                e.shot(f"field_{field}")
        e.key("ctrl+z")
    for key, typed in (("g", "0.1"), ("r", "30"), ("s", "1.5")):
        e.key(key)
        for c in typed:
            e.do(f"press {c}")
            e.do(f"release {c}")
        e.key("enter")
        e.idle(10)
    e.shot("moved")
    e.click(*e.on(ring, edge=True), keys="shift")
    e.key("ctrl+g")
    e.idle(10)
    for key, typed in (("r", "20"), ("s", "0.7")):
        e.key(key)
        for c in typed:
            e.do(f"press {c}")
            e.do(f"release {c}")
        e.key("enter")
        e.idle(10)
    s.check(not e.state["fault"] and not e.state["message_is_error"], f"in a group: {e.state['message']}")
    if e.sees("Scale|$0"):
        e.fill("Scale|$0", "1.4")
        e.idle(10)
    e.shot("group")
    e.key("2")
    e.scroll_to(f"lamps|$0||{straight}|S", OBJECTS)
    e.press(f"lamps|$0||{straight}|S")
    e.idle(10)
    s.check(e.state["solo"] == straight, f"solo: {e.state['solo']}")
    e.shot("solo")
    e.press(f"lamps|$0||{straight}|S")
    e.key("1")
    row(e, straight, "##shown")
    e.idle(10)
    s.check(e.state["hidden"] == [straight], "hidden")
    e.key("alt+h")
    e.key("esc")
    there_and_back(s, e, "neon")
    path, png = s.folder / "shots/neon.json", s.folder / "neon.png"
    go(e, "ctrl+shift+s", path)
    s.check(path.exists(), f"not saved: {e.state['prompt_error']}")
    e.do("mark saved")
    go(e, "ctrl+o", path)
    s.check(e.do("same saved")["same"], "opened again it is another shot")
    e.idle(20)
    shown = e.picture("screen")
    go(e, "ctrl+e", png)
    e.idle(30)
    s.check(png.exists() and png.read_bytes() == render(path, s.folder / "cli.png").read_bytes(), "the export is not the command line's file")
    s.check(same_picture(shown, s.folder / "cli.png"), f"the screen is not the command line's picture: {changed_box(shown, s.folder / 'cli.png')}")
    e.end()


@scenario
def lamps(s: Stage):
    """The Lamps tab: solo, colour, brightness, who lights the frame; the wheel with Shift."""
    e = s.open()
    e.do("mark start")
    e.idle(20)
    before = e.picture("before")
    e.key("2")
    e.shot("tab")
    e.press("S", nth=0)
    e.idle(20)
    s.check(e.state["solo"] and not e.state["modified"], "solo")
    e.shot("solo")
    e.press("S", nth=0)
    e.idle(20)
    s.check(same_picture(before, e.picture("after_solo")), "the picture after a solo is another one")
    e.press("Who lights the frame?")
    e.idle(30)
    e.shot("shares")
    s.note(e.state["message"])
    x0, y0, x1, y1 = e.find("##brightness", nth=0)
    worst = 0
    e.move(x0 + 0.8 * (x1 - x0), (y0 + y1) / 2)
    e.do("down 0")
    for i in range(40):
        worst = max(worst, e.move(x0 + (0.8 - 0.01 * i) * (x1 - x0), (y0 + y1) / 2)["worst_ms"])
    e.do("up 0")
    s.check(worst < 50, f"a frame of {worst:.0f} ms while dragging a brightness")
    s.note(f"dragging a brightness: worst frame {worst:.0f} ms, finished {e.idle(30)['finished_s']:.1f} s after it")
    e.press("lamps|$0||sun|##colour")
    e.shot("colour")
    e.press("Lamp", "Popup")
    e.shot("lamp_list")
    e.key("esc")
    e.key("esc")
    e.click(*e.on("lamp_top"))
    e.do("press shift")
    for _ in range(5):
        e.do("wheel 1")
    e.do("release shift")
    e.idle(20)
    e.shot("wheel")
    there_and_back(s, e, "lamps")
    e.end()


@scenario
def look(s: Stage):
    """The whole Look tab: each slider dragged, typed into and reset; styles and presets hovered, then left alone."""
    e = s.open()
    e.do("mark start")
    e.idle(20)
    before = e.picture("before")
    e.key("3")
    e.shot("tab")
    for menu in ("Film style", "Preset"):
        e.press(menu)
        x0, top, x1, y1 = next(box for _, window, box in e.do("items")["items"] if "Combo" in window)
        worst = 0
        for i in range(20):
            worst = max(worst, e.move((x0 + x1) / 2, top + (y1 - top) * (i + 0.5) / 20)["worst_ms"])
        s.note(f"{menu}: worst frame {worst:.0f} ms while hovering its list")
        s.check(worst < 50, f"{menu}: a frame of {worst:.0f} ms while hovering its list")
        s.check(not e.state["modified"], f"hovering {menu} changed the shot")
        e.shot("hover_" + menu.split()[0])
        e.key("esc")
        e.move(700, 500)
        e.do("frames 3")
        s.check(changed_box(before, e.picture("left"), 0)[0] == 0, f"the picture stays changed after leaving {menu}")
    for name in ("Exposure", "Warmth", "Tint", "Glow", "Spread", "Depth", "White", "Softness", "Saturation", "Opacity"):
        e.scroll_to(name, FIELDS)
        x0, y0, x1, y1 = e.find(name)
        y = (y0 + y1) / 2
        e.do("mark untouched")
        e.move(x0 + 0.3 * (x1 - x0) * 0.6, y)
        e.do("down 0")
        worst = max(e.move(x0 + (0.18 + 0.02 * i) * (x1 - x0), y)["worst_ms"] for i in range(15))
        e.do("up 0")
        s.check(worst < 50, f"{name}: a frame of {worst:.0f} ms while dragged")
        s.check(not e.do("same untouched")["same"], f"dragging {name} changes nothing")
        e.idle(5)
    e.shot("dragged")
    e.press("Reset")
    e.idle(5)
    e.shot("reset")
    e.scroll_to("Exposure", FIELDS)
    e.press("Suggest")
    e.idle(5)
    s.note(f"suggested; {e.state['message']}")
    there_and_back(s, e, "look")
    e.end()


@scenario
def view(s: Stage):
    """Zoom, pan, free view and back, the window at many sizes, other canvases, the windows of help and statistics."""
    e = s.open()
    e.do("mark start")
    e.idle(20)
    before = e.picture("before")
    x0, y0, w, h = e.state["view"]
    e.move(x0 + w / 2, y0 + h / 2)
    worst = max(e.do("wheel 1")["worst_ms"] for _ in range(20))
    s.check(e.state["free_view"], "the wheel does not zoom")
    s.note(f"zoom: worst frame {worst:.0f} ms, finished {e.idle(30)['finished_s']:.1f} s after")
    s.check(worst < 50, f"a frame of {worst:.0f} ms while zooming")
    e.shot("zoomed")
    e.drag((900, 500), (600, 300), button=1)
    e.idle(20)
    e.shot("panned")
    e.key("0")
    e.idle(20)
    s.check(not e.state["free_view"], "0 does not go back to the frame")
    s.check(same_picture(before, e.picture("back")), "the frame is another picture after a free view")
    e.key("home")
    e.idle(10)
    e.shot("scene")
    e.key("0")
    for wide, high in ((1280, 720), (800, 600), (640, 400), (400, 300), (120, 90), (1, 1), (3000, 700), (2560, 1440)):
        e.do(f"size {wide} {high}")
        e.idle(10)
        s.check(not e.state["message_is_error"], f"{wide} x {high}: {e.state['message']}")
        if wide > 100:
            e.shot(f"window_{wide}x{high}")
            for key in ("2", "3", "4", "1"):
                e.key(key)
                if (wide, high) == (800, 600):
                    e.shot(f"window_800_tab{key}")
    e.do("size 1920 1080")
    e.key("f1")
    e.shot("help")
    e.key("f1")
    e.key("f2")
    e.idle(5)
    e.shot("statistics")
    e.key("f2")
    s.check(not e.state["modified"], "looking changed the shot")
    e.key("4")
    for size in ("1080 x 1920", "3840 x 2160", "1280 x 720"):
        e.press("Standard sizes")
        e.press(size)
        done = e.idle(60)
        e.shot("canvas_" + size.replace(" ", ""))
        s.check(done["picture"] == [int(n) for n in size.split(" x ")], f"canvas {size}: the picture is {done['picture']}")
        s.note(f"canvas {size}: finished in {done['finished_s']:.1f} s, worst frame {done['worst_ms']:.0f} ms")
    there_and_back(s, e, "view")
    e.end()


@scenario
def files(s: Stage):
    """Save, versions, switching with changes and each answer, comparing, renaming, the trash."""
    e = s.open()
    shots = s.folder / "shots"
    base = shots / "two_blocks_lamps.json"
    original = base.read_bytes()
    e.idle(20)
    before = e.picture("before")

    def edit(more="]"):
        e.key(more)
        return e.idle(20)

    edit()
    s.check(e.state["modified"] and e.state["title"].endswith("*  -  lpt2d"), "an edit is not told in the title")
    e.key("ctrl+s")
    e.shot("save_asks")
    s.check(base.read_bytes() == original, "Ctrl+S wrote before the answer")
    e.press("Cancel")
    e.key("ctrl+alt+s")
    e.idle(20)
    first = shots / "two_blocks_lamps_v001.json"
    s.check(e.state["file"] == str(first) and first.exists() and not e.state["modified"], f"a version: {e.state['message']}")
    e.do(f"write {s.folder / 'memory.json'}")
    s.check((s.folder / "memory.json").read_bytes() == first.read_bytes(), "the file is not the document")
    s.check(base.read_bytes() == original, "saving a version changed the first file")
    e.shot("strip")
    edit()
    row = f"{base}|version"
    e.press(row)
    s.check(e.state["prompt"] == "unsaved", f"no question before switching: {e.state['prompt']!r}")
    e.shot("unsaved")
    e.key("esc")
    s.check(e.state["file"] == str(first) and e.state["modified"], "Escape did not stay")
    e.press(row)
    e.press("Discard")
    e.idle(20)
    s.check(e.state["file"] == str(base) and not e.state["modified"], "Discard did not switch")
    s.check(same_picture(before, e.picture("again")), "the first file gives another picture now")
    e.press(f"{first}|version")
    edit()
    e.press(row)
    e.press("Save")
    s.check(e.state["file"] == str(base), "Save did not go on")
    e.press(f"{first}|version")
    edit()
    e.press(row)
    e.key("enter")
    second = shots / "two_blocks_lamps_v002.json"
    s.check(second.exists() and e.state["file"] == str(base), "Enter did not save a version and go on")

    e.press("Compare")
    e.shot("compare_menu")
    e.press(first.name)
    done = e.idle(40)
    s.check(done["comparing"] == str(first), "no comparison")
    e.shot("wipe")
    x0, y0, w, h = e.state["view"]
    e.drag((x0 + w / 2, y0 + h / 2), (x0 + w / 4, y0 + h / 2))
    e.shot("wiped")
    e.press("Side by side")
    e.do("wheel 1")
    e.idle(20)
    e.shot("side_by_side")
    e.key("esc")
    s.check(not e.state["comparing"], "Escape does not end the comparison")
    edit()
    e.press("Compare")
    e.press("Last Saved")
    e.idle(20)
    e.shot("last_saved")
    e.key("esc")

    e.press(f"{second}|version", button=1)
    e.shot("version_menu")
    e.press("Rename...")
    e.key("ctrl+a")
    e.type("two_blocks_lamps_v007")
    e.key("enter")
    s.check((shots / "two_blocks_lamps_v007.json").exists() and not second.exists(), f"rename: {e.state['prompt_error']}")
    e.do("frames 5")
    e.press(f"{shots / 'two_blocks_lamps_v007.json'}|version", button=1)
    e.press("Move to Trash...")
    e.shot("trash")
    e.press("Move to Trash")
    s.check(not (shots / "two_blocks_lamps_v007.json").exists(), f"trash: {e.state['prompt_error']}")
    s.check(list((s.folder / "home").rglob("two_blocks_lamps_v007.json")), "what was thrown away is not in the trash")
    s.check(e.state["modified"], "the edits went with the thrown file")
    e.do("close")
    s.check(e.state["prompt"] == "unsaved", "closing the window asks nothing")
    e.press("Cancel")
    go(e, "ctrl+shift+s", shots / "mine")
    s.check((shots / "mine.json").exists() and e.state["file"] == str(shots / "mine.json"), f"save as: {e.state['prompt_error']}")
    e.key("ctrl+o")
    e.idle(20)
    e.shot("open")
    e.key("esc")
    try:
        e.do("close")
        s.check(False, "closing with nothing to save does not close")
    except Gone:
        s.check(e.process.returncode == 0, f"left with {e.process.returncode}")


@scenario
def bad_files(s: Stage):
    """Broken, missing, foreign, unreadable and read-only files, folders that go, a file changed meanwhile."""
    shots = s.folder / "shots"
    good = (shots / "swell.json").read_text()
    (shots / "cut.json").write_text(good[: len(good) // 2])
    (shots / "empty.json").write_text("")
    (shots / "other.json").write_text('{"hello": [1, 2]}')
    (shots / "list.json").write_text("[1, 2, 3]")
    (shots / "old.json").write_text(good.replace('"version": 18', '"version": 11'))
    (shots / "new.json").write_text(good.replace('"version": 18', '"version": 99'))
    (shots / "binary.json").write_bytes(bytes(range(256)) * 40)
    (shots / "folder.json").mkdir()
    (shots / "closed.json").write_text(good)
    (shots / "closed.json").chmod(0)
    (shots / "link.json").symlink_to(shots / "nowhere.json")
    huge = json.loads(good)
    huge["trace"]["rays"] = 10**30
    (shots / "rays.json").write_text(json.dumps(huge))
    e = s.open()
    e.do("mark start")
    e.idle(20)
    for name in ("cut", "empty", "other", "list", "old", "new", "binary", "folder", "closed", "link", "rays", "missing"):
        go(e, "ctrl+o", shots / f"{name}.json")
        s.check(e.state["prompt"] == "open" and (e.state["prompt_error"] or name == "folder"), f"{name}: {e.state['prompt']!r} {e.state['prompt_error']!r}")
        s.note(f"{name}: {e.state['prompt_error']}")
        s.check(e.do("same start")["same"], f"{name} changed the shot")
        if name in ("cut", "old"):
            e.shot(f"bad_{name}")
        e.key("esc")
        if name not in ("folder", "missing"):
            e.do(f"drop {shots / name}.json")
            s.check(e.state["message_is_error"], f"dropping {name} says nothing")
    e.key("ctrl+o")
    e.idle(20)
    e.shot("browser")
    e.key("esc")

    # A folder that cannot be written to, then one that is gone.
    e.key("]")
    e.idle(5)
    shots.chmod(0o555)
    e.key("ctrl+alt+s")
    s.check(e.state["message_is_error"] and e.state["modified"], f"a read-only folder: {e.state['message']}")
    s.note(e.state["message"])
    e.shot("read_only")
    shots.chmod(0o755)
    base = shots / "two_blocks_lamps.json"
    theirs = json.loads(base.read_text())
    theirs["name"] = "theirs"
    base.write_text(json.dumps(theirs))
    e.key("ctrl+s")
    e.shot("changed_meanwhile")
    s.check(json.loads(base.read_text()) == theirs, "a file changed meanwhile was written over without a question")
    e.key("esc")
    shutil.move(shots, s.folder / "gone")
    e.do("frames 20")
    time.sleep(2.1)
    e.idle(5)
    e.key("]")
    e.key("ctrl+alt+s")
    s.check(e.state["message_is_error"] or e.state["prompt"], f"a folder that is gone: {e.state['message']}")
    s.note(e.state["message"])
    e.shot("folder_gone")
    s.check(not e.state["gl_errors"], "GL")
    e.key("esc")
    e.key("ctrl+q")
    s.check(e.state["prompt"] == "unsaved", "quitting with changes asks nothing")
    try:
        e.press("Discard")
        s.check(False, "Discard does not quit")
    except Gone:
        s.check(e.process.returncode == 0, f"left with {e.process.returncode}")


@scenario
def extremes(s: Stage):
    """An empty scene, a crowded one, absurd numbers and letters typed into fields."""
    shots = s.folder / "shots"
    shot = json.loads((shots / "two_blocks_lamps.json").read_text())
    e = s.open()
    e.idle(20)
    e.key("ctrl+a")
    e.key("del")
    done = e.idle(10)
    s.check(done["objects"] == 0 and done["complete"] and not done["message_is_error"], f"an empty scene: {done['message']}")
    e.shot("empty")
    for key in ("home", "f", "0", "2", "3", "4", "1"):
        e.key(key)
        s.check(not e.do("frames 3")["message_is_error"], f"{key} in an empty scene: {e.state['message']}")
    e.key("ctrl+z")
    e.idle(20)

    e.click(*e.on("ball"))
    e.do("mark start")
    for value in ("nan", "inf", "-1", "0", "1e30", "1e-30", "abc", "", "999999999999999999999999", "0.33"):
        e.fill("Radius", value)
        done = e.idle(10)
        s.check(not done["fault"] and not done["message_is_error"], f"radius {value!r}: {done['fault']} {done['message']}")
    e.shot("radius")
    for value in ("nan", "inf", "1e30", "0"):
        e.scroll_to("Centre|$0", FIELDS)
        e.fill("Centre|$0", value)
        done = e.idle(10)
        s.check(not done["fault"] and not done["message_is_error"], f"centre {value}: {done['fault']} {done['message']}")
        s.note(f"centre {value}: {done['message']} finished {done['finished_s']:.1f} s, worst frame {done['worst_ms']:.0f} ms")
        e.shot(f"centre_{value}")
    e.do("frames 2")
    # A name typed where every letter is a shortcut.
    e.scroll_to("Id", FIELDS)
    x0, y0, x1, y1 = e.find("Id")
    e.click(x0 + 20, (y0 + y1) / 2)
    e.key("ctrl+a")
    objects = e.state["objects"]
    for c in "xgqnhm123[]":
        e.do(f"press {c}")
        e.type(c)
        e.do(f"release {c}")
    e.key("backspace")
    s.check(e.state["objects"] == objects and e.state["tool"] == "Select" and e.state["tab"] == "scene", "typing a name worked as shortcuts")
    e.key("enter")
    s.check(e.state["selection"] == ["xgqnhm123["], f"renamed to {e.state['selection']}")
    e.key("4")
    for name, value in (("Rays", "99999999999999999999"), ("Rays", "-5"), ("Depth", "0"), ("Depth", "99999999"), ("Intensity", "1e30"), ("Intensity", "nan"),
                        ("Intensity", "0")):
        e.idle(2)
        e.do("mark here")
        e.scroll_to(name, FIELDS)
        e.fill(name, value)
        done = e.idle(2)
        s.check(not done["fault"] and not done["message_is_error"], f"{name} {value}: {done['fault']} {done['message']}")
        s.check(done["worst_ms"] < 200, f"{name} {value}: a frame of {done['worst_ms']:.0f} ms")
        e.key("ctrl+z")
        s.check(e.do("same here")["same"] or value in ("-5", "0", "nan"), f"{name} {value}: one undo is not enough")
    # Denoised and back, in one undo.
    e.idle(5)
    e.do("mark here")
    e.scroll_to("Denoise", FIELDS)
    e.press("Denoise")
    done = e.idle(5)
    s.check(not done["fault"] and not e.do("same here")["same"], f"denoise: {done['fault']}")
    e.key("ctrl+z")
    s.check(e.do("same here")["same"], "denoise: one undo is not enough")
    x0, y0, x1, y1 = e.find("Size|$0")
    for value in ("1", "16384"):
        e.click((x0 + x1) / 2, (y0 + y1) / 2)
        e.key("ctrl+a")
        e.type(value)
        e.key("enter")
        done = e.idle(20)
        s.note(f"canvas width {value}: {done['picture']} {done['message']} {done['resident_mb']:.0f} MB, worst {done['worst_ms']:.0f} ms")
        s.check(not done["message_is_error"] or "cannot hold" in done["message"], f"canvas width {value}: {done['message']}")
        e.shot(f"canvas_{value}")
    undo_all(e)
    e.do("write " + str(s.folder / "back.json"))
    s.check((s.folder / "back.json").read_text() == json.dumps(shot, indent=2) or
            json.loads((s.folder / "back.json").read_text()) == shot, "undoing everything is not the file")

    crowd = json.loads(json.dumps(shot))
    crowd["name"] = "crowd"
    ball = next(x for x in crowd["shapes"] if x["id"] == "ball")
    for i in range(900):
        crowd["shapes"].append({**ball, "id": f"bead_{i}", "center": [-1.7 + 0.06 * (i % 55), -0.9 + 0.1 * (i // 55)], "radius": 0.02})
    (shots / "crowd.json").write_text(json.dumps(crowd))
    go(e, "ctrl+o", shots / "crowd.json")
    if e.state["prompt"] == "unsaved":
        e.press("Discard")
    done = e.idle(60)
    s.check(done["objects"] > 900, f"the crowd did not open: {done['prompt_error']}")
    x0, y0, w, h = done["view"]
    worst = max(e.move(x0 + w * (0.1 + 0.8 * i / 40), y0 + h * (0.3 + 0.4 * i / 40))["worst_ms"] for i in range(40))
    s.note(f"900 beads: finished in {done['finished_s']:.1f} s; worst frame hovering {worst:.0f} ms")
    s.check(worst < 50, f"900 beads: a frame of {worst:.0f} ms while hovering")
    e.key("ctrl+a")
    worst = max(e.move(x0 + w * (0.1 + 0.8 * i / 10), y0 + h * 0.5)["worst_ms"] for i in range(10))
    s.note(f"900 beads selected: worst frame {worst:.0f} ms")
    s.check(worst < 50, f"900 beads selected: a frame of {worst:.0f} ms while hovering")
    e.shot("crowd")
    worst = 0
    e.key("g")
    worst = max(e.move(x0 + w * (0.1 + 0.8 * i / 20), y0 + h * 0.5)["worst_ms"] for i in range(20))
    e.key("esc")
    s.note(f"900 beads moved: worst frame {worst:.0f} ms")
    s.check(worst < 50, f"900 beads moved: a frame of {worst:.0f} ms")
    e.end()


@scenario
def nonsense(s: Stage):
    """Fast, meaningless input, the same for a seed: no crash, a document that can be saved, undo that restores."""
    rng = random.Random(s.seed)
    shot = rng.choice(sorted(p.stem for p in (s.folder / "shots").glob("*.json")))
    e = s.open(shot, size=(1280, 720))
    e.do("mark start")
    s.note(f"seed {s.seed}, {shot}")
    keys = ["ctrl+z", "ctrl+shift+z", "ctrl+d", "ctrl+c", "ctrl+v", "ctrl+x", "del", "ctrl+a", "ctrl+g", "ctrl+shift+g", "g", "r", "s", "n", "j",
            "h", "alt+h", "0", "home", "f", "c", "v", "x", "q", "m", "tab", "1", "2", "3", "4", "[", "]", "esc", "enter", "space", "a", "backspace",
            "f1", "f2", "5", "-", "y"]
    worst, memory = 0, e.state["resident_mb"]
    faults = set()
    for i in range(s.events):
        x, y = rng.uniform(0, 1280), rng.uniform(0, 720)
        if i % 20 == 0:  # long enough for what was done to be a step of its own
            time.sleep(0.32)
            e.do("frames 2")
        kind = rng.random()
        if kind < 0.3:
            e.do(f"move {x:.0f} {y:.0f}")
            e.do(f"down {rng.choice([0, 0, 0, 0, 1, 2])}")
        elif kind < 0.55:
            for button in range(3):
                e.do(f"up {button}")
        elif kind < 0.7:
            e.do(f"move {x:.0f} {y:.0f}")
        elif kind < 0.75:
            e.do(f"wheel {rng.choice([-3, -1, 1, 3])}")
        elif kind < 0.78:
            e.type(rng.choice(["1e9", "-3", "abc", "0", "nan", "0.5"]))
        elif kind < 0.79:
            e.do(f"size {rng.randint(200, 1600)} {rng.randint(150, 900)}")
        else:
            e.key(rng.choice(keys))
        state = e.state
        worst = max(worst, state["worst_ms"])
        if state["gl_errors"]:
            s.check(False, f"event {i}: {state['gl_errors']}")
        if state["fault"] and state["fault"] not in faults:
            faults.add(state["fault"])
            s.note(f"event {i}: cannot be saved: {state['fault']}")
        if state["message_is_error"] and state["message"] not in faults:
            faults.add(state["message"])
            s.note(f"event {i}: {state['message']}")
        if state["prompt"] in ("open", "save as", "export", "version", "save preset", "compare") or state["exporting"]:
            for button in range(3):
                e.do(f"up {button}")
            e.key("esc") # nothing is written by chance
        if state["prompt"] == "unsaved": # its answers would lose the start
            e.key("esc")
    for button in range(3):
        e.do(f"up {button}")
    e.do("size 1280 720")
    for _ in range(5):
        e.key("esc")
    e.idle(20)
    e.shot("end")
    e.do("mark end")
    back = undo_all(e)
    if e.state["file"]:
        s.check(back >= 199 or e.do("same start")["same"], f"undoing everything ({back} steps) is not the start")
    redo_all(e)
    s.check(e.do("same end")["same"], "redoing everything is not the end")
    s.note(f"{s.events} events, {back} undo steps, worst frame {worst:.0f} ms, memory {memory:.0f} to {e.state['resident_mb']:.0f} MB")
    e.end()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("names", nargs="*", help=f"of {', '.join(SCENARIOS)}; all of them if none")
    parser.add_argument("--out", type=Path, default=ROOT / ".scratch/drive")
    parser.add_argument("--seed", type=int, default=1, help="of nonsense")
    parser.add_argument("--events", type=int, default=1500, help="of nonsense")
    parser.add_argument("--rays", type=int, default=4_000_000, help="a picture has at most")
    parser.add_argument("--only", default="*", help="the pictures of gallery, as [a-k]*")
    args = parser.parse_args()
    wrong = 0
    for name in args.names or SCENARIOS:
        print(f"{name}: {SCENARIOS[name].__doc__}", flush=True)
        stage = Stage(name, args.out.resolve(), args.seed, args.rays, args.only, args.events)
        try:
            SCENARIOS[name](stage)
        except (Gone, Missing, subprocess.SubprocessError):
            stage.check(False, traceback.format_exc(limit=-3).strip())
            try:
                stage.editor.shot("stopped_here")
            except (Gone, ValueError):
                pass
        finally:
            if stage.editor.process.poll() is None:
                stage.editor.process.kill()
        wrong += len(stage.wrong)
        print(f"    {stage.checks} checks, {len(stage.wrong)} wrong", flush=True)
    raise SystemExit(wrong > 0)


if __name__ == "__main__":
    main()
