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
    expected_events = [
        "buffer_created", "buffer_upload", "buffer_wait_observed", "buffer_resolve",
        "buffer_readback", "buffer_fence_completed", "buffer_release_requested",
        "buffer_reclaimed",
    ]
    if [event["type"] for event in events[1:]] != expected_events:
        raise ValueError("The authored trace must stop short of a bind or frame")
    create, upload, wait, resolve, readback, complete, _, reclaim = events[1:]
    key = (create["session_id"], create["buffer_id"], create["generation"])
    if create["resource"] <= 0 or any(
        (event["session_id"], event["buffer_id"], event["generation"]) != key
        for event in events[1:]
    ) or resolve["gpu_address"] != create["gpu_address"]:
        raise ValueError("Resource generation or GPU address changed during the lifecycle")
    for kind, queue in (("buffer_upload", "copy"), ("buffer_readback", "direct")):
        event, = [e for e in events if e["type"] == kind]
        if event["queue_kind"] != queue or event["fence"]["queue_id"] != queue + "-q":
            raise ValueError(f"{kind} attributed to the wrong queue")
    if (wait["wait_kind"] != "cpu" or wait["fence"]["queue_id"] != "copy-q"
            or wait["fence"]["value"] < upload["fence"]["value"]
            or complete["fence"]["queue_id"] != "direct-q"
            or complete["fence"]["value"] < readback["fence"]["value"]
            or reclaim["fence"]["queue_id"] != "direct-q"
            or reclaim["fence"]["value"] < complete["fence"]["value"]):
        raise ValueError("Incomplete COPY or DIRECT fence evidence")
    print("Authored WARP trace verified: COPY upload, DIRECT readback, bind missing, zero frames.")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
