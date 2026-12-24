#!/bin/python
"""json_roundtrip: a record written as JSON to a file, read back, compared."""
import json
import os

record = {
    "system": "nyrf",
    "languages": ["C", "Python", "Lua"],
    "version": 1,
    "ratio": 0.75,
    "nested": {"ok": True, "missing": None, "list": [1, 2.5, "three", [4]]},
    "unicode": "héllo ☃",
}
path = "roundtrip.json"
with open(path, "w") as f:
    json.dump(record, f, indent=2, sort_keys=True)
with open(path) as f:
    text = f.read()
back = json.loads(text)
print(text)
print("the same" if back == record else "DIFFERENT")
print("compact:", json.dumps(back, separators=(",", ":"), ensure_ascii=False))
os.remove(path)
