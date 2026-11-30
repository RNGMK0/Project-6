"""Offline tests for tools/renderer_trace_validate.py.

These tests use only synthetic identifiers and the Python standard library.
They never open the title image, a GPU device, or a live runtime session.
"""

from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parents[1]
TOOL_PATH = REPO_ROOT / "tools" / "renderer_trace_validate.py"
FIXTURE_PATH = TESTS_DIR / "fixtures" / "complete_authored_trace.jsonl"

SPEC = importlib.util.spec_from_file_location("renderer_trace_validate", TOOL_PATH)
assert SPEC is not None and SPEC.loader is not None
validator = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = validator
SPEC.loader.exec_module(validator)


class RendererTraceValidatorTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.counter = 0

    def base_records(self) -> list[dict]:
        records = []
        for line in FIXTURE_PATH.read_text(encoding="utf-8").splitlines():
            if line.strip():
                records.append(json.loads(line))
        return records

    def write_trace(self, records: list[dict]) -> Path:
        self.counter += 1
        path = Path(self.temp.name) / f"trace-{self.counter}.jsonl"
        path.write_text("\n".join(json.dumps(record) for record in records) + "\n", encoding="utf-8")
        return path

    def validate_records(self, records: list[dict]) -> dict:
        return validator.validate_trace(self.write_trace(records))

    @staticmethod
    def find(records: list[dict], kind: str, **fields: object) -> dict:
        for record in records:
            if record.get("type") == kind and all(record.get(key) == value for key, value in fields.items()):
                return record
        raise AssertionError(f"no {kind} record matching {fields}")

    @staticmethod
    def resource(result: dict, key: str) -> dict:
        for item in result["buffer_lifecycle"]["resources"]:
            if item["key"] == key:
                return item
        raise AssertionError(f"no resource {key}")

    @staticmethod
    def frame(result: dict, key: str) -> dict:
        for item in result["frame_lifecycle"]["frames"]:
            if item["key"] == key:
                return item
        raise AssertionError(f"no frame {key}")

    @staticmethod
    def problem_codes(items: list[dict]) -> set[str]:
        return {item["code"] for item in items}

    # --------------------------------------------------------------- happy path
    def test_owned_fixture_passes_both_paths(self) -> None:
        result = validator.validate_trace(FIXTURE_PATH)
        self.assertEqual(result["verdict"], "complete", result["summary"])
        self.assertEqual(result["buffer_lifecycle"]["status"], "complete")
        self.assertEqual(result["frame_lifecycle"]["status"], "complete")
        self.assertEqual(result["buffer_lifecycle"]["resource_count"], 2)
        self.assertEqual(result["frame_lifecycle"]["frame_count"], 1)
        self.assertEqual(result["missing_evidence"], [])
        self.assertEqual(result["problems"], [])
        self.assertEqual(result["trace"]["origin"]["kind"], "authored_fixture")
        self.assertEqual(result["trace"]["origin"]["id"], "fixture-complete-renderer-trace-v1")
        self.assertIn("COMPLETE", validator.render_text(result))

    def test_cli_prints_machine_readable_result(self) -> None:
        completed = subprocess.run(
            [sys.executable, str(TOOL_PATH), str(FIXTURE_PATH), "--format", "json"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        result = json.loads(completed.stdout)
        self.assertEqual(result["schema"], "project6.renderer_trace.validation.v1")
        self.assertEqual(result["verdict"], "complete")
        self.assertEqual(result["trace"]["origin"]["kind"], "authored_fixture")

    def test_cli_writes_json_out(self) -> None:
        output = Path(self.temp.name) / "result.json"
        completed = subprocess.run(
            [
                sys.executable,
                str(TOOL_PATH),
                str(FIXTURE_PATH),
                "--json-out",
                str(output),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("verdict: COMPLETE", completed.stdout)
        result = json.loads(output.read_text(encoding="utf-8"))
        self.assertEqual(result["verdict"], "complete")

    # ---------------------------------------------------------- resource reuse
    def test_resource_id_reuse_is_not_joined_across_generations(self) -> None:
        records = self.base_records()
        records.extend(
            [
                {
                    "type": "buffer_created",
                    "seq": 100,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                    "resource": "res-mesh-1",  # Same resource identity, new generation.
                },
                {
                    "type": "buffer_upload",
                    "seq": 101,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                    "queue_id": "copy-q",
                    "queue_kind": "copy",
                    "fence": {"queue_id": "copy-q", "value": 5},
                },
                {
                    "type": "buffer_synchronize",
                    "seq": 102,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                    "from_queue_id": "copy-q",
                    "to_queue_id": "direct-q",
                    "signal_fence": {"queue_id": "copy-q", "value": 5},
                    "wait_fence": {"queue_id": "direct-q", "value": 2},
                },
                {
                    "type": "buffer_bind",
                    "seq": 103,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                    "queue_id": "direct-q",
                    "queue_kind": "direct",
                },
                {
                    "type": "buffer_last_use",
                    "seq": 104,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                    "queue_id": "direct-q",
                    "fence": {"queue_id": "direct-q", "value": 10},
                },
                {
                    "type": "buffer_release_requested",
                    "seq": 105,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 2,
                },
            ]
        )
        result = self.validate_records(records)
        self.assertEqual(result["buffer_lifecycle"]["resource_count"], 3)
        self.assertEqual(self.resource(result, "session-a/mesh#1")["status"], "complete")
        generation_two = self.resource(result, "session-a/mesh#2")
        self.assertEqual(generation_two["status"], "incomplete")
        self.assertIn("session-a/mesh#2: buffer_reclaimed", generation_two["missing_evidence"])
        self.assertEqual(result["verdict"], "incomplete")

    def test_compute_timeline_requires_completion_evidence(self) -> None:
        records = self.base_records()
        records.extend(
            [
                {
                    "type": "buffer_last_use",
                    "seq": 45,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "queue_id": "compute-q",
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
                {
                    "type": "buffer_synchronize",
                    "seq": 46,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "from_queue_id": "compute-q",
                    "to_queue_id": "direct-q",
                    "signal_fence": {"queue_id": "compute-q", "value": 50},
                    "wait_fence": {"queue_id": "direct-q", "value": 8},
                },
            ]
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertEqual(mesh["status"], "incomplete")
        self.assertTrue(
            any(
                "buffer_fence_completed for compute-q covering fence compute-q=50" in item
                for item in mesh["missing_evidence"]
            ),
            mesh["missing_evidence"],
        )

    def test_cross_queue_wait_must_cover_producer_last_use(self) -> None:
        records = self.base_records()
        records.extend(
            [
                {
                    "type": "buffer_last_use",
                    "seq": 45,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "queue_id": "compute-q",
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
                {
                    "type": "buffer_synchronize",
                    "seq": 46,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "from_queue_id": "compute-q",
                    "to_queue_id": "direct-q",
                    "signal_fence": {"queue_id": "compute-q", "value": 1},
                    "wait_fence": {"queue_id": "direct-q", "value": 1},
                },
                {
                    "type": "buffer_fence_completed",
                    "seq": 74,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
            ]
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("sync_fence_regression", self.problem_codes(mesh["problems"]))
        self.assertTrue(
            any("producer fence compute-q=50" in item["message"] for item in mesh["problems"]),
            mesh["problems"],
        )

    def test_cross_queue_consumer_must_complete_past_wait(self) -> None:
        records = self.base_records()
        records.extend(
            [
                {
                    "type": "buffer_last_use",
                    "seq": 45,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "queue_id": "compute-q",
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
                {
                    "type": "buffer_synchronize",
                    "seq": 46,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "from_queue_id": "compute-q",
                    "to_queue_id": "direct-q",
                    "signal_fence": {"queue_id": "compute-q", "value": 50},
                    "wait_fence": {"queue_id": "direct-q", "value": 50},
                },
                {
                    "type": "buffer_fence_completed",
                    "seq": 74,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
            ]
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("cross_queue_wait_regression", self.problem_codes(mesh["problems"]))
        self.assertTrue(
            any(
                "buffer_fence_completed for direct-q covering cross-queue wait direct-q=50" in item
                for item in mesh["missing_evidence"]
            ),
            mesh["missing_evidence"],
        )

    def test_reclamation_must_follow_fence_completion(self) -> None:
        records = self.base_records()
        reclaim = self.find(records, "buffer_reclaimed", buffer_id="mesh", generation=1)
        reclaim["seq"] = 74
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("reclamation_before_fence_completion", self.problem_codes(mesh["problems"]))

    def test_transfer_counter_cannot_pass_as_upload_fence(self) -> None:
        # The bridge's transfer log keeps a monotonic sequence number. It is not
        # a queue fence, so a later timeline that needs copy-q=50 must not be
        # satisfied by a completion that only covers the counter value.
        records = self.base_records()
        upload = self.find(records, "buffer_upload", buffer_id="mesh", generation=1)
        upload["fence"]["value"] = 1
        records.append(
            {
                "type": "buffer_last_use",
                "seq": 62,
                "session_id": "session-a",
                "buffer_id": "mesh",
                "generation": 1,
                "queue_id": "copy-q",
                "fence": {"queue_id": "copy-q", "value": 50},
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("fence_completion_regression", self.problem_codes(mesh["problems"]))
        self.assertTrue(
            any("copy-q=50" in item for item in mesh["missing_evidence"]),
            mesh["missing_evidence"],
        )

    def test_address_resolution_without_native_bind_is_incomplete(self) -> None:
        records = [
            record
            for record in self.base_records()
            if not (
                record.get("type") == "buffer_bind"
                and record.get("buffer_id") == "mesh"
                and record.get("generation") == 1
            )
        ]
        records.append(
            {
                "type": "buffer_resolve",
                "seq": 40,
                "session_id": "session-a",
                "buffer_id": "mesh",
                "generation": 1,
                "gpu_address": "0x1000",
                "queue_id": "direct-q",
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertTrue(mesh["stages"]["resolved"])
        self.assertEqual(mesh["stages"]["bound"], [])
        self.assertIn("session-a/mesh#1: buffer_bind", mesh["missing_evidence"])

    def test_stale_producer_wait_value_is_incomplete(self) -> None:
        records = self.base_records()
        records.extend(
            [
                {
                    "type": "buffer_last_use",
                    "seq": 45,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "queue_id": "compute-q",
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
                {
                    "type": "buffer_synchronize",
                    "seq": 46,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "from_queue_id": "compute-q",
                    "to_queue_id": "direct-q",
                    "signal_fence": {"queue_id": "compute-q", "value": 1},
                    "wait_fence": {"queue_id": "direct-q", "value": 8},
                },
                {
                    "type": "buffer_fence_completed",
                    "seq": 74,
                    "session_id": "session-a",
                    "buffer_id": "mesh",
                    "generation": 1,
                    "fence": {"queue_id": "compute-q", "value": 50},
                },
            ]
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("sync_fence_regression", self.problem_codes(mesh["problems"]))
        self.assertTrue(
            any("producer fence compute-q=50" in item["message"] for item in mesh["problems"]),
            mesh["problems"],
        )

    def test_cpu_wait_is_completion_evidence_for_its_queue(self) -> None:
        records = self.base_records()
        completion = self.find(
            records, "buffer_fence_completed", buffer_id="mesh", generation=1
        )
        self.assertEqual(completion["fence"]["queue_id"], "copy-q")
        records.remove(completion)
        records.append(
            {
                "type": "buffer_wait_observed",
                "seq": 75,
                "session_id": "session-a",
                "buffer_id": "mesh",
                "generation": 1,
                "wait_kind": "cpu",
                "queue_id": "copy-q",
                "fence": {"queue_id": "copy-q", "value": 4},
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "complete", result["summary"])
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertTrue(mesh["stages"]["fence_completed"])

    def test_cpu_wait_does_not_cover_another_queue(self) -> None:
        records = self.base_records()
        direct = self.find(
            records, "buffer_fence_completed", buffer_id="mesh", generation=1
        )
        self.assertEqual(direct["fence"]["queue_id"], "copy-q")
        direct_completions = [
            record
            for record in records
            if record.get("type") == "buffer_fence_completed"
            and record.get("buffer_id") == "mesh"
            and record.get("fence", {}).get("queue_id") == "direct-q"
        ]
        self.assertTrue(direct_completions)
        for record in direct_completions:
            records.remove(record)
        records.append(
            {
                "type": "buffer_wait_observed",
                "seq": 78,
                "session_id": "session-a",
                "buffer_id": "mesh",
                "generation": 1,
                "wait_kind": "cpu",
                "queue_id": "copy-q",
                "fence": {"queue_id": "copy-q", "value": 4},
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertTrue(
            any(
                "buffer_fence_completed for direct-q covering fence direct-q=8" in item
                for item in mesh["missing_evidence"]
            ),
            mesh["missing_evidence"],
        )

    def test_release_request_without_reclamation_is_incomplete(self) -> None:
        records = [
            record
            for record in self.base_records()
            if not (
                record.get("type") == "buffer_reclaimed"
                and record.get("buffer_id") == "mesh"
                and record.get("generation") == 1
            )
        ]
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertEqual(mesh["status"], "incomplete")
        self.assertIn("session-a/mesh#1: buffer_reclaimed", mesh["missing_evidence"])

    def test_early_reclamation_is_reported(self) -> None:
        records = self.base_records()
        reclaim = self.find(records, "buffer_reclaimed", buffer_id="mesh", generation=1)
        reclaim["seq"] = 59
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("early_reclamation", self.problem_codes(mesh["problems"]))
        self.assertIn("reclamation_before_release", self.problem_codes(mesh["problems"]))

    # --------------------------------------------------------------- cross-queue
    def test_missing_cross_queue_sync_is_incomplete(self) -> None:
        records = [record for record in self.base_records() if record.get("type") != "buffer_synchronize"]
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertEqual(mesh["status"], "incomplete")
        self.assertTrue(
            any("buffer_synchronize from copy-q to direct-q" in item for item in mesh["missing_evidence"]),
            mesh["missing_evidence"],
        )

    def test_fence_values_on_different_queues_are_not_compared(self) -> None:
        records = self.base_records()
        sync = self.find(records, "buffer_synchronize", buffer_id="mesh", generation=1)
        sync["wait_fence"]["value"] = 0  # Upload fence is copy-q=4; direct-q=0 is a separate timeline.
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "complete", result["summary"])

    def test_cpu_wait_can_order_copy_before_direct_without_claiming_a_queue_wait(self) -> None:
        records = self.base_records()
        sync = self.find(records, "buffer_synchronize", buffer_id="mesh", generation=1)
        sync["type"] = "buffer_wait_observed"
        sync["queue_id"] = "copy-q"
        sync["wait_kind"] = "cpu"
        sync["fence"] = sync.pop("signal_fence")
        for key in ("from_queue_id", "to_queue_id", "wait_fence"):
            del sync[key]
        self.assertEqual(self.validate_records(records)["verdict"], "complete")
        sync["fence"]["value"] -= 1
        self.assertEqual(self.validate_records(records)["verdict"], "incomplete")

    def test_sync_fence_regression_on_same_queue_is_incomplete(self) -> None:
        records = self.base_records()
        sync = self.find(records, "buffer_synchronize", buffer_id="mesh", generation=1)
        sync["signal_fence"]["value"] = 3  # Upload is copy-q=4.
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("sync_fence_regression", self.problem_codes(mesh["problems"]))

    def test_sync_signal_fence_must_name_the_producer_queue(self) -> None:
        records = self.base_records()
        sync = self.find(records, "buffer_synchronize", buffer_id="mesh", generation=1)
        sync["signal_fence"]["queue_id"] = "direct-q"
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        mesh = self.resource(result, "session-a/mesh#1")
        self.assertIn("sync_signal_queue_mismatch", self.problem_codes(mesh["problems"]))

    # ----------------------------------------------------------- frame identity
    def test_numeric_identities_and_frame_token_are_accepted(self) -> None:
        records = self.base_records()
        mesh_creation = self.find(records, "buffer_created", buffer_id="mesh", generation=1)
        mesh_creation["resource"] = 123
        mesh_creation["backing"] = 456
        mesh_creation["gpu_address"] = 789
        mesh_creation["call_rva"] = 0x4EC5496
        for record in records:
            if record.get("type") in ("draw", "command_list_submitted"):
                record["frame_id"] = 7
                record["submission_id"] = 9001
                record["queue_id"] = 3
                record["command_list_id"] = 55
                if "fence" in record:
                    record["fence"]["queue_id"] = 3
            elif record.get("type") == "present":
                del record["frame_id"]
                record["frame_token"] = 7
                record["submission_id"] = 9001
                record["queue_id"] = 3
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "complete", result["summary"])
        self.assertEqual(result["frame_lifecycle"]["frames"][0]["frame_id"], "7")
        self.assertEqual(self.resource(result, "session-a/mesh#1")["resource"], "123")

    def test_mismatched_submission_ids_are_incomplete(self) -> None:
        records = self.base_records()
        draw = self.find(records, "draw", submission_id="sub-1")
        draw["submission_id"] = "sub-2"
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        self.assertEqual(result["frame_lifecycle"]["frame_count"], 2)
        codes = self.problem_codes(result["frame_lifecycle"]["problems"])
        self.assertIn("submission_mismatch", codes)
        self.assertEqual(
            self.frame(result, "session-a/frame=frame-1/submission=sub-1")["status"], "incomplete"
        )

    def test_mismatched_frame_ids_are_incomplete(self) -> None:
        records = self.base_records()
        present = self.find(records, "present", submission_id="sub-1")
        present["frame_id"] = "frame-2"
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        frame = self.frame(result, "session-a/frame=frame-1/submission=sub-1")
        self.assertIn("frame_mismatch", self.problem_codes(frame["problems"]))

    def test_adjacent_draw_and_present_do_not_replace_a_submission(self) -> None:
        records = [
            record for record in self.base_records() if record.get("type") != "command_list_submitted"
        ]
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        frame = self.frame(result, "session-a/frame=frame-1/submission=sub-1")
        self.assertIn("session-a/frame=frame-1/submission=sub-1: command_list_submitted", frame["missing_evidence"])

    def test_failed_present_is_reported(self) -> None:
        records = self.base_records()
        present = self.find(records, "present", submission_id="sub-1")
        present["present_status"] = "failed"
        present["original_hresult"] = -2005270523
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        frame = self.frame(result, "session-a/frame=frame-1/submission=sub-1")
        self.assertEqual(frame["status"], "failed")
        self.assertEqual(frame["original_hresult"], -2005270523)
        self.assertIn("present_failed", self.problem_codes(frame["problems"]))
        self.assertIn("present_status=failed", validator.render_text(result))

    def test_occluded_present_is_reported(self) -> None:
        records = self.base_records()
        present = self.find(records, "present", submission_id="sub-1")
        present["present_status"] = "occluded"
        present["original_hresult"] = 0x087A0001
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        frame = self.frame(result, "session-a/frame=frame-1/submission=sub-1")
        self.assertEqual(frame["status"], "occluded")
        self.assertIn("present_occluded", self.problem_codes(frame["problems"]))

    def test_success_status_with_occluded_hresult_is_reported_as_occluded(self) -> None:
        records = self.base_records()
        present = self.find(records, "present", submission_id="sub-1")
        present["original_hresult"] = 0x087A0001
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        frame = self.frame(result, "session-a/frame=frame-1/submission=sub-1")
        self.assertEqual(frame["status"], "occluded")

    # --------------------------------------------------------- missing / invalid
    def test_missing_field_is_incomplete_not_invalid(self) -> None:
        records = self.base_records()
        present = self.find(records, "present", submission_id="sub-1")
        del present["queue_id"]
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        self.assertTrue(
            any(item.endswith("(present).queue_id") for item in result["missing_evidence"]),
            result["missing_evidence"],
        )

    def test_live_origin_requires_capture_provenance(self) -> None:
        records = self.base_records()
        header = records[0]
        header["origin_kind"] = "live_session"
        header["origin_id"] = "live-session-1"
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "incomplete")
        self.assertEqual(result["provenance"]["status"], "incomplete")
        self.assertEqual(result["trace"]["origin"]["kind"], "live_session")
        for field in ("capture_run_id", "build_id", "source"):
            self.assertIn(f"trace_header.{field}", result["provenance"]["missing_evidence"])

    def test_live_origin_with_capture_provenance_passes(self) -> None:
        records = self.base_records()
        header = records[0]
        header.update(
            {
                "origin_kind": "live_session",
                "origin_id": "live-session-1",
                "capture_run_id": "capture-run-0001",
                "build_id": "sha256:deadbeef",
                "source": "offline-host",
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "complete", result["summary"])
        self.assertEqual(result["trace"]["origin"]["capture_run_id"], "capture-run-0001")
        self.assertEqual(result["trace"]["origin"]["build_id"], "sha256:deadbeef")

    def test_reference_capture_origin_is_preserved(self) -> None:
        records = self.base_records()
        header = records[0]
        header.update(
            {
                "origin_kind": "reference_capture",
                "origin_id": "reference-run-1",
                "source": "reference/run-1.jsonl",
            }
        )
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "complete")
        self.assertEqual(result["trace"]["origin"]["kind"], "reference_capture")
        self.assertEqual(result["trace"]["origin"]["source"], "reference/run-1.jsonl")

    def test_malformed_input_is_invalid(self) -> None:
        self.counter += 1
        path = Path(self.temp.name) / f"malformed-{self.counter}.jsonl"
        path.write_text('{"type":"trace_header"}\n{not json}\n', encoding="utf-8")
        result = validator.validate_trace(path)
        self.assertEqual(result["verdict"], "invalid")
        self.assertEqual(result["errors"][0]["code"], "malformed_json")
        self.assertEqual(validator.EXIT_CODES[result["verdict"]], 2)

    def test_unsupported_schema_is_invalid(self) -> None:
        records = self.base_records()
        records[0]["schema"] = "project6.renderer_trace.v0"
        result = self.validate_records(records)
        self.assertEqual(result["verdict"], "invalid")
        self.assertIn("unsupported_schema", {item["code"] for item in result["errors"]})


if __name__ == "__main__":
    unittest.main()
