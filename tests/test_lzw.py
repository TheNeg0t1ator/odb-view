import random
import shutil
import subprocess

import pytest

from odbview.io.lzw import compress, decompress

SAMPLES = [
    b"",
    b"x",
    b"abababababababab" * 2000,
    ("P 1.000 2.000 0 P 0 0;0\n" * 30000).encode(),
    bytes(random.Random(7).randrange(256) for _ in range(200_000)),  # fills the 16-bit table
]


@pytest.mark.parametrize("data", SAMPLES, ids=lambda d: f"{len(d)}B")
def test_roundtrip(data):
    assert decompress(compress(data)) == data


@pytest.mark.skipif(shutil.which("gzip") is None, reason="gzip not on PATH")
@pytest.mark.parametrize("data", SAMPLES[1:], ids=lambda d: f"{len(d)}B")
def test_encoder_matches_unix_compress_format(data):
    out = subprocess.run(["gzip", "-dc"], input=compress(data), capture_output=True, check=True).stdout
    assert out == data


def test_rejects_garbage():
    with pytest.raises(ValueError):
        decompress(b"not compressed")
