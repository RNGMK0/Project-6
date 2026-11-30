#!/usr/bin/env python3
"""Check the backend submission receipt and buffer lifecycle against the shared trace validator.

The trace is produced by a real adopted-WARP-device submission in the C++ test. This checker makes
no claim that a draw or a present happened: it verifies that the buffer lifecycle is complete under
`renderer_trace_validate.py`, that the receipt became a valid `command_list_submitted` event with
native device LUID, queue, command list, and fence identities, and that the overall trace reports
incomplete solely because the engine-originated draw and present stages are absent.
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: check_native_submission.py <trace.jsonl>", file=sys.stderr)
        return 2
    trace = Path(sys.argv[1])
    records = [json.loads(line) for line in trace.read_text(encoding="utf-8").splitlines() if line.strip()]
    if not records or records[0].get("type") != "trace_header":
        print("missing trace header", file=sys.stderr)
        return 1
    if records[0].get("origin_kind") != "authored_fixture":
        print("trace does not declare an authored fixture origin", file=sys.stderr)
        return 1

    submissions = [record for record in records if record.get("type") == "command_list_submitted"]
    if len(submissions) != 1:
        print(f"expected one command_list_submitted, found {len(submissions)}", file=sys.stderr)
        return 1
    event = submissions[0]
    if event.get("session_id") != "native-adoption-fixture":
        print("submission session id mismatch", file=sys.stderr)
        return 1
    if not isinstance(event.get("submission_id"), str) or not event["submission_id"].isdigit():
        print("submission id is missing", file=sys.stderr)
        return 1
    if event.get("queue_id") != "direct-0" or event.get("queue_kind") != "direct":
        print("submission queue identity is wrong", file=sys.stderr)
        return 1
    if not isinstance(event.get("device_luid"), int) or event["device_luid"] == 0:
        print("submission is missing native device_luid", file=sys.stderr)
        return 1
    fence = event.get("fence")
    if not isinstance(fence, dict) or fence.get("queue_id") != event["queue_id"]:
        print("submission fence queue does not match", file=sys.stderr)
        return 1
    if not isinstance(fence.get("value"), int) or fence["value"] <= 0:
        print("submission fence value is not a real signalled value", file=sys.stderr)
        return 1
    command_list_id = event.get("command_list_id")
    if not isinstance(command_list_id, str) or not command_list_id.isdigit() or int(command_list_id) <= 0:
        print("submission has no command list id", file=sys.stderr)
        return 1

    tool = Path(__file__).resolve().parents[1] / "renderer_trace_validate.py"
    result = subprocess.run(
        [sys.executable, str(tool), str(trace), "--format", "json"],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 1:
        print(f"validator exit {result.returncode}: {result.stdout}\n{result.stderr}", file=sys.stderr)
        return 1
    report = json.loads(result.stdout)
    if report.get("verdict") != "incomplete":
        print(f"unexpected validator verdict: {report.get('verdict')}", file=sys.stderr)
        return 1
    if "unknown_event_type" in result.stdout:
        print("validator rejected the submission event type", file=sys.stderr)
        return 1

    buffers = report.get("buffer_lifecycle", {}).get("resources", [])
    if len(buffers) != 1 or buffers[0].get("status") != "complete":
        print(f"expected one complete native buffer lifecycle, got: {buffers}", file=sys.stderr)
        return 1

    frames = report.get("frame_lifecycle", {}).get("frames", [])
    if not frames or frames[0].get("status") != "incomplete":
        print("submission-only frame record did not report incomplete", file=sys.stderr)
        return 1
    missing = " ".join(frames[0].get("missing_evidence", []))
    if "draw" not in missing or "present" not in missing:
        print(f"frame record is missing the expected draw/present gap: {missing}", file=sys.stderr)
        return 1
    print("native submission receipt: buffer lifecycle complete, frame incomplete only at draw/present")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
