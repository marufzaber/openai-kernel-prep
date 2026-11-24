#!/usr/bin/env python3
"""Render chapters/*.md.in into chapters/*.md by inlining code files.

A line that is exactly {{path/to/file}} is replaced by that file's contents, so a
chapter's listings always match the code that `make test` compiles and runs.
`--check` exits non-zero if any rendered chapter is out of date.
"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
PLACEHOLDER = re.compile(r"^\{\{([\w./-]+)\}\}$")

def render(src: pathlib.Path) -> str:
    out = []
    for line in src.read_text().splitlines():
        m = PLACEHOLDER.match(line.strip())
        out.append((ROOT / m.group(1)).read_text().rstrip("\n") if m else line)
    return "\n".join(out) + "\n"

def main() -> int:
    check, stale = "--check" in sys.argv, []
    for src in sorted((ROOT / "chapters").glob("*.md.in")):
        dst, text = src.with_suffix(""), render(src)
        if check:
            if not dst.exists() or dst.read_text() != text:
                stale.append(dst.name)
        else:
            dst.write_text(text)
    if stale:
        print("out of date (run scripts/render_chapters.py):", ", ".join(stale))
    return 1 if stale else 0

if __name__ == "__main__":
    sys.exit(main())
