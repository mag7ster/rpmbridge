"""Isolated optional provider bridge. Arguments are fixed by the native worker."""
import json
import sys
import tomllib
from pathlib import Path

sys.path.insert(0, "/usr/libexec/dnf5-external-rpm")
from providers import discover, metadata  # noqa: E402

with open(sys.argv[1], "rb") as stream:
    config = tomllib.load(stream)
rows = []
for item in discover(**config["source"]):
    if len(rows) >= 100:
        raise ValueError("Narrow asset pattern to at most 100 packages")
    url, size, digest = metadata(*item, **config.get("checksum", {}))
    rows.append({"url": url, "size": size, "digest": digest})
Path(sys.argv[2]).write_text(json.dumps(rows))
