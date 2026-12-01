"""One search index over components (both sides) and nets.

Query syntax
    U12        substring match on refdes and net names (case-insensitive)
    R1*  U?3   wildcards -> full-name match
    c:U1       components only      n:GND   nets only      p:10K   part numbers
"""

from __future__ import annotations

import fnmatch
import re
from dataclasses import dataclass

from .odb.model import Component, Net, Step


@dataclass
class Hit:
    kind: str  # "comp" or "net"
    name: str
    side: str  # "TOP", "BOT" or "" (nets)
    obj: Component | Net
    detail: str
    rank: tuple = ()


_SPLIT = re.compile(r"(\d+)")


def natural_key(s: str) -> tuple:
    return tuple(int(p) if p.isdigit() else p for p in _SPLIT.split(s.lower()))


class SearchIndex:
    def __init__(self, step: Step):
        self.comps = [(c.refdes.lower(), c) for c in step.components]
        self.nets = [(n.name.lower(), n) for n in step.nets if n.name.upper() != "$NONE$"]
        self.parts = [(c.part.lower(), c) for c in step.components]

    def __len__(self) -> int:
        return len(self.comps) + len(self.nets)

    def search(self, query: str, limit: int = 500) -> list[Hit]:
        q = query.strip()
        if not q:
            return []
        scope = None
        if len(q) > 2 and q[1] == ":" and q[0].lower() in "cnp":
            scope, q = q[0].lower(), q[2:].strip()
            if not q:
                return []
        ql = q.lower()
        wild = any(ch in ql for ch in "*?[")

        def score(name: str) -> int | None:
            if wild:
                return 0 if fnmatch.fnmatchcase(name, ql) else None
            if name == ql:
                return 0
            if name.startswith(ql):
                return 1
            if ql in name:
                return 2
            return None

        hits: list[Hit] = []
        if scope in (None, "c"):
            for name, c in self.comps:
                s = score(name)
                if s is not None:
                    hits.append(Hit("comp", c.refdes, c.side_tag, c, c.part, (s, 0, natural_key(name))))
        if scope in (None, "n"):
            for name, n in self.nets:
                s = score(name)
                if s is not None:
                    hits.append(Hit("net", n.name, "", n, f"{n.pin_count} pins", (s, 1, natural_key(name))))
        if scope == "p":
            for name, c in self.parts:
                s = score(name)
                if s is not None:
                    hits.append(Hit("comp", c.refdes, c.side_tag, c, c.part, (s, 0, natural_key(c.refdes))))
        hits.sort(key=lambda h: h.rank)
        return hits[:limit]
