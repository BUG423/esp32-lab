from pathlib import Path
import copy
import json
import sqlite3
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from collector import Store, SCHEMA, METER_SCHEMA, SENSOR_SCHEMA, METER_FIELDS, sample_records
from health_report import snapshot, summarize, render

DEVICE = "ml-84c7bb54b108"
TOPIC = f"meterlink/standalone/{DEVICE}/telemetry"


class MeterCollectorTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.now = 1_800_000_000_000_000
        self.store = Store(Path(self.directory.name), clock=lambda: self.now)
        self.store.connection("collector_started")
        self.store.connection("collector_subscribed")

    def tearDown(self):
        self.store.close()
        self.directory.cleanup()

    def packet(self, seqs=(1,), boot="bbbbbbbb", mask=3, sampled=None):
        return dict(schema=METER_SCHEMA, device_id=DEVICE, boot_id=boot,
                    batch_id=f"{boot}-{seqs[0]}", t0_us=self.now-2_000_000 if sampled is None else sampled,
                    mono0_us=120_000_000, clock_error_us=2_000_000, clock="4g_ntp",
                    sample_time="cycle_complete", meter_address="001303000002",
                    protocol="DL/T645-2007", source="direct_ir", fields=list(METER_FIELDS),
                    samples=[[seq, i*1_500_000, mask, 0, 50,
                              2442 if mask & 1 else None, 2170 if mask & 2 else None,
                              600_000 if mask & 1 else None, 0 if mask & 2 else None,
                              1_000_000] for i,seq in enumerate(seqs)])

    def ingest(self, packet=None, **kwargs):
        body = self.packet(**kwargs) if packet is None else packet
        return self.store.ingest(TOPIC, json.dumps(body).encode())

    def sensor(self, seqs=(1,), boot="aaaaaaaa"):
        body = dict(schema=SENSOR_SCHEMA, device_id=DEVICE, boot_id=boot, batch_id="sensor",
                    fields=["seq","dt_us","r0","r1"], sample_time="rx_complete", clock="4g_ntp",
                    clock_error_us=1000, t0_us=self.now-1_000_000,
                    samples=[[seq,i*51000,250,350] for i,seq in enumerate(seqs)])
        return self.store.ingest(TOPIC,json.dumps(body).encode())

    def test_meter_values_use_independent_table_and_actual_item_timestamps(self):
        result = self.ingest()
        self.assertTrue(result["valid"])
        self.assertEqual(result["schema"], METER_SCHEMA)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0],0)
        row = self.store.db.execute("SELECT * FROM meter_samples").fetchone()
        self.assertEqual((row["energy_raw"],row["voltage_raw"]),(2442,2170))
        self.assertEqual(row["energy_sampled_us"],row["sampled_us"]-600_000)
        self.assertEqual(row["voltage_sampled_us"],row["sampled_us"])
        self.assertEqual(row["meter_address"],"001303000002")
        self.assertEqual(self.store.db.execute("SELECT samples FROM daily").fetchone()[0],1)
        self.assertEqual(self.store.db.execute("SELECT unique_samples FROM boots").fetchone()[0],1)
        display=sample_records(self.store.db,device=DEVICE,kind="meter")[0]
        self.assertNotIn("register0",display)
        self.assertEqual(display["energy_kwh"],24.42)
        self.assertEqual(display["voltage_v"],217.0)
        self.assertEqual(display["sample_kind"],"meter")

    def test_single_item_modes_preserve_unselected_null_and_selected_zero(self):
        energy=self.packet(mask=1);energy["samples"][0][5]=0
        self.ingest(energy)
        self.now+=3_000_000
        voltage=self.packet(seqs=(2,),mask=2);voltage["samples"][0][6]=0
        self.ingest(voltage)
        rows=sample_records(self.store.db,device=DEVICE,kind="meter")
        self.assertEqual((rows[0]["energy_raw"],rows[0]["energy_sampled_us"],rows[0]["voltage_v"]),(None,None,0.0))
        self.assertEqual((rows[1]["energy_kwh"],rows[1]["voltage_raw"],rows[1]["voltage_sampled_us"]),(0.0,None,None))

    def test_invalid_mask_null_ranges_types_and_timing_are_archived_not_inserted(self):
        mutations=[(2,0),(2,4),(2,True),(3,-1),(3,60001),(4,2001),(5,None),(5,100_000_000),
                   (5,True),(6,10000),(6,2170.0),(7,-1),(7,1_000_001),(7,None),(9,60_000_001)]
        for index,value in mutations:
            p=self.packet();p["samples"][0][index]=value
            self.assertFalse(self.ingest(p)["valid"],(index,value))
        p=self.packet(mask=1);p["samples"][0][6]=2170
        self.assertFalse(self.ingest(p)["valid"])
        p=self.packet(mask=1);p["samples"][0][8]=0
        self.assertFalse(self.ingest(p)["valid"])
        p=self.packet();p["mono0_us"]=500_000
        self.assertFalse(self.ingest(p)["valid"])
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM meter_samples").fetchone()[0],0)

    def test_meter_metadata_and_field_order_are_strict(self):
        for key,value in [("meter_address",1303000002),("meter_address","001303000003"),
                          ("protocol","Modbus"),("source","cached"),("sample_time","rx_complete"),
                          ("clock","pc_sync"),("fields",METER_FIELDS[:-1])]:
            p=self.packet();p[key]=value
            self.assertFalse(self.ingest(p)["valid"],key)

    def test_meter_duplicate_and_partial_gap_fill_share_durable_identity(self):
        p=self.packet(seqs=(1,4));self.ingest(p)
        self.assertEqual(self.ingest(p)["added"],0)
        self.ingest(seqs=(2,3),sampled=self.now-10_000_000)
        gap=self.store.db.execute("SELECT * FROM gaps").fetchone()
        self.assertIsNotNone(gap["resolved_us"])
        self.assertEqual(self.store.db.execute("SELECT unique_samples FROM boots").fetchone()[0],4)
        self.assertEqual(self.store.db.execute("SELECT SUM(samples) FROM daily").fetchone()[0],4)

    def test_same_boot_cannot_change_domains_in_either_direction(self):
        self.sensor()
        self.assertFalse(self.ingest(boot="aaaaaaaa")["valid"])
        self.ingest()
        self.assertFalse(self.sensor(boot="bbbbbbbb")["valid"])
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM samples").fetchone()[0],1)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM meter_samples").fetchone()[0],1)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM events WHERE kind='sample_schema_conflict'").fetchone()[0],2)

    def test_status_query_and_health_count_meter_cycles_not_selected_items(self):
        self.sensor();self.now+=5_000_000;self.ingest();self.store.heartbeat()
        current=snapshot(Path(self.directory.name),DEVICE,clock=lambda:self.now)
        report=summarize(current)
        self.assertEqual(report["current_status"],"receiving")
        self.assertEqual(report["total_unique_samples"],2)
        self.assertEqual(report["received_count_unit"],"valid_meter_cycle")
        self.assertEqual(report["current_measurement_schema"],METER_SCHEMA)
        self.assertEqual(report["latest_measurement"]["voltage_v"],217.0)
        self.assertIn("双项同一周期计1条",render(report))
        self.assertEqual(len(sample_records(self.store.db,device=DEVICE,kind="all")),2)
        self.assertEqual(len(sample_records(self.store.db,device=DEVICE,kind="sensor")),1)

    def test_cli_samples_filter_and_status_show_meter_without_sensor_registers(self):
        self.sensor(); self.now+=5_000_000; self.ingest(); self.store.heartbeat()
        script=Path(__file__).resolve().parents[1]/"collector.py"
        def cli(action,*options):
            output=subprocess.check_output([sys.executable,str(script),action,"--data-dir",
                                            self.directory.name,"--device",DEVICE,*options],text=True)
            return json.loads(output)
        rows=cli("samples","--kind","meter","--limit","2")
        self.assertEqual(len(rows),1)
        self.assertEqual(rows[0]["energy_kwh"],24.42)
        self.assertNotIn("register0",rows[0])
        self.assertEqual({row["sample_kind"] for row in cli("samples")},{"sensor","meter"})
        state=cli("status")
        self.assertEqual(state["devices"][0]["current_schema"],METER_SCHEMA)
        self.assertEqual(state["devices"][0]["latest_measurement"]["voltage_v"],217.0)

    def test_old_item_timestamp_does_not_refresh_group_sampling_heartbeat(self):
        p=self.packet();p["samples"][0][7]=60_000_000;p["samples"][0][9]=60_000_000
        self.assertTrue(self.ingest(p)["valid"])
        row=self.store.db.execute("SELECT * FROM devices").fetchone()
        self.assertIsNone(row["last_fresh_received_us"])
        self.assertIsNotNone(row["last_sample_us"])

    def test_old_and_unset_time_meter_data_is_kept_without_false_freshness(self):
        self.assertTrue(self.ingest(sampled=0)["valid"])
        row=self.store.db.execute("SELECT * FROM devices").fetchone()
        self.assertIsNone(row["last_fresh_received_us"])
        display=sample_records(self.store.db,kind="meter")[0]
        self.assertEqual(display["energy_sampled_us"],-600_000)

    def test_meter_retention_and_lifetime_dedup_keep_daily_history(self):
        p=self.packet();self.ingest(p)
        self.now+=8*86400*1_000_000
        self.store.retention(min_free_mb=1)
        self.assertEqual(self.store.db.execute("SELECT COUNT(*) FROM meter_samples").fetchone()[0],0)
        self.assertEqual(self.ingest(p)["added"],0)
        self.assertEqual(self.store.db.execute("SELECT SUM(samples) FROM daily").fetchone()[0],1)

    def test_meter_only_quota_reclaims_physical_database(self):
        old=self.now-2*3600*1_000_000
        rows=[(DEVICE,"bbbbbbbb",i,old,old,3,1500,50,2442,2170,600000,0,old-600000,old,1000000,
               "001303000002","DL/T645-2007","direct_ir",2000000,"4g_ntp",1) for i in range(1,12001)]
        self.store.db.executemany("INSERT INTO meter_samples VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",rows)
        self.store.db.commit();self.store.db.execute("PRAGMA wal_checkpoint(TRUNCATE)").fetchall()
        before=sum(f.stat().st_size for f in Path(self.directory.name).rglob('*') if f.is_file())
        self.assertGreater(before,1024**2)
        self.store.retention(max_mb=1,min_free_mb=1)
        after=sum(f.stat().st_size for f in Path(self.directory.name).rglob('*') if f.is_file())
        self.assertLessEqual(after,1024**2)
        event=self.store.db.execute("SELECT details FROM events WHERE kind='quota_pruned'").fetchone()
        self.assertEqual(json.loads(event[0])["meter_samples"],12000)


class MigrationTests(unittest.TestCase):
    def test_existing_sensor_database_is_additively_migrated(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/"history.sqlite3"
            db=sqlite3.connect(path)
            old=SCHEMA.replace(" data_schema TEXT NOT NULL DEFAULT 'meterlink.batch.v1',\n","")
            db.executescript(old)
            db.execute("INSERT INTO boots VALUES(?,?,?,?,?,?,?,?,?)",(DEVICE,"aaaaaaaa",1,1,1,1,1,0,1))
            db.execute("INSERT INTO samples VALUES(?,?,?,?,?,?,?,?,?,?)",(DEVICE,"aaaaaaaa",1,1800000000000000,1800000000000000,250,350,1,"4g_ntp",1))
            db.commit();db.close()
            store=Store(Path(directory))
            try:
                self.assertEqual(store.db.execute("SELECT data_schema FROM boots").fetchone()[0],SENSOR_SCHEMA)
                self.assertEqual(store.db.execute("SELECT register0 FROM samples").fetchone()[0],250)
                self.assertEqual(store.db.execute("SELECT COUNT(*) FROM meter_samples").fetchone()[0],0)
            finally:store.close()


if __name__=="__main__":unittest.main()
