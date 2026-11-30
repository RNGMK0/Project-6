"""Verify the provenance and actual queue attribution of the WARP recorder output."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from renderer_trace_validate import validate_trace


def check(path):
    result = validate_trace(path)
    buffers = result["buffer_lifecycle"]
    expected_missing = ["warp-authored/grc-buffer#1: buffer_bind"]
    if (result["verdict"] != "incomplete" or result["problems"] or result["errors"]
            or result["trace"]["origin"]["kind"] != "authored_fixture"
            or buffers["resource_count"] != 1 or buffers["missing_evidence"] != expected_missing
            or result["frame_lifecycle"]["frame_count"] != 0):
        raise ValueError(result["summary"] + " " + repr(result["missing_evidence"]))
    events = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
    for kind, queue in (("buffer_upload", "copy"), ("buffer_readback", "direct")):
        event, = [e for e in events if e["type"] == kind]
        if event["queue_kind"] != queue or event["fence"]["queue_id"] != queue + "-q":
            raise ValueError(f"{kind} attributed to the wrong queue")
    print("Authored WARP trace verified: COPY upload, DIRECT readback, bind missing, zero frames.")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
