"""Everything that docs/internals/README.md shows is what the engine says."""

import json
import re
import subprocess

import pytest

from engine import ROOT, binary

GUIDE = (ROOT / "docs" / "internals" / "README.md").read_text(encoding="utf-8")
QUERY = re.search(r"```sql\n(.*?)\n```", GUIDE, re.DOTALL)[1]
BLOCKS = re.findall(r"<!-- (.*?) -->\n```text\n(.*?)```", GUIDE, re.DOTALL)


def ask(options: list[str], query: str) -> str:
    command = [binary(), "--sample", *options, "-c", query]
    return subprocess.run(command, capture_output=True, encoding="utf-8", check=True, timeout=100).stdout


@pytest.fixture(scope="module")
def document():
    return json.loads(ask(["--threads", "4"], f"EXPLAIN (ANALYZE, FORMAT JSON) {QUERY}"))


def syntax_of(document, text: str) -> str:
    """The part of the tree that begins with this operator."""
    lines = document["syntax"]
    begin = next(number for number, line in enumerate(lines) if line["text"] == text)
    depth = lines[begin]["depth"]
    end = next(number for number in range(begin + 1, len(lines)) if lines[number]["depth"] <= depth)
    return "".join(
        f"{'  ' * (line['depth'] - depth)}{line['kind']} {line['text']}\n" for line in lines[begin:end]
    )


def decisions_of(document) -> str:
    rules = document["decisions"]["rules"]
    return "".join(f"{rule['name']}: {change['text']}\n" for rule in rules for change in rule["changes"])


def pipelines_of(document) -> str:
    def name(number: int) -> str:
        step = document["steps"][number]
        return f"scan {step['table']['name']}" if step["operation"] == "scan" else step["operation"]

    text = ""
    for number, pipeline in enumerate(document["measured"]["pipelines"], 1):
        morsels = pipeline["morsels"]
        steps = f"{number}. {' → '.join(map(name, pipeline['steps']))}"
        text += f"{steps:<52} {morsels} morsel{'s' if morsels > 1 else ''}\n"
    return text


def steps_of(document) -> str:
    text = ""
    for step in document["steps"]:
        rows, estimated = step["actual"]["rows"], round(step["estimate"]["rows"])
        text += f"{'  ' * step['depth'] + step['text']:<74}  {rows:>6}  {estimated:>14}\n"
    return text


def test_it_shows_every_part():
    kinds = [name.split(":")[0] for name, _ in BLOCKS]
    assert kinds == ["output", "syntax", "output", "output", "decisions", "pipelines", "steps"]


@pytest.mark.parametrize("name,text", BLOCKS, ids=range(len(BLOCKS)))
def test_block(document, name, text):
    kind, _, rest = name.partition(":")
    if kind == "output":
        options, _, prefix = rest.partition("|")
        assert ask(options.split(), f"{prefix.strip()} {QUERY}").strip() == text.strip()
    elif kind == "syntax":
        assert syntax_of(document, rest.strip()) == text
    elif kind == "decisions":
        assert decisions_of(document) == text
    elif kind == "pipelines":
        assert pipelines_of(document) == text
    else:
        assert steps_of(document) == text.split("\n", 2)[2]


def test_links():
    folder = ROOT / "docs" / "internals"
    for link in re.findall(r"\]\(([^)#]+)", GUIDE):
        assert (folder / link).exists(), link
