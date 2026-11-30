#!/usr/bin/env python3
"""Validate captured Project 6 renderer events offline.

The input is versioned JSON Lines. The validator is deliberately independent of
the title, the Xbox dump, D3D12, and the live runtime. It only consumes events a
host recorder writes.

Two paths are checked independently:

* buffer lifecycle: create -> upload -> (cross-queue sync) -> bind -> last GPU
  use -> release request -> reclamation.
* frame lifecycle: draw -> command-list submission -> successful present.

Identities are explicit. Log adjacency is never treated as evidence. Missing
fields make the trace incomplete; malformed or unversioned input is invalid.

Run ``python tools/renderer_trace_validate.py --help`` for the CLI.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable


TRACE_SCHEMA = "project6.renderer_trace.v1"
RESULT_SCHEMA = "project6.renderer_trace.validation.v1"
TOOL_NAME = "renderer_trace_validate"
TOOL_VERSION = "1.0.0"

ORIGIN_KINDS = {"authored_fixture", "reference_capture", "live_session"}
QUEUE_KINDS = {"copy", "direct", "compute"}
PRESENT_STATUSES = {"success", "failed", "occluded"}

BUFFER_EVENTS = {
    "buffer_created",
    "buffer_upload",
    "buffer_bind",
    "buffer_synchronize",
    "buffer_last_use",
    "buffer_readback",
    "buffer_wait_observed",
    "buffer_resolve",
    "buffer_fence_completed",
    "buffer_release_requested",
    "buffer_reclaimed",
}
FRAME_EVENTS = {"draw", "command_list_submitted", "present"}
KNOWN_EVENTS = BUFFER_EVENTS | FRAME_EVENTS

EXIT_CODES = {"complete": 0, "incomplete": 1, "invalid": 2}

DXGI_STATUS_OCCLUDED = 0x087A0001


@dataclass
class Event:
    line: int
    kind: str
    record: dict[str, Any]
    seq: int | None

    @property
    def locator(self) -> str:
        return f"line {self.line} ({self.kind})"


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _read_text(record: dict[str, Any], field: str, locator: str, sink: list[str]) -> str | None:
    value = record.get(field)
    if not isinstance(value, str) or not value.strip():
        sink.append(f"{locator}.{field}")
        return None
    return value


def _read_id(record: dict[str, Any], field: str, locator: str, sink: list[str]) -> str | None:
    value = record.get(field)
    if isinstance(value, str) and value.strip():
        return value
    if _is_int(value) and value >= 0:
        return str(value)
    sink.append(f"{locator}.{field}")
    return None


def _optional_id(record: dict[str, Any], field: str, sink: list[str], locator: str) -> str | None:
    value = record.get(field)
    if value is None:
        return None
    if isinstance(value, str) and value.strip():
        return value
    if _is_int(value) and value >= 0:
        return str(value)
    sink.append(f"{locator}.{field}")
    return None


def _optional_text(record: dict[str, Any], field: str, sink: list[str], locator: str) -> str | None:
    value = record.get(field)
    if value is None:
        return None
    if not isinstance(value, str) or not value.strip():
        sink.append(f"{locator}.{field}")
        return None
    return value


def _read_frame_identity(record: dict[str, Any], locator: str, sink: list[str]) -> str | None:
    if "frame_id" in record:
        return _read_id(record, "frame_id", locator, sink)
    if "frame_token" in record:
        return _read_id(record, "frame_token", locator, sink)
    sink.append(f"{locator}.frame_id")
    return None


def _read_int(
    record: dict[str, Any], field: str, locator: str, sink: list[str], minimum: int | None = None
) -> int | None:
    value = record.get(field)
    if not _is_int(value):
        sink.append(f"{locator}.{field}")
        return None
    if minimum is not None and value < minimum:
        sink.append(f"{locator}.{field}")
        return None
    return value


def _read_fence(record: dict[str, Any], field: str, locator: str, sink: list[str]) -> dict[str, Any] | None:
    value = record.get(field)
    path = f"{locator}.{field}"
    if not isinstance(value, dict):
        sink.append(path)
        return None
    queue = _read_id(value, "queue_id", path, sink)
    number = _read_int(value, "value", path, sink, minimum=0)
    if queue is None or number is None:
        return None
    return {"queue_id": queue, "value": number}


def _dedupe(items: Iterable[str]) -> list[str]:
    seen: set[str] = set()
    result: list[str] = []
    for item in items:
        if item not in seen:
            seen.add(item)
            result.append(item)
    return result


def _seq_key(event: Event) -> tuple[int, int]:
    return (event.seq if event.seq is not None else 1 << 62, event.line)


def _stage(stages: dict[str, list[dict[str, Any]]], name: str, event: Event) -> None:
    stages[name].append({"seq": event.seq, "line": event.line})


class Validator:
    def __init__(
        self,
        path: Path,
        raw: bytes,
        records: list[tuple[int, dict[str, Any]]],
        parse_errors: list[dict[str, Any]],
    ) -> None:
        self.path = path
        self.raw = raw
        self.records = records
        self.errors = parse_errors
        self.missing: list[str] = []
        self.header: dict[str, Any] | None = None
        self.origin: dict[str, Any] = {}
        self.provenance_missing: list[str] = []
        self.events: list[Event] = []

    def error(self, code: str, message: str, evidence: str, line: int | None = None) -> None:
        item: dict[str, Any] = {"code": code, "message": message, "evidence": evidence}
        if line is not None:
            item["line"] = line
        self.errors.append(item)

    # ------------------------------------------------------------------ header
    def _validate_header(self) -> None:
        if not self.records:
            self.error("missing_header", "trace contains no records", "trace_header")
            return

        first_line, first = self.records[0]
        if first.get("type") != "trace_header":
            self.error(
                "header_not_first",
                "the first record is not a trace_header",
                f"line {first_line}",
                first_line,
            )
            return

        headers = [(line, record) for line, record in self.records if record.get("type") == "trace_header"]
        if len(headers) > 1:
            self.error(
                "duplicate_header",
                "trace contains more than one trace_header",
                f"lines {[line for line, _ in headers]}",
            )

        header = first
        self.header = header
        schema = header.get("schema")
        if not isinstance(schema, str) or not schema:
            self.error("missing_schema", "trace_header has no schema", "trace_header.schema", first_line)
        elif schema != TRACE_SCHEMA:
            self.error(
                "unsupported_schema",
                f"expected {TRACE_SCHEMA}, found {schema}",
                "trace_header.schema",
                first_line,
            )

        origin_kind = _read_text(header, "origin_kind", "trace_header", self.provenance_missing)
        if origin_kind is not None and origin_kind not in ORIGIN_KINDS:
            self.error(
                "invalid_origin_kind",
                f"origin_kind must be one of {sorted(ORIGIN_KINDS)}",
                "trace_header.origin_kind",
                first_line,
            )
        origin_id = _read_id(header, "origin_id", "trace_header", self.provenance_missing)
        producer = _read_text(header, "producer", "trace_header", self.provenance_missing)
        created_utc = _read_text(header, "created_utc", "trace_header", self.provenance_missing)

        capture_run_id = None
        build_id = None
        source = None
        if origin_kind == "live_session":
            capture_run_id = _read_text(header, "capture_run_id", "trace_header", self.provenance_missing)
            build_id = _read_text(header, "build_id", "trace_header", self.provenance_missing)
            source = _read_text(header, "source", "trace_header", self.provenance_missing)
        elif origin_kind == "reference_capture":
            source = _read_text(header, "source", "trace_header", self.provenance_missing)
        else:
            source = _optional_text(header, "source", self.provenance_missing, "trace_header")

        self.origin = {
            "kind": origin_kind,
            "id": origin_id,
            "producer": producer,
            "created_utc": created_utc,
            "capture_run_id": capture_run_id,
            "build_id": build_id,
            "source": source,
        }

    # ------------------------------------------------------------------ events
    def _collect_events(self) -> None:
        seen_seq: dict[int, int] = {}
        for line, record in self.records[1:]:
            kind = record.get("type")
            if not isinstance(kind, str) or not kind:
                self.error("missing_event_type", "record has no type", f"line {line}", line)
                continue
            if kind == "trace_header":
                continue
            if kind not in KNOWN_EVENTS:
                self.error("unknown_event_type", f"unknown event type {kind}", f"line {line}", line)
                continue

            locator = f"line {line} ({kind})"
            seq = record.get("seq")
            if not _is_int(seq) or seq < 0:
                self.missing.append(f"{locator}.seq")
                seq = None
            else:
                if seq in seen_seq:
                    self.error(
                        "duplicate_seq",
                        f"seq {seq} also appears on line {seen_seq[seq]}",
                        f"line {line} ({kind}).seq",
                        line,
                    )
                else:
                    seen_seq[seq] = line

            self.events.append(Event(line=line, kind=kind, record=record, seq=seq))

        self.events.sort(key=_seq_key)


    def _queue_kind(self, event: Event, sink: list[str]) -> str | None:
        value = _read_text(event.record, "queue_kind", event.locator, sink)
        if value is not None and value not in QUEUE_KINDS:
            self.error(
                "invalid_queue_kind",
                f"queue_kind must be one of {sorted(QUEUE_KINDS)}",
                f"{event.locator}.queue_kind",
                event.line,
            )
            return None
        return value

    # ----------------------------------------------------------------- buffers
    def _validate_buffers(self) -> tuple[list[dict[str, Any]], list[str]]:
        grouped: dict[tuple[str, str, int], list[Event]] = defaultdict(list)
        unkeyed: list[dict[str, Any]] = []
        for event in self.events:
            if event.kind not in BUFFER_EVENTS:
                continue
            key_missing: list[str] = []
            session = _read_id(event.record, "session_id", event.locator, key_missing)
            buffer_id = _read_id(event.record, "buffer_id", event.locator, key_missing)
            generation = _read_int(event.record, "generation", event.locator, key_missing, minimum=0)
            if session is None or buffer_id is None or generation is None:
                self.missing.extend(key_missing)
                unkeyed.append(
                    {
                        "key": None,
                        "event_type": event.kind,
                        "line": event.line,
                        "status": "incomplete",
                        "missing_evidence": _dedupe(key_missing),
                        "problems": [
                            {
                                "code": "unkeyed_buffer_event",
                                "message": "buffer event has no session/resource/generation key",
                                "evidence": event.locator,
                            }
                        ],
                    }
                )
                continue
            grouped[(session, buffer_id, generation)].append(event)

        records: list[dict[str, Any]] = []
        for key in sorted(grouped):
            records.append(self._validate_resource(key, grouped[key]))
        records.extend(unkeyed)

        path_missing: list[str] = []
        if not records:
            path_missing.append("buffer lifecycle: no buffer events")
        return records, path_missing

    def _validate_resource(self, key: tuple[str, str, int], events: list[Event]) -> dict[str, Any]:
        session, buffer_id, generation = key
        label = f"{session}/{buffer_id}#{generation}"
        missing: list[str] = []
        problems: list[dict[str, Any]] = []
        stages: dict[str, list[dict[str, Any]]] = {
            "created": [],
            "uploaded": [],
            "synchronized": [],
            "bound": [],
            "resolved": [],
            "readback": [],
            "last_gpu_use": [],
            "fence_completed": [],
            "release_requested": [],
            "reclaimed": [],
        }

        def problem(code: str, message: str, evidence: str) -> None:
            item = {"code": code, "message": message, "evidence": evidence}
            if item not in problems:
                problems.append(item)

        created: list[Event] = []
        uploads: list[dict[str, Any]] = []
        binds: list[dict[str, Any]] = []
        syncs: list[dict[str, Any]] = []
        last_uses: list[dict[str, Any]] = []
        completions: list[dict[str, Any]] = []
        releases: list[Event] = []
        reclaims: list[dict[str, Any]] = []
        creation_resource: str | None = None

        for event in sorted(events, key=_seq_key):
            record = event.record
            if event.kind == "buffer_created":
                resource = _read_id(record, "resource", event.locator, missing)
                _optional_id(record, "backing", missing, event.locator)
                _optional_id(record, "gpu_address", missing, event.locator)
                if resource is not None:
                    creation_resource = resource
                created.append(event)
                _stage(stages, "created", event)
            elif event.kind == "buffer_upload":
                queue = _read_id(record, "queue_id", event.locator, missing)
                kind = self._queue_kind(event, missing)
                fence = _read_fence(record, "fence", event.locator, missing)
                _optional_id(record, "submission_id", missing, event.locator)
                _optional_text(record, "direction", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"upload fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                uploads.append({"event": event, "queue": queue, "kind": kind, "fence": fence})
                _stage(stages, "uploaded", event)
            elif event.kind == "buffer_bind":
                queue = _read_id(record, "queue_id", event.locator, missing)
                kind = self._queue_kind(event, missing)
                _optional_id(record, "command_list_id", missing, event.locator)
                _optional_id(record, "frame_id", missing, event.locator)
                _optional_id(record, "submission_id", missing, event.locator)
                binds.append({"event": event, "queue": queue, "kind": kind})
                _stage(stages, "bound", event)
            elif event.kind == "buffer_readback":
                queue = _read_id(record, "queue_id", event.locator, missing)
                kind = self._queue_kind(event, missing)
                fence = _read_fence(record, "fence", event.locator, missing)
                _read_int(record, "bytes", event.locator, missing, minimum=0)
                _optional_text(record, "direction", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"readback fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                # A GPU readback is a GPU read use, but it is not a native bind.
                last_uses.append({"event": event, "queue": queue, "fence": fence})
                _stage(stages, "readback", event)
                _stage(stages, "last_gpu_use", event)
            elif event.kind == "buffer_wait_observed":
                wait_kind = _read_text(record, "wait_kind", event.locator, missing)
                fence = _read_fence(record, "fence", event.locator, missing)
                queue = _optional_id(record, "queue_id", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"wait fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                resolved_queue = queue or (fence["queue_id"] if fence is not None else None)
                # A CPU wait that observed this fence complete is completion
                # evidence for the queue, recorded separately from submission.
                if wait_kind == "cpu" and fence is not None:
                    completions.append({"event": event, "queue": resolved_queue, "fence": fence})
                    _stage(stages, "fence_completed", event)
            elif event.kind == "buffer_resolve":
                _read_id(record, "gpu_address", event.locator, missing)
                _optional_id(record, "queue_id", missing, event.locator)
                _stage(stages, "resolved", event)
            elif event.kind == "buffer_synchronize":
                from_queue = _read_id(record, "from_queue_id", event.locator, missing)
                to_queue = _read_id(record, "to_queue_id", event.locator, missing)
                signal = _read_fence(record, "signal_fence", event.locator, missing)
                wait = _read_fence(record, "wait_fence", event.locator, missing)
                if signal is not None and from_queue is not None and signal["queue_id"] != from_queue:
                    problem(
                        "sync_signal_queue_mismatch",
                        f"signal fence queue {signal['queue_id']} does not match from_queue_id {from_queue}",
                        event.locator,
                    )
                if wait is not None and to_queue is not None and wait["queue_id"] != to_queue:
                    problem(
                        "sync_wait_queue_mismatch",
                        f"wait fence queue {wait['queue_id']} does not match to_queue_id {to_queue}",
                        event.locator,
                    )
                syncs.append(
                    {
                        "event": event,
                        "from": from_queue,
                        "to": to_queue,
                        "signal": signal,
                        "wait": wait,
                    }
                )
                _stage(stages, "synchronized", event)
            elif event.kind == "buffer_last_use":
                queue = _read_id(record, "queue_id", event.locator, missing)
                fence = _read_fence(record, "fence", event.locator, missing)
                _optional_id(record, "submission_id", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"last-use fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                last_uses.append({"event": event, "queue": queue, "fence": fence})
                _stage(stages, "last_gpu_use", event)
            elif event.kind == "buffer_fence_completed":
                fence = _read_fence(record, "fence", event.locator, missing)
                queue = _optional_id(record, "queue_id", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"completion fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                resolved_queue = queue or (fence["queue_id"] if fence is not None else None)
                completions.append({"event": event, "queue": resolved_queue, "fence": fence})
                _stage(stages, "fence_completed", event)
            elif event.kind == "buffer_release_requested":
                _optional_id(record, "call_rva", missing, event.locator)
                _optional_text(record, "reason", missing, event.locator)
                releases.append(event)
                _stage(stages, "release_requested", event)
            elif event.kind == "buffer_reclaimed":
                fence = _read_fence(record, "fence", event.locator, missing)
                queue = _optional_id(record, "queue_id", missing, event.locator)
                _optional_text(record, "kind", missing, event.locator)
                if fence is not None and queue is not None and fence["queue_id"] != queue:
                    problem(
                        "fence_queue_mismatch",
                        f"reclamation fence queue {fence['queue_id']} does not match queue {queue}",
                        event.locator,
                    )
                reclaims.append({"event": event, "fence": fence})
                _stage(stages, "reclaimed", event)

        required = {
            "created": "buffer_created",
            "uploaded": "buffer_upload",
            "bound": "buffer_bind",
            "last_gpu_use": "buffer_last_use",
            "release_requested": "buffer_release_requested",
            "reclaimed": "buffer_reclaimed",
        }
        for stage, event_type in required.items():
            if not stages[stage]:
                missing.append(f"{label}: {event_type}")

        if len(created) > 1:
            problem("duplicate_creation", "more than one creation for this resource generation", label)

        for event in events:
            raw_resource = event.record.get("resource")
            if raw_resource is None:
                continue
            if isinstance(raw_resource, str) and raw_resource.strip():
                resource = raw_resource
            elif _is_int(raw_resource) and raw_resource >= 0:
                resource = str(raw_resource)
            else:
                missing.append(f"{event.locator}.resource")
                continue
            if creation_resource is not None and resource != creation_resource:
                problem(
                    "resource_identity_mismatch",
                    f"resource {resource} does not match creation resource {creation_resource}",
                    event.locator,
                )

        def seq_of(event: Event) -> int | None:
            return event.seq

        first_created = min((seq_of(event) for event in created if seq_of(event) is not None), default=None)
        for upload in uploads:
            seq = seq_of(upload["event"])
            if first_created is not None and seq is not None and seq < first_created:
                problem("order_violation", "buffer_upload precedes buffer_created", upload["event"].locator)

        first_upload = min(
            (seq_of(upload["event"]) for upload in uploads if seq_of(upload["event"]) is not None), default=None
        )
        for bind in binds:
            seq = seq_of(bind["event"])
            if first_upload is not None and seq is not None and seq < first_upload:
                problem("order_violation", "buffer_bind precedes buffer_upload", bind["event"].locator)

        first_bind = min(
            (seq_of(bind["event"]) for bind in binds if seq_of(bind["event"]) is not None), default=None
        )
        for use in last_uses:
            seq = seq_of(use["event"])
            if first_bind is not None and seq is not None and seq < first_bind:
                problem("order_violation", "buffer_last_use precedes buffer_bind", use["event"].locator)

        latest_use = max(
            (seq_of(use["event"]) for use in last_uses if seq_of(use["event"]) is not None), default=None
        )
        for release in releases:
            seq = seq_of(release)
            if latest_use is not None and seq is not None and seq < latest_use:
                problem("premature_release", "release was requested before the last GPU use", release.locator)

        first_release = min((seq_of(event) for event in releases if seq_of(event) is not None), default=None)
        for reclaim in reclaims:
            seq = seq_of(reclaim["event"])
            if first_release is not None and seq is not None and seq < first_release:
                problem(
                    "reclamation_before_release",
                    "resource was reclaimed before the release request",
                    reclaim["event"].locator,
                )

        latest_pre_reclaim = max(
            [
                value
                for value in (
                    first_created,
                    max(
                        (seq_of(upload["event"]) for upload in uploads if seq_of(upload["event"]) is not None),
                        default=None,
                    ),
                    max(
                        (seq_of(bind["event"]) for bind in binds if seq_of(bind["event"]) is not None),
                        default=None,
                    ),
                    latest_use,
                )
                if value is not None
            ],
            default=None,
        )
        for reclaim in reclaims:
            seq = seq_of(reclaim["event"])
            if latest_pre_reclaim is not None and seq is not None and seq < latest_pre_reclaim:
                problem(
                    "early_reclamation",
                    f"reclamation seq {seq} precedes required lifecycle evidence at seq {latest_pre_reclaim}",
                    reclaim["event"].locator,
                )

        requirements: dict[str, dict[str, Any]] = {}

        def add_requirement(queue: str, fence: dict[str, Any], event: Event, kind: str) -> None:
            item = requirements.setdefault(queue, {"value": -1, "seq": None, "evidence": []})
            if fence["value"] > item["value"]:
                item["value"] = fence["value"]
            if event.seq is not None and (item["seq"] is None or event.seq > item["seq"]):
                item["seq"] = event.seq
            item["evidence"].append(f"{event.locator} ({kind})")

        for upload in uploads:
            if upload["fence"] is not None:
                add_requirement(upload["fence"]["queue_id"], upload["fence"], upload["event"], "upload")
        for use in last_uses:
            if use["fence"] is not None:
                add_requirement(use["fence"]["queue_id"], use["fence"], use["event"], "last_use")

        covering_completions: dict[str, dict[str, Any]] = {}
        for queue, requirement in requirements.items():
            required_value = requirement["value"]
            required_seq = requirement["seq"]
            candidates = [
                completion
                for completion in completions
                if completion["queue"] == queue
                and completion["fence"] is not None
                and completion["fence"]["value"] >= required_value
                and completion["event"].seq is not None
                and (required_seq is None or completion["event"].seq > required_seq)
            ]
            if not candidates:
                lower = [
                    completion
                    for completion in completions
                    if completion["queue"] == queue and completion["fence"] is not None
                ]
                if lower:
                    problem(
                        "fence_completion_regression",
                        f"completion on {queue} does not cover required fence {queue}={required_value}",
                        lower[-1]["event"].locator,
                    )
                missing.append(
                    f"{label}: buffer_fence_completed for {queue} covering fence {queue}={required_value} "
                    f"after {', '.join(requirement['evidence'])}"
                )
                continue
            covering_completions[queue] = min(
                candidates, key=lambda completion: completion["event"].seq or 0
            )

        for queue, completion in covering_completions.items():
            completion_seq = completion["event"].seq
            for reclaim in reclaims:
                reclaim_seq = reclaim["event"].seq
                if completion_seq is not None and reclaim_seq is not None and reclaim_seq < completion_seq:
                    problem(
                        "reclamation_before_fence_completion",
                        f"reclamation seq {reclaim_seq} precedes {queue} completion seq {completion_seq}",
                        reclaim["event"].locator,
                    )

        for upload in uploads:
            uq = upload["queue"]
            ukind = upload["kind"]
            useq = seq_of(upload["event"])
            for bind in binds:
                bq = bind["queue"]
                bkind = bind["kind"]
                bseq = seq_of(bind["event"])
                if uq is None or bq is None or useq is None or bseq is None or useq >= bseq:
                    continue
                needs_sync = uq != bq or (ukind == "copy" and bkind == "direct")
                if not needs_sync:
                    continue
                covered_by_cpu_wait = any(
                    completion["event"].kind == "buffer_wait_observed"
                    and completion["event"].seq is not None
                    and useq < completion["event"].seq < bseq
                    and completion["queue"] == uq
                    and completion["fence"]["value"] >= upload["fence"]["value"]
                    for completion in completions
                ) if upload["fence"] is not None else False
                if covered_by_cpu_wait:
                    continue
                candidates = [
                    sync
                    for sync in syncs
                    if sync["event"].seq is not None
                    and useq < sync["event"].seq < bseq
                    and sync["from"] == uq
                    and sync["to"] == bq
                ]
                if not candidates:
                    missing.append(
                        f"{label}: buffer_synchronize from {uq} to {bq} "
                        f"between upload seq {useq} and bind seq {bseq}"
                    )

        for sync in syncs:
            from_queue = sync["from"]
            to_queue = sync["to"]
            signal = sync["signal"]
            wait = sync["wait"]
            sync_seq = sync["event"].seq
            if from_queue is None or to_queue is None or signal is None or wait is None or sync_seq is None:
                continue

            if signal["queue_id"] == from_queue:
                producer_values = [
                    fence["value"]
                    for fence in (
                        [upload["fence"] for upload in uploads if upload["event"].seq is not None and upload["event"].seq < sync_seq]
                        + [use["fence"] for use in last_uses if use["event"].seq is not None and use["event"].seq < sync_seq]
                    )
                    if fence is not None and fence["queue_id"] == from_queue
                ]
                if producer_values and signal["value"] < max(producer_values):
                    problem(
                        "sync_fence_regression",
                        f"signal fence {signal['queue_id']}={signal['value']} does not cover "
                        f"producer fence {from_queue}={max(producer_values)}",
                        sync["event"].locator,
                    )

            consumer_candidates = [
                completion
                for completion in completions
                if completion["queue"] == to_queue
                and completion["fence"] is not None
                and completion["fence"]["value"] >= wait["value"]
                and completion["event"].seq is not None
                and completion["event"].seq > sync_seq
            ]
            if not consumer_candidates:
                lower = [
                    completion
                    for completion in completions
                    if completion["queue"] == to_queue and completion["fence"] is not None
                ]
                if lower:
                    problem(
                        "cross_queue_wait_regression",
                        f"consumer {to_queue} completion does not cover wait "
                        f"{wait['queue_id']}={wait['value']}",
                        lower[-1]["event"].locator,
                    )
                missing.append(
                    f"{label}: buffer_fence_completed for {to_queue} covering cross-queue wait "
                    f"{wait['queue_id']}={wait['value']} after sync seq {sync_seq}"
                )

        last_use_with_fence = next(
            (use for use in reversed(last_uses) if use["fence"] is not None and use["event"].seq is not None),
            None,
        )
        if last_use_with_fence is not None:
            use_fence = last_use_with_fence["fence"]
            use_seq = last_use_with_fence["event"].seq
            for reclaim in reclaims:
                fence = reclaim["fence"]
                reclaim_seq = reclaim["event"].seq
                if fence is None or reclaim_seq is None:
                    continue
                if fence["queue_id"] == use_fence["queue_id"]:
                    if fence["value"] < use_fence["value"]:
                        problem(
                            "reclaim_fence_regression",
                            f"reclamation fence {fence['queue_id']}={fence['value']} does not cover "
                            f"last-use fence {use_fence['queue_id']}={use_fence['value']}",
                            reclaim["event"].locator,
                        )
                else:
                    dependency = any(
                        sync["event"].seq is not None
                        and use_seq is not None
                        and sync["event"].seq > use_seq
                        and sync["event"].seq < reclaim_seq
                        and sync["from"] == use_fence["queue_id"]
                        and sync["to"] == fence["queue_id"]
                        for sync in syncs
                    )
                    if not dependency:
                        problem(
                            "cross_queue_reclaim_without_dependency",
                            f"reclamation fence on {fence['queue_id']} cannot prove completion of "
                            f"last use on {use_fence['queue_id']} without an explicit dependency",
                            reclaim["event"].locator,
                        )

        self.missing.extend(missing)
        status = "complete" if not missing and not problems else "incomplete"
        return {
            "key": label,
            "session_id": session,
            "buffer_id": buffer_id,
            "generation": generation,
            "resource": creation_resource,
            "status": status,
            "stages": {name: stages[name] for name in stages},
            "missing_evidence": _dedupe(missing),
            "problems": problems,
        }


    def _present_status(self, event: Event, sink: list[str]) -> str | None:
        value = _read_text(event.record, "present_status", event.locator, sink)
        if value is not None and value not in PRESENT_STATUSES:
            self.error(
                "invalid_present_status",
                f"present_status must be one of {sorted(PRESENT_STATUSES)}",
                f"{event.locator}.present_status",
                event.line,
            )
            return None
        return value

    # ------------------------------------------------------------------ frames
    def _validate_frames(self) -> tuple[list[dict[str, Any]], list[str]]:
        grouped: dict[tuple[str, str], dict[str, list[Event]]] = defaultdict(
            lambda: {"submissions": [], "draws": [], "presents": []}
        )
        unkeyed: list[dict[str, Any]] = []
        for event in self.events:
            if event.kind not in FRAME_EVENTS:
                continue
            key_missing: list[str] = []
            session = _read_id(event.record, "session_id", event.locator, key_missing)
            submission_id = _read_id(event.record, "submission_id", event.locator, key_missing)
            if session is None or submission_id is None:
                self.missing.extend(key_missing)
                unkeyed.append(
                    {
                        "key": None,
                        "event_type": event.kind,
                        "line": event.line,
                        "status": "incomplete",
                        "missing_evidence": _dedupe(key_missing),
                        "problems": [
                            {
                                "code": "unkeyed_frame_event",
                                "message": "frame event has no session/submission identity",
                                "evidence": event.locator,
                            }
                        ],
                    }
                )
                continue
            bucket = grouped[(session, submission_id)]
            if event.kind == "draw":
                bucket["draws"].append(event)
            elif event.kind == "command_list_submitted":
                bucket["submissions"].append(event)
            else:
                bucket["presents"].append(event)

        by_frame: dict[tuple[str, str], dict[str, Any]] = defaultdict(
            lambda: {"submission_ids": set(), "submissions": [], "draws": [], "presents": []}
        )
        for (session, submission_id), bucket in grouped.items():
            for name in ("submissions", "draws", "presents"):
                for event in bucket[name]:
                    frame_id = event.record.get("frame_id")
                    if isinstance(frame_id, str) and frame_id:
                        index = by_frame[(session, frame_id)]
                        index["submission_ids"].add(submission_id)
                        index[name].append(event)

        records: list[dict[str, Any]] = []
        for key in sorted(grouped):
            records.append(self._validate_frame(key, grouped[key], by_frame))
        records.extend(unkeyed)

        path_missing: list[str] = []
        if not records:
            path_missing.append("frame lifecycle: no frame events")
        return records, path_missing

    def _validate_frame(
        self,
        key: tuple[str, str],
        bucket: dict[str, list[Event]],
        by_frame: dict[tuple[str, str], dict[str, Any]],
    ) -> dict[str, Any]:
        session, submission_id = key
        missing: list[str] = []
        problems: list[dict[str, Any]] = []
        stages: dict[str, list[dict[str, Any]]] = {"draw": [], "submitted": [], "present": []}

        def problem(code: str, message: str, evidence: str) -> None:
            item = {"code": code, "message": message, "evidence": evidence}
            if item not in problems:
                problems.append(item)

        submissions: list[dict[str, Any]] = []
        draws: list[dict[str, Any]] = []
        presents: list[dict[str, Any]] = []

        for event in sorted(bucket["submissions"], key=_seq_key):
            frame_id = _read_frame_identity(event.record, event.locator, missing)
            queue_id = _read_id(event.record, "queue_id", event.locator, missing)
            command_list_id = _read_id(event.record, "command_list_id", event.locator, missing)
            fence = _read_fence(event.record, "fence", event.locator, missing)
            if fence is not None and queue_id is not None and fence["queue_id"] != queue_id:
                problem(
                    "fence_queue_mismatch",
                    f"submission fence queue {fence['queue_id']} does not match queue {queue_id}",
                    event.locator,
                )
            submissions.append(
                {
                    "event": event,
                    "frame_id": frame_id,
                    "queue_id": queue_id,
                    "command_list_id": command_list_id,
                    "fence": fence,
                }
            )
            _stage(stages, "submitted", event)

        for event in sorted(bucket["draws"], key=_seq_key):
            frame_id = _read_frame_identity(event.record, event.locator, missing)
            queue_id = _read_id(event.record, "queue_id", event.locator, missing)
            command_list_id = _read_id(event.record, "command_list_id", event.locator, missing)
            _optional_id(event.record, "draw_id", missing, event.locator)
            draws.append(
                {
                    "event": event,
                    "frame_id": frame_id,
                    "queue_id": queue_id,
                    "command_list_id": command_list_id,
                }
            )
            _stage(stages, "draw", event)

        for event in sorted(bucket["presents"], key=_seq_key):
            frame_id = _read_frame_identity(event.record, event.locator, missing)
            queue_id = _read_id(event.record, "queue_id", event.locator, missing)
            status = self._present_status(event, missing)
            hresult = _read_int(event.record, "original_hresult", event.locator, missing)
            _optional_id(event.record, "present_id", missing, event.locator)
            presents.append(
                {
                    "event": event,
                    "frame_id": frame_id,
                    "queue_id": queue_id,
                    "status": status,
                    "hresult": hresult,
                }
            )
            _stage(stages, "present", event)

        frame_id = next((item["frame_id"] for item in submissions if item["frame_id"]), None)
        frame_id = frame_id or next((item["frame_id"] for item in draws if item["frame_id"]), None)
        frame_id = frame_id or next((item["frame_id"] for item in presents if item["frame_id"]), None)
        queue_id = next((item["queue_id"] for item in submissions if item["queue_id"]), None)
        queue_id = queue_id or next((item["queue_id"] for item in draws if item["queue_id"]), None)
        queue_id = queue_id or next((item["queue_id"] for item in presents if item["queue_id"]), None)
        label = f"{session}/frame={frame_id or '?'}/submission={submission_id}"

        if not submissions:
            missing.append(f"{label}: command_list_submitted")
        elif len(submissions) > 1:
            problem("duplicate_submission", "more than one command_list_submitted for this submission", label)
        if not draws:
            missing.append(f"{label}: draw")
        if not presents:
            missing.append(f"{label}: present")

        for item in submissions + draws + presents:
            event = item["event"]
            if frame_id is not None and item["frame_id"] is not None and item["frame_id"] != frame_id:
                problem(
                    "frame_mismatch",
                    f"frame_id {item['frame_id']} does not match {frame_id}",
                    event.locator,
                )
            if queue_id is not None and item["queue_id"] is not None and item["queue_id"] != queue_id:
                problem(
                    "queue_mismatch",
                    f"queue_id {item['queue_id']} does not match {queue_id}",
                    event.locator,
                )

        submission_command_list = submissions[0]["command_list_id"] if submissions else None
        for item in draws:
            event = item["event"]
            if (
                submission_command_list is not None
                and item["command_list_id"] is not None
                and item["command_list_id"] != submission_command_list
            ):
                problem(
                    "command_list_mismatch",
                    f"command_list_id {item['command_list_id']} does not match "
                    f"submission command_list_id {submission_command_list}",
                    event.locator,
                )

        submission_seq = submissions[0]["event"].seq if submissions else None
        for item in draws:
            seq = item["event"].seq
            if submission_seq is not None and seq is not None and seq >= submission_seq:
                problem("draw_not_before_submission", "draw seq is not before submission seq", item["event"].locator)

        draw_seqs = [item["event"].seq for item in draws if item["event"].seq is not None]
        latest_draw = max(draw_seqs) if draw_seqs else None
        for item in presents:
            seq = item["event"].seq
            if submission_seq is not None and seq is not None and seq <= submission_seq:
                problem(
                    "present_not_after_submission",
                    "present seq is not after submission seq",
                    item["event"].locator,
                )
            if latest_draw is not None and seq is not None and seq <= latest_draw:
                problem("present_not_after_draw", "present seq is not after draw seq", item["event"].locator)

        near = by_frame.get((session, frame_id)) if frame_id is not None else None
        if near is not None:
            other_submissions = sorted(near["submission_ids"] - {submission_id})
            if other_submissions and (not submissions or not draws or not presents):
                missing_here = []
                if not submissions:
                    missing_here.append("command_list_submitted")
                if not draws:
                    missing_here.append("draw")
                if not presents:
                    missing_here.append("present")
                problem(
                    "submission_mismatch",
                    f"frame {frame_id} records submissions {other_submissions}, but this chain uses "
                    f"{submission_id} and is missing {', '.join(missing_here)}",
                    label,
                )

        present_status = None
        original_hresult = None
        outcome: str | None = None
        if presents:
            authoritative = presents[-1]
            present_status = authoritative["status"]
            original_hresult = authoritative["hresult"]
            event = authoritative["event"]
            if present_status is None or original_hresult is None:
                outcome = None
            elif present_status == "success":
                if original_hresult == DXGI_STATUS_OCCLUDED:
                    outcome = "occluded"
                    problem(
                        "present_occluded",
                        "present returned DXGI_STATUS_OCCLUDED; the frame did not reach scanout",
                        event.locator,
                    )
                elif original_hresult < 0:
                    outcome = "failed"
                    problem(
                        "present_failed",
                        f"present failed with original_hresult={original_hresult}",
                        event.locator,
                    )
                else:
                    outcome = "complete"
            elif present_status == "failed":
                outcome = "failed"
                problem(
                    "present_failed",
                    f"present_status=failed with original_hresult={original_hresult}",
                    event.locator,
                )
                if original_hresult >= 0:
                    problem(
                        "present_status_mismatch",
                        "present_status=failed but original_hresult is non-negative",
                        event.locator,
                    )
            else:
                outcome = "occluded"
                problem("present_occluded", "present_status=occluded", event.locator)
                if original_hresult >= 0 and original_hresult != DXGI_STATUS_OCCLUDED:
                    problem(
                        "present_status_mismatch",
                        f"present_status=occluded but original_hresult={original_hresult}",
                        event.locator,
                    )

        self.missing.extend(missing)
        if outcome in {"failed", "occluded"}:
            status = outcome
        elif missing or problems:
            status = "incomplete"
        else:
            status = "complete"

        return {
            "key": label,
            "session_id": session,
            "frame_id": frame_id,
            "queue_id": queue_id,
            "submission_id": submission_id,
            "status": status,
            "present_status": present_status,
            "original_hresult": original_hresult,
            "stages": {name: stages[name] for name in stages},
            "missing_evidence": _dedupe(missing),
            "problems": problems,
        }


    def run(self) -> dict[str, Any]:
        self._validate_header()
        self._collect_events()
        buffers, buffer_missing = self._validate_buffers()
        frames, frame_missing = self._validate_frames()
        self.missing.extend(buffer_missing)
        self.missing.extend(frame_missing)

        provenance_missing = _dedupe(self.provenance_missing)
        buffer_problems = [problem for item in buffers for problem in item.get("problems", [])]
        frame_problems = [problem for item in frames for problem in item.get("problems", [])]
        buffer_missing_all = _dedupe(buffer_missing + [m for item in buffers for m in item.get("missing_evidence", [])])
        frame_missing_all = _dedupe(frame_missing + [m for item in frames for m in item.get("missing_evidence", [])])
        missing = _dedupe(provenance_missing + self.missing)
        problems = buffer_problems + frame_problems

        buffer_status = (
            "complete"
            if buffers and not buffer_missing_all and all(item["status"] == "complete" for item in buffers)
            else "incomplete"
        )
        frame_status = (
            "complete"
            if frames and not frame_missing_all and all(item["status"] == "complete" for item in frames)
            else "incomplete"
        )
        if self.errors:
            verdict = "invalid"
        elif buffer_status == "complete" and frame_status == "complete" and not provenance_missing and not problems:
            verdict = "complete"
        else:
            verdict = "incomplete"

        sessions = sorted(
            {
                event.record["session_id"]
                for event in self.events
                if isinstance(event.record.get("session_id"), str) and event.record["session_id"]
            }
        )
        if verdict == "invalid":
            summary = f"invalid: {len(self.errors)} error(s)"
        else:
            summary = f"{verdict}: buffer lifecycle {buffer_status}; frame lifecycle {frame_status}"

        return {
            "schema": RESULT_SCHEMA,
            "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
            "trace": {
                "path": str(self.path),
                "sha256": hashlib.sha256(self.raw).hexdigest(),
                "bytes": len(self.raw),
                "line_count": len(self.raw.splitlines()),
                "record_count": len(self.records),
                "schema": self.header.get("schema") if self.header else None,
                "header": self.header,
                "origin": self.origin,
                "sessions": sessions,
            },
            "verdict": verdict,
            "summary": summary,
            "provenance": {
                "status": "complete" if not provenance_missing else "incomplete",
                "origin": self.origin,
                "missing_evidence": provenance_missing,
            },
            "buffer_lifecycle": {
                "status": buffer_status,
                "resource_count": len(buffers),
                "complete_count": sum(1 for item in buffers if item["status"] == "complete"),
                "resources": buffers,
                "missing_evidence": buffer_missing_all,
                "problems": buffer_problems,
            },
            "frame_lifecycle": {
                "status": frame_status,
                "frame_count": len(frames),
                "complete_count": sum(1 for item in frames if item["status"] == "complete"),
                "failed_count": sum(1 for item in frames if item["status"] == "failed"),
                "occluded_count": sum(1 for item in frames if item["status"] == "occluded"),
                "incomplete_count": sum(1 for item in frames if item["status"] == "incomplete"),
                "frames": frames,
                "missing_evidence": frame_missing_all,
                "problems": frame_problems,
            },
            "errors": self.errors,
            "missing_evidence": missing,
            "problems": problems,
        }


def _load_records(raw: bytes) -> tuple[list[tuple[int, dict[str, Any]]], list[dict[str, Any]]]:
    records: list[tuple[int, dict[str, Any]]] = []
    errors: list[dict[str, Any]] = []
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        errors.append(
            {
                "code": "invalid_utf8",
                "message": f"trace is not UTF-8: {exc}",
                "evidence": "trace file",
            }
        )
        return records, errors

    for line, text_line in enumerate(text.splitlines(), 1):
        if not text_line.strip():
            continue
        try:
            record = json.loads(text_line)
        except json.JSONDecodeError as exc:
            errors.append(
                {
                    "code": "malformed_json",
                    "message": str(exc),
                    "evidence": f"line {line}",
                    "line": line,
                }
            )
            continue
        if not isinstance(record, dict):
            errors.append(
                {
                    "code": "record_not_object",
                    "message": "each JSON Lines record must be an object",
                    "evidence": f"line {line}",
                    "line": line,
                }
            )
            continue
        records.append((line, record))
    return records, errors


def _empty_path(status: str = "incomplete", kind: str = "buffer") -> dict[str, Any]:
    if kind == "buffer":
        return {
            "status": status,
            "resource_count": 0,
            "complete_count": 0,
            "resources": [],
            "missing_evidence": ["buffer lifecycle: no buffer events"],
            "problems": [],
        }
    return {
        "status": status,
        "frame_count": 0,
        "complete_count": 0,
        "failed_count": 0,
        "occluded_count": 0,
        "incomplete_count": 0,
        "frames": [],
        "missing_evidence": ["frame lifecycle: no frame events"],
        "problems": [],
    }


def _unreadable_result(path: Path, message: str) -> dict[str, Any]:
    return {
        "schema": RESULT_SCHEMA,
        "tool": {"name": TOOL_NAME, "version": TOOL_VERSION},
        "trace": {
            "path": str(path),
            "sha256": None,
            "bytes": None,
            "line_count": 0,
            "record_count": 0,
            "schema": None,
            "header": None,
            "origin": {},
            "sessions": [],
        },
        "verdict": "invalid",
        "summary": f"invalid: {message}",
        "provenance": {"status": "incomplete", "origin": {}, "missing_evidence": ["trace file"]},
        "buffer_lifecycle": _empty_path("incomplete", "buffer"),
        "frame_lifecycle": _empty_path("incomplete", "frame"),
        "errors": [{"code": "read_error", "message": message, "evidence": str(path)}],
        "missing_evidence": ["trace file"],
        "problems": [],
    }


def validate_trace(path: str | Path) -> dict[str, Any]:
    """Validate one JSON Lines trace and return a machine-readable result."""
    trace_path = Path(path)
    try:
        raw = trace_path.read_bytes()
    except OSError as exc:
        return _unreadable_result(trace_path, str(exc))
    records, errors = _load_records(raw)
    return Validator(trace_path, raw, records, errors).run()


def render_text(result: dict[str, Any]) -> str:
    trace = result["trace"]
    origin = trace.get("origin") or {}
    lines = [
        "Project 6 renderer trace validation",
        f"trace: {trace.get('path')}",
    ]
    if trace.get("sha256"):
        lines.append(f"sha256: {trace['sha256']}")
    origin_name = origin.get("kind") or "unknown"
    origin_id = origin.get("id") or "missing id"
    lines.append(f"origin: {origin_name} ({origin_id})")
    if origin.get("capture_run_id"):
        lines.append(f"capture_run_id: {origin['capture_run_id']}")
    lines.append(f"verdict: {result['verdict'].upper()}")

    if result["errors"]:
        lines.append("errors:")
        for error in result["errors"][:8]:
            lines.append(f"  - {error['evidence']}: {error['code']}: {error['message']}")
        if len(result["errors"]) > 8:
            lines.append(f"  ... {len(result['errors']) - 8} more in the JSON result")
        return "\n".join(lines)

    for key, title, noun in (
        ("buffer_lifecycle", "buffer lifecycle", "resource"),
        ("frame_lifecycle", "frame lifecycle", "frame"),
    ):
        path = result[key]
        count_key = "resource_count" if key == "buffer_lifecycle" else "frame_count"
        count = path[count_key]
        lines.append(f"{title}: {path['status'].upper()} ({count} {noun}{'s' if count != 1 else ''})")
        for problem in path["problems"][:3]:
            lines.append(f"  - {problem['evidence']}: {problem['message']}")
        if len(path["problems"]) > 3:
            lines.append(f"  ... {len(path['problems']) - 3} more problem(s) in the JSON result")

    missing = result["missing_evidence"]
    if missing:
        lines.append("missing evidence:")
        for item in missing[:10]:
            lines.append(f"  - {item}")
        if len(missing) > 10:
            lines.append(f"  ... {len(missing) - 10} more in the JSON result")

    if result["verdict"] == "complete":
        lines.append("Both paths are complete and the origin is recorded.")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Validate a Project 6 renderer JSON Lines trace offline.",
        epilog=(
            "Exit codes: 0 complete, 1 incomplete, 2 invalid. "
            "The validator never opens a title image, GPU, or runtime session."
        ),
    )
    parser.add_argument("trace", help="versioned JSON Lines trace to validate")
    parser.add_argument(
        "--format",
        choices=("text", "json"),
        default="text",
        help="stdout format (default: text)",
    )
    parser.add_argument(
        "--json-out",
        metavar="PATH",
        help="also write the machine-readable result to PATH",
    )
    args = parser.parse_args(argv)

    result = validate_trace(args.trace)
    if args.json_out:
        try:
            Path(args.json_out).write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        except OSError as exc:
            print(f"renderer_trace_validate: cannot write {args.json_out}: {exc}", file=sys.stderr)
            return EXIT_CODES["invalid"]

    if args.format == "json":
        print(json.dumps(result, indent=2))
    else:
        print(render_text(result))
    return EXIT_CODES[result["verdict"]]


if __name__ == "__main__":
    raise SystemExit(main())



