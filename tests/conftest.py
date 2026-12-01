import os

import pytest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from odbview.synth import build_job, write_archive  # noqa: E402


@pytest.fixture(scope="session")
def mm_job(tmp_path_factory):
    return build_job(tmp_path_factory.mktemp("mm"), units="mm")


@pytest.fixture(scope="session")
def inch_job(tmp_path_factory):
    return build_job(tmp_path_factory.mktemp("inch"), units="inch", compress_layers=("top", "gnd"))


@pytest.fixture(scope="session", autouse=True)
def qapp():
    # Create the full QApplication first: `odbview check` would otherwise create a
    # QGuiApplication, and widgets cannot be built on top of that.
    from PySide6.QtWidgets import QApplication

    return QApplication.instance() or QApplication([])


@pytest.fixture
def archive(tmp_path):
    def make(manifest, ext):
        return write_archive(manifest.job_dir, tmp_path / f"board{ext}")

    return make
