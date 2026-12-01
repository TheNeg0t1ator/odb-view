"""Read an ODB++ job from a folder, .tgz/.tar/.tar.gz or .zip archive.

All lookups are case-insensitive and relative to the job root (the folder that
contains ``matrix/matrix``). ``foo`` transparently resolves to ``foo.Z``
(Unix compress) or ``foo.gz`` when only the compressed variant exists.
"""

from __future__ import annotations

import gzip
import os
import tarfile
import zipfile
from pathlib import Path

from .lzw import decompress as lzw_decompress, is_lzw


class OdbSourceError(Exception):
    pass


def _norm(name: str) -> str:
    name = name.replace("\\", "/")
    while name.startswith("./"):
        name = name[2:]
    return name.lstrip("/")


class JobFS:
    def __init__(self, entries: dict[str, bytes | Path], kind: str, name: str, source_size: int):
        self._e = entries
        self.kind = kind
        self.name = name
        self.source_size = source_size
        self.compressed_reads = 0

    # ------------------------------------------------------------------ open
    @classmethod
    def open(cls, path: str | os.PathLike) -> "JobFS":
        p = Path(path)
        if p.is_dir():
            return cls._from_dir(p)
        if not p.is_file():
            raise OdbSourceError("path does not exist")
        size = p.stat().st_size
        members: dict[str, bytes] = {}
        if zipfile.is_zipfile(p):
            kind = "zip archive"
            with zipfile.ZipFile(p) as zf:
                for info in zf.infolist():
                    if not info.is_dir():
                        members[_norm(info.filename)] = zf.read(info)
        else:
            try:
                tf = tarfile.open(p, "r:*")
            except (tarfile.TarError, OSError):
                raise OdbSourceError("not a tar/tgz/zip archive or ODB++ folder") from None
            kind = "tar archive" if tf.fileobj.__class__.__name__ != "GzipFile" else "tgz archive"
            with tf:
                for m in tf:
                    if m.isfile():
                        f = tf.extractfile(m)
                        if f is not None:
                            members[_norm(m.name)] = f.read()
        return cls._from_members(members, kind, p.stem, size)

    @classmethod
    def _from_members(cls, members: dict[str, bytes], kind: str, fallback_name: str, size: int) -> "JobFS":
        lower = {k.lower(): v for k, v in members.items()}
        root = cls._find_root(list(lower))
        entries = {k[len(root):]: v for k, v in lower.items() if k.startswith(root)}
        name = root.rstrip("/").rsplit("/", 1)[-1] if root else fallback_name
        return cls(entries, kind, name, size)

    @classmethod
    def _from_dir(cls, p: Path) -> "JobFS":
        files: dict[str, Path] = {}
        total = 0
        for dirpath, _dirs, fnames in os.walk(p):
            for fn in fnames:
                full = Path(dirpath) / fn
                rel = _norm(str(full.relative_to(p)))
                files[rel.lower()] = full
                try:
                    total += full.stat().st_size
                except OSError:
                    pass
        root = cls._find_root(list(files))
        entries = {k[len(root):]: v for k, v in files.items() if k.startswith(root)}
        name = root.rstrip("/").rsplit("/", 1)[-1] if root else p.name
        return cls(entries, "folder", name, total)

    @staticmethod
    def _find_root(keys: list[str]) -> str:
        roots = []
        for k in keys:
            for suffix in ("matrix/matrix", "matrix/matrix.z", "matrix/matrix.gz"):
                if k == suffix or k.endswith("/" + suffix):
                    roots.append(k[: len(k) - len(suffix)])
        if not roots:
            raise OdbSourceError("no matrix/matrix found - not an ODB++ job")
        return min(roots, key=len)

    # ------------------------------------------------------------------ access
    def _raw(self, key: str) -> bytes | None:
        v = self._e.get(key)
        if v is None:
            return None
        if isinstance(v, Path):
            return v.read_bytes()
        return v

    def resolve(self, rel: str) -> str | None:
        key = _norm(rel).lower()
        for k in (key, key + ".z", key + ".gz"):
            if k in self._e:
                return k
        return None

    def exists(self, rel: str) -> bool:
        return self.resolve(rel) is not None

    def read(self, rel: str) -> bytes | None:
        key = self.resolve(rel)
        if key is None:
            return None
        data = self._raw(key)
        if data is None:
            return None
        if is_lzw(data):
            self.compressed_reads += 1
            return lzw_decompress(data)
        if data[:2] == b"\x1f\x8b":
            self.compressed_reads += 1
            return gzip.decompress(data)
        return data

    def text(self, rel: str) -> str | None:
        data = self.read(rel)
        if data is None:
            return None
        return data.decode("utf-8", errors="replace")

    def is_compressed(self, rel: str) -> bool:
        key = self.resolve(rel)
        return key is not None and (key.endswith(".z") or key.endswith(".gz"))

    def subdirs(self, rel: str) -> list[str]:
        prefix = _norm(rel).lower().rstrip("/") + "/"
        out = set()
        for k in self._e:
            if k.startswith(prefix):
                rest = k[len(prefix):]
                if "/" in rest:
                    out.add(rest.split("/", 1)[0])
        return sorted(out)
