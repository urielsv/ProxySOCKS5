import csv
import json
from pathlib import Path
import shutil
import pytest

import plot


FIXTURES = Path(__file__).with_name("fixtures")


# Spec 0006 criterion 37 (NFR-004).
def test_aggregate_uses_only_valid_repetitions():
    rows, _ = plot.load_runs([FIXTURES / "a2"])
    assert len(rows) == 8
    idle = [row for row in rows if row["variant"] == "A-idle"]
    point, _ = plot.aggregate(idle, ("sessions_target",), "handshake_us_p99")
    assert point == plot.Point(x=1000, median=910, lo=890, hi=950)


# Spec 0006 criterion 40 (NFR-023).
def test_mixed_platforms_name_offending_run(tmp_path, capsys):
    bad = tmp_path / "development-b"
    shutil.copytree(FIXTURES / "b1", bad)
    env_path = bad / "env.json"
    env = json.loads(env_path.read_text())
    env["host"]["os"] = "Darwin"
    env_path.write_text(json.dumps(env))
    assert plot.main([str(FIXTURES / "a2"), str(bad)]) == 1
    assert "development-b" in capsys.readouterr().err


# Spec 0006 criterion 40 (NFR-023).
def test_run_without_valid_rows_is_named(tmp_path, capsys):
    bad = tmp_path / "invalid-b"
    shutil.copytree(FIXTURES / "b1", bad)
    path = bad / "summary.csv"
    with path.open(newline="") as file:
        reader = csv.DictReader(file)
        fields, rows = reader.fieldnames, list(reader)
    with path.open("w", newline="") as file:
        writer = csv.DictWriter(file, fields)
        writer.writeheader()
        writer.writerows(dict(row, valid="false") for row in rows)
    assert plot.main([str(FIXTURES / "a2"), str(bad)]) == 1
    assert "invalid-b" in capsys.readouterr().err


# Spec 0006 criteria 37–39 (NFR-004, NFR-006).
def test_cli_renders_both_charts_reproducibly(tmp_path, monkeypatch):
    monkeypatch.setattr(plot, "REPORT_DIR", tmp_path)
    args = [str(FIXTURES / "b1"), str(FIXTURES / "a2")]
    assert plot.main(args) == 0
    chart_names = ("max-sessions", "throughput")
    svg = {name: (tmp_path / f"{name}.svg").read_bytes() for name in chart_names}
    for name in chart_names:
        assert (tmp_path / f"{name}.png").read_bytes().startswith(b"\x89PNG")
    assert b"listen-backlog" in svg["max-sessions"]
    assert b"Fixture CPU" in svg["max-sessions"]
    assert "Máximo medido 1,000".encode() in svg["max-sessions"]
    assert b"Jain" in svg["throughput"]
    assert plot.main(args[::-1]) == 0
    assert svg == {name: (tmp_path / f"{name}.svg").read_bytes() for name in chart_names}


# Spec 0006 criterion 40 (NFR-023).
def test_malformed_env_names_offending_run(tmp_path, capsys):
    bad = tmp_path / "malformed-a"
    shutil.copytree(FIXTURES / "a2", bad)
    env_path = bad / "env.json"
    env = json.loads(env_path.read_text())
    env["proxy"] = None
    env_path.write_text(json.dumps(env))
    assert plot.main([str(bad), str(FIXTURES / "b1")]) == 1
    assert "malformed-a" in capsys.readouterr().err


# Spec 0006 criterion 39 (NFR-004, NFR-006).
def test_missing_bulk_reference_point_names_offending_run(tmp_path, capsys):
    bad = tmp_path / "unmatched-b"
    shutil.copytree(FIXTURES / "b1", bad)
    path = bad / "summary.csv"
    lines = path.read_text().splitlines()
    path.write_text("\n".join(
        line for line in lines if not line.startswith("B,bulk-down,bulk-down,false,1,10,")
    ) + "\n")
    assert plot.main([str(FIXTURES / "a2"), str(bad)]) == 1
    assert "unmatched-b: incomplete bulk-down" in capsys.readouterr().err


def test_include_invalid_is_refused_for_reference_runs():
    with pytest.raises(ValueError, match="development"):
        plot.load_runs([FIXTURES / "a2"], include_invalid=True)
