"""Check the authored cooperative buffer without treating it as a frame."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from renderer_trace_validate import validate_trace


def check(path):
    result = validate_trace(path)
    if (result["verdict"] != "incomplete" or result["problems"] or result["errors"]
            or result["trace"]["origin"]["kind"] != "authored_fixture"
            or result["buffer_lifecycle"]["status"] != "complete"
            or result["buffer_lifecycle"]["resource_count"] != 1
            or result["frame_lifecycle"]["frame_count"] != 0):
        raise ValueError(result["summary"] + " " + repr(result["missing_evidence"]))
    events = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
    names = [entry["type"] for entry in events]
    if "buffer_synchronize" in names:
        raise ValueError("The producer fabricated a GPU queue wait")
    for kind in ("buffer_created", "buffer_upload", "buffer_wait_observed", "buffer_resolve",
                 "buffer_bind", "buffer_last_use", "buffer_release_requested", "buffer_reclaimed"):
        if names.count(kind) != 1:
            raise ValueError(f"Expected one {kind} receipt")
    create, upload, wait, resolve, bind, last_use, *_ = events[1:]
    key = (create["session_id"], create["buffer_id"], create["generation"])
    if any((event["session_id"], event["buffer_id"], event["generation"]) != key
           for event in events[1:]):
        raise ValueError("Mixed resource lifetimes")
    if (upload["fence"] != wait["fence"] or wait["wait_kind"] != "cpu"
            or not bind["command_list_id"].startswith("p6-native-srv-list-")
            or bind["submission_id"] != last_use["submission_id"]
            or resolve["gpu_address"] != create["gpu_address"]):
        raise ValueError("COPY completion, guest address or native bind receipt mismatch")
    release_index = names.index("buffer_release_requested")
    reclaim = events[names.index("buffer_reclaimed")]
    if (release_index >= names.index("buffer_reclaimed")
            or not any(event["type"] == "buffer_fence_completed"
                       and event["fence"] == reclaim["fence"]
                       for event in events[release_index + 1:-1])):
        raise ValueError("Missing post-release completion for this reclamation")
    print("Authored cooperative trace verified: CPU COPY wait, native DIRECT bind, gated reclaim, zero frames.")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
