#!/usr/bin/env python3
"""Durable MQTT history and application receipts for standalone MeterLink."""
from __future__ import annotations

import argparse
import base64
from datetime import datetime, timezone
import hashlib
import json
import logging
import faulthandler
import queue
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import sqlite3
import threading
import time

from offline import UNTIMED, OFFLINE_SCHEMA, decode_special, ingest_special, preflight, receipt

LOG = logging.getLogger("meterlink.collector")
SENSOR_SCHEMA = "meterlink.batch.v1"
METER_SCHEMA = "meterlink.meter_batch.v1"
METER_FIELDS = ["seq", "dt_us", "mask", "period_ms", "gap_ms", "energy_raw",
                "voltage_raw", "energy_age_us", "voltage_age_us", "cycle_us"]
SCHEMA = """
CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS messages(
 id INTEGER PRIMARY KEY, received_us INTEGER NOT NULL, topic TEXT NOT NULL,
 sha256 TEXT NOT NULL, qos INTEGER NOT NULL, retained INTEGER NOT NULL,
 device_id TEXT, boot_id TEXT, batch_id TEXT, valid INTEGER NOT NULL,
 error TEXT, raw_path TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS messages_received ON messages(received_us);
CREATE TABLE IF NOT EXISTS samples(
 device_id TEXT NOT NULL, boot_id TEXT NOT NULL, seq INTEGER NOT NULL,
 sampled_us INTEGER NOT NULL, received_us INTEGER NOT NULL,
 register0 INTEGER NOT NULL, register1 INTEGER NOT NULL,
 clock_error_us INTEGER NOT NULL, clock_source TEXT, message_id INTEGER NOT NULL,
 PRIMARY KEY(device_id,boot_id,seq));
CREATE INDEX IF NOT EXISTS samples_received ON samples(received_us);
CREATE TABLE IF NOT EXISTS meter_samples(
 device_id TEXT NOT NULL, boot_id TEXT NOT NULL, seq INTEGER NOT NULL,
 sampled_us INTEGER NOT NULL, received_us INTEGER NOT NULL,
 mask INTEGER NOT NULL, period_ms INTEGER NOT NULL, gap_ms INTEGER NOT NULL,
 energy_raw INTEGER, voltage_raw INTEGER, energy_age_us INTEGER, voltage_age_us INTEGER,
 energy_sampled_us INTEGER, voltage_sampled_us INTEGER, cycle_us INTEGER NOT NULL,
 meter_address TEXT NOT NULL, protocol TEXT NOT NULL, source TEXT NOT NULL,
 clock_error_us INTEGER NOT NULL, clock_source TEXT, message_id INTEGER NOT NULL,
 PRIMARY KEY(device_id,boot_id,seq));
CREATE INDEX IF NOT EXISTS meter_samples_received ON meter_samples(received_us);
CREATE TABLE IF NOT EXISTS seen_ranges(
 device_id TEXT NOT NULL, boot_id TEXT NOT NULL, first_seq INTEGER NOT NULL,
 last_seq INTEGER NOT NULL, PRIMARY KEY(device_id,boot_id,first_seq));
CREATE TABLE IF NOT EXISTS devices(
 device_id TEXT PRIMARY KEY, current_boot TEXT NOT NULL, first_seen_us INTEGER NOT NULL,
 last_received_us INTEGER, last_sample_us INTEGER, last_fresh_received_us INTEGER,
 gap_active INTEGER NOT NULL DEFAULT 0, gap_started_us INTEGER,
 sampling_stale INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS boots(
 device_id TEXT NOT NULL, boot_id TEXT NOT NULL, first_seen_us INTEGER NOT NULL,
 last_received_us INTEGER NOT NULL, first_seq INTEGER NOT NULL, max_seq INTEGER NOT NULL,
 unique_samples INTEGER NOT NULL DEFAULT 0, late_logged INTEGER NOT NULL DEFAULT 0,
 live_seen INTEGER NOT NULL DEFAULT 0,
 data_schema TEXT NOT NULL DEFAULT 'meterlink.batch.v1',
 PRIMARY KEY(device_id,boot_id));
CREATE TABLE IF NOT EXISTS gaps(
 id INTEGER PRIMARY KEY, device_id TEXT NOT NULL, boot_id TEXT NOT NULL,
 first_seq INTEGER NOT NULL, last_seq INTEGER NOT NULL, observed_us INTEGER NOT NULL,
 filled INTEGER NOT NULL DEFAULT 0, resolved_us INTEGER);
CREATE INDEX IF NOT EXISTS gaps_open ON gaps(device_id,boot_id,resolved_us);
CREATE TABLE IF NOT EXISTS gap_fills(
 gap_id INTEGER NOT NULL, seq INTEGER NOT NULL, PRIMARY KEY(gap_id,seq));
CREATE TABLE IF NOT EXISTS events(
 id INTEGER PRIMARY KEY, at_us INTEGER NOT NULL, kind TEXT NOT NULL,
 device_id TEXT, boot_id TEXT, details TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS events_time ON events(at_us);
CREATE TABLE IF NOT EXISTS daily(
 day TEXT NOT NULL, device_id TEXT NOT NULL, boot_id TEXT NOT NULL,
 samples INTEGER NOT NULL, first_seq INTEGER NOT NULL, last_seq INTEGER NOT NULL,
 first_received_us INTEGER NOT NULL, last_received_us INTEGER NOT NULL,
 PRIMARY KEY(day,device_id,boot_id));
"""


def utc_us() -> int:
    return time.time_ns() // 1000


def iso(value):
    if value is None:
        return None
    return datetime.fromtimestamp(value // 1_000_000, timezone.utc).replace(
        microsecond=value % 1_000_000).isoformat()


def decode_packet(payload: bytes, topic: str):
    if len(payload) > 65536:
        raise ValueError("message exceeds 64 KiB")
    p = json.loads(payload)
    if not isinstance(p, dict):
        raise ValueError("unsupported batch schema")
    meter = p.get("schema") == METER_SCHEMA
    if meter:
        if (p.get("fields") != METER_FIELDS or p.get("sample_time") != "cycle_complete"
                or p.get("meter_address") != "001303000002" or p.get("protocol") != "DL/T645-2007"
                or p.get("source") != "direct_ir" or p.get("clock") != "4g_ntp"):
            raise ValueError("unsupported meter batch contract")
        if type(p.get("mono0_us")) is not int or not 0 <= p["mono0_us"] < 2**63:
            raise ValueError("invalid monotonic base")
    elif (p.get("schema") != SENSOR_SCHEMA or p.get("fields") != ["seq", "dt_us", "r0", "r1"]
          or p.get("sample_time") != "rx_complete"):
        raise ValueError("unsupported batch schema")
    device, boot = p.get("device_id"), p.get("boot_id")
    if not isinstance(device, str) or not re.fullmatch(r"ml-[0-9a-f]{12}", device):
        raise ValueError("invalid device_id")
    if not isinstance(boot, str) or not re.fullmatch(r"(?:[0-9a-f]{8}|[0-9a-f]{32})", boot):
        raise ValueError("invalid boot_id")
    for field, maximum in (("batch_id", 128), ("clock", 64)):
        value = p.get(field, "")
        if not isinstance(value, str) or len(value) > maximum or any(not 32 <= ord(c) <= 126 for c in value):
            raise ValueError("invalid " + field)
    if topic.startswith("meterlink/standalone/") and topic != f"meterlink/standalone/{device}/telemetry":
        raise ValueError("topic/device mismatch")
    base, error, rows = p.get("t0_us"), p.get("clock_error_us"), p.get("samples")
    if type(base) is not int or not 0 <= base <= 253402300799999999:
        raise ValueError("invalid UTC base")
    if type(error) is not int or not 0 <= error < 2**63:
        raise ValueError("invalid clock_error_us")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("invalid sample count")
    result, last_seq, last_delta = [], 0, -1
    for row in rows:
        if not isinstance(row, list) or len(row) != (10 if meter else 4):
            raise ValueError("invalid sample row")
        seq, delta = row[:2]
        if type(seq) is not int or type(delta) is not int:
            raise ValueError("invalid sequence/time type")
        if not last_seq < seq < 2**63 or not last_delta < delta < 2**63:
            raise ValueError("sequence/time not strictly increasing")
        if base + delta > 253402300799999999:
            raise ValueError("invalid sample time")
        if meter:
            mask, period, gap, energy, voltage, energy_age, voltage_age, cycle = row[2:]
            if (any(type(x) is not int for x in (mask, period, gap, cycle)) or mask not in (1, 2, 3)
                    or not 0 <= period <= 60000 or not 0 <= gap <= 2000 or not 0 <= cycle <= 60_000_000
                    or p["mono0_us"] + delta >= 2**63 or p["mono0_us"] + delta < cycle):
                raise ValueError("invalid meter mask/period/gap/cycle")
            for bit, raw, age, maximum in ((1, energy, energy_age, 99_999_999), (2, voltage, voltage_age, 9999)):
                if mask & bit:
                    if type(raw) is not int or not 0 <= raw <= maximum or type(age) is not int or not 0 <= age <= cycle:
                        raise ValueError("invalid selected meter item")
                elif raw is not None or age is not None:
                    raise ValueError("unselected meter raw/age must be null")
            r0, r1 = energy, voltage
        else:
            r0, r1 = row[2:]
            if any(type(x) is not int or not 0 <= x <= 65535 for x in (r0, r1)):
                raise ValueError("invalid registers")
        result.append((seq, base + delta, r0, r1))
        last_seq, last_delta = seq, delta
    from offline import app_contract
    app_contract(p)
    return p, result


class Store:
    def __init__(self, directory: Path, clock=utc_us):
        self.directory = Path(directory)
        self.directory.mkdir(parents=True, exist_ok=True)
        self.clock = clock
        self.lock = threading.RLock()
        self.db = sqlite3.connect(self.directory / "history.sqlite3", timeout=30, check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        self.db.execute("PRAGMA auto_vacuum=INCREMENTAL")
        self.db.execute("PRAGMA journal_mode=WAL")
        self.db.execute("PRAGMA synchronous=FULL")
        self.db.executescript(SCHEMA + OFFLINE_SCHEMA)
        # Additive migration of the deployed temperature/humidity database.
        if "data_schema" not in {r[1] for r in self.db.execute("PRAGMA table_info(boots)")}:
            self.db.execute("ALTER TABLE boots ADD COLUMN data_schema TEXT NOT NULL DEFAULT 'meterlink.batch.v1'")
        self.meta("collector_schema_version", 3)
        self.db.commit()
        self.connected = False
        self.subscribed_at = None
        self.raw_file = None
        self.raw_relative = None

    def event(self, kind, device=None, boot=None, at=None, **details):
        self.db.execute("INSERT INTO events(at_us,kind,device_id,boot_id,details) VALUES(?,?,?,?,?)",
                        (self.clock() if at is None else at, kind, device, boot,
                         json.dumps(details, ensure_ascii=False, separators=(",", ":"))))

    def meta(self, key, value):
        self.db.execute("INSERT INTO meta VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value",
                        (key, json.dumps(value, ensure_ascii=False)))

    def connection(self, kind, **details):
        with self.lock, self.db:
            if kind == "collector_started":
                previous = {r[0]: json.loads(r[1]) for r in self.db.execute("SELECT key,value FROM meta WHERE key IN ('heartbeat_us','connection')")}
                details.update(previous_heartbeat_us=previous.get("heartbeat_us"), previous_connection=previous.get("connection"))
                if previous.get("connection", {}).get("connected") and previous.get("heartbeat_us"):
                    self.event("observer_blind_interval", last_heartbeat_us=previous["heartbeat_us"], recovered_us=self.clock(),
                               note="unclean observer interruption; not evidence of device power loss")
            if kind == "collector_subscribed":
                self.connected = True
                self.subscribed_at = self.clock()
            elif kind in ("collector_started", "collector_disconnected", "collector_connect_failed", "collector_stopped"):
                self.connected = False
                self.subscribed_at = None
            self.event(kind, **details)
            self.meta("connection", dict(connected=self.connected, subscribed_at=self.subscribed_at,
                                          event=kind, at_us=self.clock(), **details))

    def _raw(self, topic, payload, qos, retained, mid, received):
        when = datetime.fromtimestamp(received / 1_000_000, timezone.utc)
        relative = Path("raw") / when.strftime("%Y-%m-%d") / (when.strftime("%H") + ".jsonl")
        if relative != self.raw_relative:
            if self.raw_file:
                self.raw_file.close()
            path = self.directory / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            self.raw_file = path.open("ab", buffering=0)
            self.raw_relative = relative
            for parent in (path.parent,path.parent.parent,self.directory):
                descriptor = os.open(parent,os.O_RDONLY|os.O_DIRECTORY)
                try:
                    os.fsync(descriptor)
                finally:
                    os.close(descriptor)
            if path.stat().st_size:
                with path.open("rb") as previous:
                    previous.seek(-1, os.SEEK_END)
                    incomplete = previous.read(1) != b"\n"
                if incomplete:
                    self.raw_file.write(b"\n")
                    os.fsync(self.raw_file.fileno())
                    with self.db:
                        self.event("raw_incomplete_tail_preserved", raw_path=str(relative),
                                   note="partial crash/disk-error record kept; following messages start on a new line")
        archived = payload[:65536]
        data = dict(received_us=received, received_utc=iso(received), topic=topic, qos=qos,
                    retained=bool(retained), mid=mid,
                    original_payload_bytes=len(payload), payload_truncated=len(payload) > len(archived),
                    payload_sha256=hashlib.sha256(payload).hexdigest(),
                    payload_base64=base64.b64encode(archived).decode("ascii"),
                    payload_text=archived.decode("utf-8", errors="replace"))
        encoded = (json.dumps(data, ensure_ascii=False) + "\n").encode("utf-8")
        position = 0
        while position < len(encoded):
            written = self.raw_file.write(encoded[position:])
            if not written:
                raise OSError("raw archive write made no progress")
            position += written
        os.fsync(self.raw_file.fileno())
        return str(relative)

    def ingest(self, topic, payload, qos=1, retained=False, mid=0, received=None):
        received = self.clock() if received is None else received
        with self.lock:
            raw = self._raw(topic, payload, qos, retained, mid, received)
            try:
                special = decode_special(payload, topic, decode_packet)
                if special is not None:
                    return ingest_special(self,special,payload,topic,qos,retained,raw,received)
                packet, rows = decode_packet(payload, topic)
                preflight(self.db,packet)
            except (ValueError, TypeError, KeyError, UnicodeError, RecursionError) as error:
                with self.db:
                    self.db.execute("INSERT INTO messages(received_us,topic,sha256,qos,retained,valid,error,raw_path) VALUES(?,?,?,?,?,0,?,?)",
                                    (received, topic, hashlib.sha256(payload).hexdigest(), qos, int(retained), str(error), raw))
                    self.event("invalid_message", at=received, reason=str(error), topic=topic)
                return dict(valid=False, error=str(error), added=0)
            device, boot = packet["device_id"], packet["boot_id"]
            meter = packet["schema"] == METER_SCHEMA
            meter_rows = {r[0]: r for r in packet["samples"]} if meter else {}
            current_time = received - 60_000_000 <= rows[-1][1] <= received + 5_000_000
            with self.db:
                cur = self.db.execute("INSERT INTO messages(received_us,topic,sha256,qos,retained,device_id,boot_id,batch_id,valid,raw_path) VALUES(?,?,?,?,?,?,?,?,1,?)",
                                      (received, topic, hashlib.sha256(payload).hexdigest(), qos, int(retained), device, boot,
                                       str(packet.get("batch_id", "")), raw))
                message_id = cur.lastrowid
                known = self.db.execute("SELECT * FROM boots WHERE device_id=? AND boot_id=?", (device, boot)).fetchone()
                if known is not None and known["data_schema"] != packet["schema"]:
                    error = "same device/boot cannot mix sensor and meter schemas"
                    self.db.execute("UPDATE messages SET valid=0,error=? WHERE id=?", (error, message_id))
                    self.event("sample_schema_conflict", device, boot, received, message_id=message_id,
                               stored_schema=known["data_schema"], received_schema=packet["schema"])
                    return dict(valid=False, error=error, added=0)
                dev = self.db.execute("SELECT * FROM devices WHERE device_id=?", (device,)).fetchone()
                if known is None:
                    self.db.execute("INSERT INTO boots(device_id,boot_id,first_seen_us,last_received_us,first_seq,max_seq,unique_samples,late_logged,live_seen,data_schema) VALUES(?,?,?,?,?,?,0,0,?,?)",
                                    (device, boot, received, received, rows[0][0], rows[0][0] - 1, int(not retained and current_time), packet["schema"]))
                    self.event("retained_boot_observed" if retained else "device_boot_seen", device, boot, received, previous_boot=dev["current_boot"] if dev else None,
                               first_seq=rows[0][0], cause="new boot identifier observed; reset cause unknown")
                    if dev is None:
                        self.db.execute("INSERT INTO devices(device_id,current_boot,first_seen_us) VALUES(?,?,?)", (device, boot, received))
                    elif not retained and current_time:
                        self.db.execute("UPDATE devices SET current_boot=?,last_sample_us=NULL,last_fresh_received_us=NULL,sampling_stale=0 WHERE device_id=?", (boot, device))
                    maximum = rows[0][0] - 1
                else:
                    maximum = known["max_seq"]
                    if not retained and not known["live_seen"] and current_time:
                        self.db.execute("UPDATE boots SET live_seen=1 WHERE device_id=? AND boot_id=?", (device, boot))
                        if dev:
                            self.db.execute("UPDATE devices SET current_boot=?,last_sample_us=NULL,last_fresh_received_us=NULL,sampling_stale=0 WHERE device_id=?", (boot, device))
                            self.event("device_boot_current", device, boot, received, previous_boot=dev["current_boot"], note="first advancing current-time observation for boot")
                            dev = self.db.execute("SELECT * FROM devices WHERE device_id=?", (device,)).fetchone()
                    if dev and dev["current_boot"] != boot and known["live_seen"] and not known["late_logged"]:
                        self.event("late_previous_boot_data", device, boot, received,
                                   current_boot=dev["current_boot"], note="accepted without replacing current boot")
                        self.db.execute("UPDATE boots SET late_logged=1 WHERE device_id=? AND boot_id=?", (device, boot))
                added = 0
                conflicted = False
                advanced = rows[-1][0] > maximum
                for seq, sampled, r0, r1 in rows:
                    if seq > maximum + 1:
                        self.db.execute("INSERT INTO gaps(device_id,boot_id,first_seq,last_seq,observed_us) VALUES(?,?,?,?,?)",
                                        (device, boot, maximum + 1, seq - 1, received))
                        self.event("sequence_gap_observed", device, boot, received, first_seq=maximum + 1,
                                   last_seq=seq - 1, note="unobserved sequence; may be delayed or a sampling failure")
                    maximum = max(maximum, seq)
                    if meter:
                        _, _, mask, period, gap, energy, voltage, energy_age, voltage_age, cycle = meter_rows[seq]
                        energy_time = sampled - energy_age if energy_age is not None else None
                        voltage_time = sampled - voltage_age if voltage_age is not None else None
                        comparison = (sampled, mask, period, gap, energy, voltage, energy_age, voltage_age,
                                      energy_time, voltage_time, cycle, packet["meter_address"], packet["protocol"], packet["source"])
                        existing = self.db.execute("SELECT sampled_us,mask,period_ms,gap_ms,energy_raw,voltage_raw,energy_age_us,voltage_age_us,energy_sampled_us,voltage_sampled_us,cycle_us,meter_address,protocol,source FROM meter_samples WHERE device_id=? AND boot_id=? AND seq=?",
                                                   (device, boot, seq)).fetchone()
                    else:
                        comparison = (sampled, r0, r1)
                        existing = self.db.execute("SELECT sampled_us,register0,register1 FROM samples WHERE device_id=? AND boot_id=? AND seq=?",
                                                   (device, boot, seq)).fetchone()
                    seen = existing or self.db.execute("SELECT 1 FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq<=? AND last_seq>=?",
                                                       (device, boot, seq, seq)).fetchone()
                    adjacent = self.db.execute("SELECT first_seq,last_seq FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq<=? AND last_seq>=?",
                                               (device, boot, min(2**63-1, seq+1), max(0, seq-1))).fetchall()
                    if not any(a[0] <= seq <= a[1] for a in adjacent):
                        low = min([seq] + [a[0] for a in adjacent])
                        high = max([seq] + [a[1] for a in adjacent])
                        for a in adjacent:
                            self.db.execute("DELETE FROM seen_ranges WHERE device_id=? AND boot_id=? AND first_seq=?", (device, boot, a[0]))
                        self.db.execute("INSERT INTO seen_ranges VALUES(?,?,?,?)", (device, boot, low, high))
                    if existing:
                        if tuple(existing) != comparison:
                            conflicted = True
                            self.event("sample_conflict", device, boot, received, seq=seq, message_id=message_id,
                                       note="first stored value preserved; conflicting raw message retained")
                        continue
                    if meter:
                        self.db.execute("INSERT INTO meter_samples VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                                        (device, boot, seq, sampled, received, *comparison[1:],
                                         packet["clock_error_us"], packet["clock"], message_id))
                    else:
                        self.db.execute("INSERT INTO samples VALUES(?,?,?,?,?,?,?,?,?,?)",
                                        (device, boot, seq, sampled, received, r0, r1,
                                         packet["clock_error_us"], str(packet.get("clock", "unknown")), message_id))
                    if not seen:
                        day = datetime.fromtimestamp(received / 1_000_000, timezone.utc).strftime("%Y-%m-%d")
                        self.db.execute("INSERT INTO daily VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(day,device_id,boot_id) DO UPDATE SET samples=samples+1,first_seq=MIN(first_seq,excluded.first_seq),last_seq=MAX(last_seq,excluded.last_seq),last_received_us=excluded.last_received_us",
                                        (day, device, boot, 1, seq, seq, received, received))
                        added += 1
                self.db.execute("UPDATE boots SET last_received_us=?,max_seq=?,unique_samples=unique_samples+? WHERE device_id=? AND boot_id=?",
                                (received, maximum, added, device, boot))
                for gap in self.db.execute("SELECT * FROM gaps WHERE device_id=? AND boot_id=? AND resolved_us IS NULL", (device, boot)).fetchall():
                    for seq, *_ in rows:
                        if gap["first_seq"] <= seq <= gap["last_seq"]:
                            self.db.execute("INSERT OR IGNORE INTO gap_fills VALUES(?,?)", (gap["id"], seq))
                    filled = self.db.execute("SELECT COUNT(*) FROM gap_fills WHERE gap_id=?", (gap["id"],)).fetchone()[0]
                    resolved = received if filled == gap["last_seq"] - gap["first_seq"] + 1 else None
                    self.db.execute("UPDATE gaps SET filled=?,resolved_us=? WHERE id=?", (filled, resolved, gap["id"]))
                    if resolved:
                        self.event("sequence_gap_filled", device, boot, received, first_seq=gap["first_seq"], last_seq=gap["last_seq"])
                        self.db.execute("DELETE FROM gap_fills WHERE gap_id=?", (gap["id"],))
                if not retained:
                    dev = self.db.execute("SELECT * FROM devices WHERE device_id=?", (device,)).fetchone()
                    if dev["gap_active"]:
                        self.event("device_receive_resumed", device, boot, received,
                                   gap_started_us=dev["gap_started_us"], previous_received_us=dev["last_received_us"],
                                   note="data reception resumed; cause of gap remains unknown")
                    latest_sample = rows[-1][1]
                    current_advanced = dev["current_boot"] == boot and advanced
                    fresh_sample = latest_sample
                    if meter:
                        last = meter_rows[rows[-1][0]]
                        fresh_sample = latest_sample - max(age for age in last[7:9] if age is not None)
                    fresh = current_advanced and received - 60_000_000 <= fresh_sample <= received + 5_000_000
                    if fresh and dev["sampling_stale"]:
                        self.event("device_sampling_current", device, boot, received, sampled_us=latest_sample)
                    self.db.execute("UPDATE devices SET last_received_us=?,last_sample_us=CASE WHEN ? THEN ? ELSE last_sample_us END,last_fresh_received_us=CASE WHEN ? THEN ? ELSE last_fresh_received_us END,gap_active=0,gap_started_us=NULL,sampling_stale=CASE WHEN ? THEN 0 ELSE sampling_stale END WHERE device_id=?",
                                    (received, current_advanced, latest_sample, fresh, received, fresh, device))
                self.meta("last_message_us", received)
                app_ack = receipt(self.db,packet,payload,conflicted)
            return dict(valid=True, added=added, device_id=device, boot_id=boot,
                        schema=packet["schema"], message_id=message_id, app_ack=app_ack)

    def heartbeat(self, gap_seconds=30):
        now = self.clock()
        with self.lock, self.db:
            self.meta("heartbeat_us", now)
            if not self.connected or self.subscribed_at is None:
                return
            for dev in self.db.execute("SELECT * FROM devices WHERE gap_active=0 AND last_received_us IS NOT NULL").fetchall():
                reference = max(dev["last_received_us"], self.subscribed_at)
                if now - reference >= gap_seconds * 1_000_000:
                    self.db.execute("UPDATE devices SET gap_active=1,gap_started_us=? WHERE device_id=?", (reference, dev["device_id"]))
                    self.event("device_receive_gap", dev["device_id"], dev["current_boot"], now,
                               last_received_us=dev["last_received_us"], observer_ready_us=self.subscribed_at,
                               threshold_seconds=gap_seconds, note="no messages while observer subscribed; not proof of power loss")
                fresh_reference = max(dev["last_fresh_received_us"] or dev["first_seen_us"], self.subscribed_at)
                if (not dev["sampling_stale"] and now - fresh_reference >= 60_000_000
                        and now - dev["last_received_us"] < gap_seconds * 1_000_000):
                    self.db.execute("UPDATE devices SET sampling_stale=1 WHERE device_id=?", (dev["device_id"],))
                    self.event("device_sampling_stale", dev["device_id"], dev["current_boot"], now,
                               last_sample_us=dev["last_sample_us"], note="messages arriving but no advancing current UTC sample observed")

    def retention(self, sample_days=7, raw_days=3, max_mb=2048, min_free_mb=512):
        now = self.clock()
        with self.lock:
            if self.raw_relative and str(self.raw_relative) != str(Path("raw") / datetime.fromtimestamp(now / 1e6, timezone.utc).strftime("%Y-%m-%d") / (datetime.fromtimestamp(now / 1e6, timezone.utc).strftime("%H") + ".jsonl")):
                self.raw_file.close()
                self.raw_file = None
                self.raw_relative = None
            removed_raw = 0
            removed_paths = []
            for path in (self.directory / "raw").glob("*/*.jsonl"):
                if self.raw_relative and path == self.directory / self.raw_relative:
                    continue
                try:
                    timestamp = datetime.strptime(path.parent.name + path.stem, "%Y-%m-%d%H").replace(tzinfo=timezone.utc).timestamp()
                except ValueError:
                    continue
                if timestamp < now / 1_000_000 - raw_days * 86400:
                    removed_raw += path.stat().st_size
                    removed_paths.append(str(path.relative_to(self.directory)))
                    path.unlink()
            with self.db:
                cutoff = now - sample_days * 86400 * 1_000_000
                removed = self.db.execute("DELETE FROM samples WHERE received_us<?", (cutoff,)).rowcount
                self.db.execute("DELETE FROM meter_untimed_samples WHERE received_us<?", (cutoff,))
                removed_meter = self.db.execute("DELETE FROM meter_samples WHERE received_us<?", (cutoff,)).rowcount
                messages = self.db.execute("DELETE FROM messages WHERE received_us<?", (cutoff,)).rowcount
                if removed or removed_meter or messages or removed_raw:
                    self.event("retention_pruned", samples=removed + removed_meter, sensor_samples=removed,
                               meter_samples=removed_meter, messages=messages, raw_bytes=removed_raw,
                               received_before_us=cutoff, raw_paths=removed_paths,
                               sample_retention_days=sample_days, raw_retention_days=raw_days)
            self.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()
            self.db.execute("PRAGMA incremental_vacuum").fetchall()
            self.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()
            self.db.commit()
            def usage():
                return sum(f.stat().st_size for f in self.directory.rglob("*") if f.is_file())
            # Quota pruning works by oldest received hour, not old sampling time.
            for _ in range(168):
                if usage() <= max_mb * 1024**2 and shutil.disk_usage(self.directory).free >= min_free_mb * 1024**2:
                    break
                oldest = self.db.execute("SELECT MIN(oldest) FROM (SELECT MIN(received_us) AS oldest FROM samples UNION ALL SELECT MIN(received_us) FROM meter_samples UNION ALL SELECT MIN(received_us) FROM meter_untimed_samples)").fetchone()[0]
                if oldest is None or oldest >= now - 3600 * 1_000_000:
                    with self.db:
                        self.event("storage_pressure", usage_bytes=usage(), free_bytes=shutil.disk_usage(self.directory).free,
                                   note="cannot prune current hour; operator action required")
                    raise OSError("storage pressure: cannot safely prune more history")
                cutoff = (oldest // 3_600_000_000 + 1) * 3_600_000_000
                with self.db:
                    n = self.db.execute("DELETE FROM samples WHERE received_us<?", (cutoff,)).rowcount
                    self.db.execute("DELETE FROM meter_untimed_samples WHERE received_us<?", (cutoff,))
                    meter_n = self.db.execute("DELETE FROM meter_samples WHERE received_us<?", (cutoff,)).rowcount
                    self.db.execute("DELETE FROM messages WHERE received_us<?", (cutoff,))
                    self.event("quota_pruned", samples=n + meter_n, sensor_samples=n, meter_samples=meter_n,
                               received_before_us=cutoff, max_mb=max_mb)
                for path in sorted((self.directory / "raw").glob("*/*.jsonl")):
                    if not self.raw_relative or path != self.directory / self.raw_relative:
                        raw_path, raw_bytes = str(path.relative_to(self.directory)), path.stat().st_size
                        path.unlink()
                        with self.db:
                            self.event("quota_pruned_raw", raw_path=raw_path, raw_bytes=raw_bytes, max_mb=max_mb)
                        break
                self.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()
                self.db.execute("PRAGMA incremental_vacuum").fetchall()
                self.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()
                self.db.commit()
            self.meta("storage_usage_bytes", usage())
            self.db.commit()

    def close(self):
        with self.lock:
            if self.raw_file:
                self.raw_file.close()
            self.db.close()


def mqtt_credentials(username, password_file):
    if username is None and password_file is None:
        return None, None
    if not username or password_file is None:
        raise ValueError('MQTT authentication requires both --username and --password-file')
    password = Path(password_file).read_text(encoding='utf-8').rstrip('\r\n')
    if not password or any(ch in password for ch in ('\r', '\n', '\0')):
        raise ValueError('MQTT password file must contain one nonempty line')
    return username, password


def run(args):
    import paho.mqtt.client as mqtt
    username, password = mqtt_credentials(args.username, args.password_file)
    store = Store(args.data_dir)
    stop, fatal = threading.Event(), []
    application_acks = queue.Queue(maxsize=256)
    stopping = [False]
    if hasattr(signal,"SIGUSR1"):
        faulthandler.register(signal.SIGUSR1,all_threads=True)
    client_id = args.client_id or "meterlink-cloud-" + hashlib.sha256(
        (socket.gethostname() + str(args.data_dir.resolve())).encode()).hexdigest()[:16]
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id,
                         clean_session=False, protocol=mqtt.MQTTv311, manual_ack=True)
    if username is not None:
        client.username_pw_set(username, password)
    client.max_queued_messages_set(256)
    client.connect_timeout = 10
    client.reconnect_delay_set(min_delay=1, max_delay=60)

    def fail(error):
        LOG.exception("durable receive failed; message not acknowledged")
        fatal.append(str(error))
        stop.set()

    def connected(c, user, flags, reason, properties):
        try:
            store.connection("collector_connected", reason=str(reason), session_present=bool(flags.session_present), client_id=client_id)
            if not reason.is_failure:
                c.subscribe([(args.topic,1),("meterlink/standalone/+/status",1)])
        except Exception as error:
            fail(error)

    def subscribed(c, user, mid, reasons, properties):
        try:
            if reasons and all(not reason.is_failure for reason in reasons):
                store.connection("collector_subscribed", topic=args.topic, client_id=client_id)
            else:
                raise RuntimeError("broker rejected subscription")
        except Exception as error:
            fail(error)

    def disconnected(c, user, flags, reason, properties):
        try:
            store.connection("collector_disconnected", reason=str(reason))
        except Exception as error:
            fail(error)

    def connect_failed(c, user):
        try:
            store.connection("collector_connect_failed", reason="TCP/DNS connection failed; automatic retry scheduled")
        except Exception as error:
            fail(error)

    def message(c, user, msg):
        try:
            result = store.ingest(msg.topic, bytes(msg.payload), msg.qos, msg.retain, msg.mid)
            if result.get("app_ack") and not stop.is_set():
                # Network callbacks only persist and enqueue. The main thread
                # owns application publishing and its shutdown order.
                application_acks.put_nowait(result["app_ack"])
            # Poison/invalid packets are ACKed only after their raw evidence and error are durable.
            if msg.qos:
                rc = c.ack(msg.mid, msg.qos)
                if rc != mqtt.MQTT_ERR_SUCCESS:
                    LOG.warning("ACK not queued (%s); persisted sample deduplication handles redelivery", rc)
            LOG.debug("received %s", result)
        except Exception as error:
            fail(error)

    client.on_connect = connected
    client.on_connect_fail = connect_failed
    client.on_subscribe = subscribed
    client.on_disconnect = disconnected
    client.on_message = message
    for sig in (signal.SIGTERM, signal.SIGINT):
        signal.signal(sig, lambda *_: stopping.__setitem__(0,True))
    store.connection("collector_started", client_id=client_id, pid=os.getpid(), broker=args.host,
                     broker_port=args.port, authenticated=username is not None,
                     topic=args.topic, retention_days=args.retention_days, raw_retention_days=args.raw_retention_days,
                     max_data_mb=args.max_data_mb)
    try:
        client.connect_async(args.host, args.port, keepalive=30)
        client.loop_start()
        maintenance = heartbeat = 0
        outgoing = []
        while not stopping[0] and not stop.wait(.05):
            for _ in range(32):
                try:
                    ack = application_acks.get_nowait()
                except queue.Empty:
                    break
                sent = client.publish(ack["topic"],ack["payload"],qos=1,retain=False)
                if sent.rc != mqtt.MQTT_ERR_SUCCESS:
                    raise OSError("application ACK could not be queued; device retains spool")
                outgoing.append(sent)
            outgoing = [item for item in outgoing if not item.is_published()]
            if time.monotonic() >= heartbeat:
                store.heartbeat(args.gap_seconds)
                heartbeat = time.monotonic() + 1
            if time.monotonic() >= maintenance:
                store.retention(args.retention_days, args.raw_retention_days, args.max_data_mb, args.min_free_mb)
                maintenance = time.monotonic() + 300
    except Exception as error:
        LOG.exception("collector main loop failed")
        fatal.append(str(error))
    finally:
        stop.set()
        deadline = time.monotonic() + 2
        for item in locals().get("outgoing",[]):
            remaining = deadline-time.monotonic()
            if remaining <= 0:
                break
            try:
                item.wait_for_publish(timeout=remaining)
            except RuntimeError:
                break
        client.disconnect()
        client.loop_stop()
        try:
            store.connection("collector_stopped", error=fatal[-1] if fatal else None)
        finally:
            store.close()
    return 1 if fatal else 0


def readonly(directory):
    path = Path(directory) / "history.sqlite3"
    db = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=10)
    db.row_factory = sqlite3.Row
    return db


def sample_records(db, device=None, boot=None, since_us=None, limit=30, kind="all"):
    """Read both domains without mapping meter values onto sensor registers."""
    tables = {r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
    result = []
    for table, sample_kind, schema in (("samples", "sensor", SENSOR_SCHEMA),
                                       ("meter_samples", "meter", METER_SCHEMA),
                                       ("meter_untimed_samples", "meter", UNTIMED)):
        if table not in tables or kind not in ("all", sample_kind):
            continue
        clauses, values = [], []
        for column, value in (("device_id", device), ("boot_id", boot)):
            if value is not None:
                clauses.append(column + "=?"); values.append(value)
        if since_us is not None:
            clauses.append("received_us>=?"); values.append(since_us)
        sql = "SELECT * FROM " + table + (" WHERE " + " AND ".join(clauses) if clauses else "")
        sql += " ORDER BY received_us DESC,seq DESC LIMIT ?"
        for entry in db.execute(sql, values + [limit]):
            row = dict(entry)
            if schema == UNTIMED:
                row.update(sampled_us=None,energy_sampled_us=None,voltage_sampled_us=None,clock_error_us=None,clock_source="unsynced")
            row.update(sample_kind=sample_kind, data_schema=schema,
                       sampled_utc=iso(row["sampled_us"]), received_utc=iso(row["received_us"]))
            if sample_kind == "meter":
                row.update(cycle_complete_us=row["sampled_us"], cycle_complete_utc=row["sampled_utc"],
                           energy_sampled_utc=iso(row["energy_sampled_us"]),
                           voltage_sampled_utc=iso(row["voltage_sampled_us"]),
                           energy_kwh=row["energy_raw"] / 100 if row["energy_raw"] is not None else None,
                           voltage_v=row["voltage_raw"] / 10 if row["voltage_raw"] is not None else None)
            result.append(row)
    return sorted(result, key=lambda r: (r["received_us"], r["seq"]), reverse=True)[:limit]


def query(args):
    db = readonly(args.data_dir)
    try:
        if args.action == "status":
            devices = [dict(r) for r in db.execute("SELECT * FROM devices" + (" WHERE device_id=?" if args.device else ""),
                                                  (args.device,) if args.device else ())]
            now = utc_us()
            for row in devices:
                row["last_received_utc"] = iso(row["last_received_us"])
                row["last_sample_utc"] = iso(row["last_sample_us"])
                row["seconds_since_receive"] = (now - row["last_received_us"]) / 1e6 if row["last_received_us"] else None
                row["sampling_age_seconds"] = (now - row["last_sample_us"]) / 1e6 if row["last_sample_us"] else None
                row["last_fresh_received_utc"] = iso(row["last_fresh_received_us"])
                row["sampling_status"] = ("no_current_sample_observed" if row["last_fresh_received_us"] is None
                    else "stale" if now - row["last_fresh_received_us"] > 60_000_000 else "current")
                row["reception_status"] = "gap" if row["gap_active"] else "receiving" if row["last_received_us"] else "retained_only"
                row["open_sequence_gaps"] = db.execute("SELECT COALESCE(SUM(last_seq-first_seq+1-filled),0) FROM gaps WHERE device_id=? AND resolved_us IS NULL", (row["device_id"],)).fetchone()[0]
                current = db.execute("SELECT * FROM boots WHERE device_id=? AND boot_id=?",
                                     (row["device_id"], row["current_boot"])).fetchone()
                row["current_schema"] = dict(current).get("data_schema", SENSOR_SCHEMA) if current else None
                latest = sample_records(db, device=row["device_id"], boot=row["current_boot"], limit=1)
                row["latest_measurement"] = latest[0] if latest else None
            filter_sql = " WHERE device_id=?" if args.device else ""
            filter_values = (args.device,) if args.device else ()
            result = dict(as_of_utc=iso(now), meta={r[0]: json.loads(r[1]) for r in db.execute("SELECT key,value FROM meta")},
                          devices=devices, boots=[dict(r) for r in db.execute("SELECT * FROM boots" + filter_sql + " ORDER BY last_received_us DESC LIMIT 30", filter_values)],
                          recent_daily=[dict(r) for r in db.execute("SELECT * FROM daily" + filter_sql + " ORDER BY day DESC LIMIT 30", filter_values)])
            heartbeat = result["meta"].get("heartbeat_us", 0)
            observer_live = bool(heartbeat and now - heartbeat < 15_000_000)
            result["observer_health"] = "running" if observer_live else "stale_or_stopped"
            result["heartbeat_age_seconds"] = (now - heartbeat) / 1e6 if heartbeat else None
            if not observer_live or not result["meta"].get("connection", {}).get("connected"):
                for row in devices:
                    row["reception_status"] = "observer_unavailable"
        elif args.action == "backup":
            args.output.parent.mkdir(parents=True, exist_ok=True)
            if args.output.exists():
                raise ValueError("backup target exists; choose a new path")
            target = sqlite3.connect(args.output)
            try:
                db.backup(target)
            finally:
                target.close()
            result = dict(backup=str(args.output.resolve()), bytes=args.output.stat().st_size)
        elif args.action == "samples":
            since_us = None
            if args.since:
                when = datetime.fromisoformat(args.since.replace("Z", "+00:00"))
                if when.tzinfo is None:
                    raise ValueError("--since needs an explicit timezone")
                since_us = int(when.timestamp() * 1e6)
            result = sample_records(db, args.device, args.boot, since_us, args.limit, args.kind)
        else:
            table = "events" if args.action == "events" else "samples"
            where, values = [], []
            if args.device:
                where.append("device_id=?"); values.append(args.device)
            if args.action == "events" and args.kind:
                where.append("kind=?"); values.append(args.kind)
            if args.action == "samples" and args.boot:
                where.append("boot_id=?"); values.append(args.boot)
            if args.since:
                when = datetime.fromisoformat(args.since.replace("Z", "+00:00"))
                if when.tzinfo is None:
                    raise ValueError("--since needs an explicit timezone")
                where.append(("at_us" if table == "events" else "received_us") + ">=?")
                values.append(int(when.timestamp() * 1e6))
            order = "id" if table == "events" else "received_us,seq"
            # Separate DESC terms avoids sorting receive time in the wrong direction.
            order = "id DESC" if table == "events" else "received_us DESC,seq DESC"
            sql = "SELECT * FROM " + table + (" WHERE " + " AND ".join(where) if where else "") + " ORDER BY " + order + " LIMIT ?"
            result = [dict(r) for r in db.execute(sql, values + [args.limit])]
            for row in result:
                if table == "events":
                    row["at_utc"] = iso(row["at_us"]); row["details"] = json.loads(row["details"])
                else:
                    row["sampled_utc"] = iso(row["sampled_us"]); row["received_utc"] = iso(row["received_us"])
        print(json.dumps(result, ensure_ascii=False, indent=2))
    finally:
        db.close()
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    for action in ("run", "status", "events", "samples", "backup"):
        p = sub.add_parser(action)
        p.add_argument("--data-dir", type=Path, default=Path(__file__).resolve().parent / "data")
        if action == "run":
            p.add_argument("--host", default="broker.emqx.io"); p.add_argument("--port", type=int, default=1883)
            p.add_argument("--username")
            p.add_argument("--password-file", type=Path)
            p.add_argument("--topic", default="meterlink/standalone/+/telemetry")
            p.add_argument("--client-id"); p.add_argument("--gap-seconds", type=int, default=30)
            p.add_argument("--retention-days", type=int, default=7)
            p.add_argument("--raw-retention-days", type=int, default=3)
            p.add_argument("--max-data-mb", type=int, default=2048)
            p.add_argument("--min-free-mb", type=int, default=512)
        elif action == "backup":
            p.add_argument("--output", type=Path, required=True)
        else:
            p.add_argument("--device")
            if action in ("events", "samples"):
                p.add_argument("--limit", type=int, default=30); p.add_argument("--since")
                if action == "events": p.add_argument("--kind")
                else:
                    p.add_argument("--boot")
                    p.add_argument("--kind", choices=("all", "sensor", "meter"), default="all")
    args = parser.parse_args()
    if args.action == "run" and (args.gap_seconds < 5 or min(args.retention_days, args.raw_retention_days, args.max_data_mb, args.min_free_mb) < 1):
        parser.error("invalid health/storage limits")
    if hasattr(args, "limit") and not 1 <= args.limit <= 10000:
        parser.error("--limit must be 1..10000")
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    return run(args) if args.action == "run" else query(args)


if __name__ == "__main__":
    raise SystemExit(main())
