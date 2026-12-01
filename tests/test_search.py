import pytest

from odbview.odb import load_job
from odbview.search import SearchIndex


@pytest.fixture(scope="module")
def index(mm_job):
    return SearchIndex(load_job(mm_job.job_dir).step)


def names(hits):
    return [(h.kind, h.name, h.side) for h in hits]


def test_finds_both_sides(index):
    hits = index.search("u")
    assert ("comp", "U1", "TOP") in names(hits)
    assert ("comp", "U2", "BOT") in names(hits)


def test_exact_first_then_natural_order(index):
    hits = index.search("r1")
    assert hits[0].name == "R1"
    comps = [h.name for h in hits if h.kind == "comp"]
    assert comps == ["R1", "R10", "R11", "R12", "R13", "R14"]


def test_wildcards_and_scopes(index):
    assert [h.name for h in index.search("C1?")] == ["C10", "C11", "C12"]
    assert {h.kind for h in index.search("n:clk")} == {"net"}
    assert [h.name for h in index.search("n:clk")] == ["CLK", "CLK_R"]
    assert all(h.kind == "comp" for h in index.search("c:c"))
    parts = index.search("p:mcu")
    assert sorted(h.name for h in parts) == ["U1", "U2"]


def test_net_hits(index):
    h = index.search("gnd")[0]
    assert h.kind == "net" and h.obj.pin_count == 7 and h.detail == "7 pins"
    assert not index.search("$none$")


def test_empty_queries(index):
    assert index.search("") == [] and index.search("n:") == [] and index.search("zzz") == []
