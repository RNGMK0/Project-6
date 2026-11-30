import json
from pathlib import Path
import tempfile
import unittest

from tools.xcl.summarize_live_observation import SCHEMA, summarize


def row(path="title_heap", timestamp=10, caller=0x123, device=100):
    return {"path": path, "elapsed_us": timestamp, "thread": 9, "caller_rva": caller,
            "device": device, "object": timestamp + 2, "address": None,
            "bytes": 256, "queue_type": 0, "hresult": 0}


class LiveObservationTest(unittest.TestCase):
    def from_rows(self, rows, *, tail="", capacity=4):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "observation.jsonl"
            header = {"schema": SCHEMA, "capacity_per_path": capacity}
            data = "".join(json.dumps(entry) + "\n" for entry in [header, *rows])
            path.write_bytes((data + tail).encode())
            return summarize(path)

    def test_chronology_and_device_filter(self):
        first = row("title_layout", 10)
        direct_queue = row("queue", 1)
        result = self.from_rows([
            row(timestamp=30), row(timestamp=7, caller=None), first,
            row("queue", 2, device=200), direct_queue,
        ])
        self.assertEqual(result["first_title_buffer"], first)
        self.assertEqual(result["title_buffer_creations"], 2)
        self.assertEqual(result["same_device_title_queues"], [direct_queue])

    def test_keeps_complete_evidence_after_truncated_tail(self):
        result = self.from_rows([row()], tail='{"path":')
        self.assertEqual(result["first_title_buffer"], row())
        self.assertTrue(result["incomplete_final_line"])

    def test_missing_title_origin_and_capacity(self):
        result = self.from_rows([row(caller=None)])
        self.assertIsNone(result["first_title_buffer"])
        with self.assertRaisesRegex(ValueError, "capacity exceeded"):
            self.from_rows([row(), row(timestamp=20)], capacity=1)
