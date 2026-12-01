import re

from odbview.check import build_report
from odbview.synth import build_job, write_archive


def test_report_is_anonymous(tmp_path):
    m = build_job(tmp_path / "ZQXSECRETDIR", units="inch", prefix="ZQX", job_name="ZQXJOB",
                  compress_layers=("top",))
    tgz = write_archive(m.job_dir, tmp_path / "ZQXCUSTOMER.tgz")
    for target in (m.job_dir, tgz):
        report, ok = build_report(str(target))
        assert ok, report
        assert "RESULT: OK" in report
        assert "ZQX" not in report.upper()
        assert str(tmp_path) not in report
        # no layer names or coordinates
        for name in ("sst", "smt", "sig3", "comp_+_top", "fid_star"):
            assert name not in report.lower()
        assert not re.search(r"\d+\.\d{3,}", report.replace("MB", ""))  # no precise numbers
        assert "components: top 12, bottom 8" in report
        assert "0 unresolved" in report


def test_report_on_failure_has_no_message(tmp_path):
    bad = tmp_path / "ZQXBROKEN.tgz"
    bad.write_bytes(b"this is not an archive ZQX")
    report, ok = build_report(str(bad))
    assert not ok
    assert "FAILED" in report and "OdbSourceError" in report
    assert "ZQX" not in report
