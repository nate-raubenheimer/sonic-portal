#!/usr/bin/env python3
"""Checks that every edge of the loop's stateDiagram-v2 has a step() test or is pending.

usage: edge_coverage.py <architecture README.md> <tests dir> <pending_edges.txt>

An edge `From --> To` in the first mermaid stateDiagram-v2 block is covered when a *_test.cpp in the
tests dir carries the Catch2 tag [edge:From->To] in a string literal, such as
TEST_CASE("...", "[edge:Idle->MeasuringBaseline]"). pending_edges.txt lists the edges not covered yet,
one `From->To` per line, with # comments. The check fails when an edge is neither covered nor pending,
when a pending edge is also covered, and when a tag or a pending line names an edge the diagram lacks.
Edges from [*] are left out.
"""
import re
import sys
from pathlib import Path

EDGE = re.compile(r"^\s*(\w+)\s*-->\s*(\w+)\s*(?::.*)?$")
TAGS = re.compile(r'"((?:\[[^\]"]*\])+)"')  # a Catch2 tags string literal, so a comment never counts
EDGE_TAG = re.compile(r"\[edge:(\w+)->(\w+)\]")


def diagram_edges(readme: Path) -> set[str]:
    text = readme.read_text(encoding="utf-8")
    for block in re.findall(r"```mermaid\n(.*?)```", text, re.S):
        if block.lstrip().startswith("stateDiagram-v2"):
            return {f"{m[1]}->{m[2]}" for line in block.splitlines() if (m := EDGE.match(line))}
    sys.exit(f"{readme}: no mermaid stateDiagram-v2 block")


def tagged_edges(tests: Path) -> dict[str, list[str]]:
    found: dict[str, list[str]] = {}
    for source in sorted(tests.glob("*_test.cpp")):
        for tags in TAGS.findall(source.read_text(encoding="utf-8")):
            for m in EDGE_TAG.finditer(tags):
                found.setdefault(f"{m[1]}->{m[2]}", []).append(source.name)
    return found


def pending_edges(path: Path) -> list[str]:
    lines = (line.split("#", 1)[0].strip() for line in path.read_text(encoding="utf-8").splitlines())
    return [line for line in lines if line]


def main() -> int:
    if len(sys.argv) != 4:
        sys.exit(__doc__.strip().splitlines()[2])
    edges = diagram_edges(Path(sys.argv[1]))
    tagged = tagged_edges(Path(sys.argv[2]))
    pending = pending_edges(Path(sys.argv[3]))

    errors = []
    errors += [f"untested edge {e}: tag a test [edge:{e}] or add it to pending_edges.txt"
               for e in sorted(edges - tagged.keys() - set(pending))]
    errors += [f"edge {e} is tested ({', '.join(tagged[e])}): remove it from pending_edges.txt"
               for e in pending if e in tagged]
    errors += [f"tag [edge:{e}] in {', '.join(files)} names no edge of the diagram"
               for e, files in sorted(tagged.items()) if e not in edges]
    errors += [f"pending_edges.txt names {e}, which is no edge of the diagram" for e in pending if e not in edges]
    errors += [f"pending_edges.txt lists {e} twice" for e in sorted(set(pending)) if pending.count(e) > 1]

    for e in errors:
        print(f"error: {e}")
    covered = len(edges & tagged.keys())
    print(f"{len(edges)} edges: {covered} tested, {len(edges & set(pending))} pending")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
