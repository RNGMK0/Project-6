"""Summarize bounded XCL runtime observations without assigning lifecycle verdicts."""

import argparse
from collections import Counter
import json
from pathlib import Path


SCHEMA = "project6.xcl_rhi_observation.v1"
BUFFER_PATHS = {"title_address", "title_layout", "title_heap", "committed"}


def unsigned(record, name, *, positive=False, optional=False):
    value = record.get(name)
    if optional and value is None:
        return None
    if type(value) is not int or value < int(positive):
        raise ValueError(f"invalid {name}")
    return value


def summarize(path):
    lines = path.read_bytes().splitlines(keepends=True)
    if not lines:
        raise ValueError("missing observation header")
    header = json.loads(lines[0])
    if not isinstance(header, dict) or header.get("schema") != SCHEMA:
        raise ValueError("unexpected observation schema")
    capacity = unsigned(header, "capacity_per_path", positive=True)
    rows = []
    dropped_tail = False
    counts = Counter()
    for index, line in enumerate(lines[1:], start=2):
        if index == len(lines) and not line.endswith(b"\n"):
            dropped_tail = True
            break
        row = json.loads(line)
        if not isinstance(row, dict) or row.get("path") not in BUFFER_PATHS | {"queue"}:
            raise ValueError(f"unexpected event on line {index}")
        event = row["path"]
        counts[event] += 1
        if counts[event] > capacity:
            raise ValueError(f"capacity exceeded for {event}")
        unsigned(row, "elapsed_us")
        unsigned(row, "thread", positive=True)
        unsigned(row, "device", positive=True)
        unsigned(row, "object", positive=True)
        unsigned(row, "caller_rva", optional=True)
        unsigned(row, "hresult")
        if event == "queue":
            unsigned(row, "queue_type")
        else:
            unsigned(row, "bytes", positive=True)
            unsigned(row, "address", optional=True)
        rows.append(row)

    rows.sort(key=lambda row: row["elapsed_us"])
    creations = [row for row in rows if row["path"] in BUFFER_PATHS]
    first = next((row for row in creations if row["caller_rva"] is not None), None)
    queues = [row for row in rows if row["path"] == "queue" and row["caller_rva"] is not None
              and first is not None and row["device"] == first["device"]]
    return {
        "schema": SCHEMA,
        "counts_by_path": dict(sorted(counts.items())),
        "title_buffer_creations": sum(row["caller_rva"] is not None for row in creations),
        "first_title_buffer": first,
        "same_device_title_queues": queues,
        "incomplete_final_line": dropped_tail,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("observation", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(summarize(args.observation), indent=2))
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")


if __name__ == "__main__":
    main()
