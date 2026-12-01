"""Command line entry point.

    odbview [board]            open the viewer (optionally with a board)
    odbview check <board>      anonymised load report, safe to share
    odbview demo [dest]        write a synthetic demo board and open it
"""

from __future__ import annotations

import sys


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if argv and argv[0] == "check":
        from .check import main as check_main

        return check_main(argv[1:])
    if argv and argv[0] == "demo":
        import tempfile
        from pathlib import Path

        from .synth import make_demo

        dest = Path(argv[1]) if len(argv) > 1 else Path(tempfile.gettempdir()) / "odbview_demo.tgz"
        path = make_demo(dest)
        print(f"demo board: {path}")
        argv = [str(path)]
    from .ui.app import run

    return run(argv)


if __name__ == "__main__":
    raise SystemExit(main())
