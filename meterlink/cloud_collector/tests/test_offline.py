from pathlib import Path
import hashlib,json,sys,tempfile,unittest
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from collector import Store,METER_FIELDS,sample_records
from offline import UNTIMED,STATUS
DEV='ml-84c7bb54b108';VOL='0123456789abcdef';BOOT=VOL+'0000000000000001';TOP=f'meterlink/standalone/{DEV}/telemetry'
class OfflineTests(unittest.TestCase):
 def setUp(self):
  self.tmp=tempfile.TemporaryDirectory();self.now=1800000000000000;self.store=Store(Path(self.tmp.name),clock=lambda:self.now)
 def tearDown(self):self.store.close();self.tmp.cleanup()
 def packet(self,first=1,n=3):
  return dict(schema='meterlink.meter_batch.v1',device_id=DEV,boot_id=BOOT,batch_id=f'{BOOT}-{first}',t0_us=self.now+(first-1)*3000000,mono0_us=10000000+(first-1)*3000000,clock_error_us=3000000,clock='4g_ntp',sample_time='cycle_complete',meter_address='001303000002',protocol='DL/T645-2007',source='direct_ir',fields=METER_FIELDS,app_ack=1,spool_id=VOL,first_key=first+63,last_key=first+n+62,storage_keys=list(range(first+63,first+n+63)),samples=[[first+i,i*3000000,3,3000,50,2442,2170,1000000,0,2000000] for i in range(n)])
 def ingest(self,p):return self.store.ingest(TOP,json.dumps(p,separators=(',',':')).encode())
 def test_receipt_only_after_commit_and_exact_payload_hash(self):
  p=self.packet();body=json.dumps(p,separators=(',',':')).encode();r=self.store.ingest(TOP,body)
  self.assertEqual(r['app_ack']['payload'],f'v1,{VOL},64,66,{hashlib.sha256(body).hexdigest()}')
  db=self.store.db;self.assertEqual(db.execute('SELECT COUNT(*) FROM spool_records').fetchone()[0],3)
  self.store.close();self.store=Store(Path(self.tmp.name),clock=lambda:self.now)
  again=self.ingest(p);self.assertEqual(again['added'],0);self.assertEqual(again['app_ack'],r['app_ack'])
 def test_rebatched_replay_dedupes_absolute_time_and_storage_identity(self):
  self.ingest(self.packet());r=self.ingest(self.packet(2,4));self.assertEqual(r['added'],2);self.assertIsNotNone(r['app_ack'])
  self.assertEqual(self.store.db.execute('SELECT COUNT(*) FROM meter_samples').fetchone()[0],5)
 def test_conflicts_and_invalid_storage_ranges_never_confirmed(self):
  self.ingest(self.packet());p=self.packet();p['samples'][0][5]+=1
  self.assertFalse(self.ingest(p)['valid'])
  for k,v in [('spool_id','bad'),('storage_keys',[64,64,66]),('last_key',99),('app_ack',True)]:
   p=self.packet();p[k]=v;self.assertFalse(self.ingest(p)['valid'],k)
  # Same boot/sequence with a different storage key is a row conflict too.
  p=self.packet();p['first_key']=164;p['last_key']=166;p['storage_keys']=[164,165,166];p['samples'][0][5]+=1
  r=self.ingest(p);self.assertTrue(r['valid']);self.assertIsNone(r['app_ack'])
 def test_raw_or_sql_failure_yields_no_ack_and_retry_is_safe(self):
  p=self.packet()
  with patch.object(self.store,'_raw',side_effect=OSError('disk full')):
   with self.assertRaises(OSError):self.ingest(p)
  self.assertEqual(self.store.db.execute('SELECT COUNT(*) FROM meter_samples').fetchone()[0],0)
  with patch('collector.receipt',side_effect=OSError('commit interruption')):
   with self.assertRaises(OSError):self.ingest(p)
  self.assertEqual(self.store.db.execute('SELECT COUNT(*) FROM meter_samples').fetchone()[0],0)
  self.assertEqual(self.ingest(p)['added'],3)
 def test_cold_offline_previous_boot_never_gets_fake_utc(self):
  p=self.packet();p.update(schema=UNTIMED,t0_us=None,clock_error_us=None,clock='unsynced')
  r=self.ingest(p);self.assertTrue(r['valid']);self.assertIsNotNone(r['app_ack'])
  self.assertEqual(self.store.db.execute('SELECT COUNT(*) FROM meter_samples').fetchone()[0],0)
  self.assertEqual(self.store.db.execute('SELECT COUNT(*) FROM devices').fetchone()[0],0)
  row=self.store.db.execute('SELECT * FROM meter_untimed_samples ORDER BY seq').fetchone();self.assertEqual(row['captured_mono_us'],10000000)
  exposed=sample_records(self.store.db,device=DEV,kind='meter')[0];self.assertIsNone(exposed['sampled_us']);self.assertEqual(exposed['clock_source'],'unsynced');self.assertEqual(exposed['voltage_v'],217.0)
  self.assertEqual(self.ingest(p)['added'],0)
  self.assertFalse(self.ingest(self.packet())['valid'])
 def test_device_durable_watermark_prunes_only_confirmed_receipt_details(self):
  self.ingest(self.packet());p=dict(schema=STATUS,device_id=DEV,boot_id=BOOT,spool_id=VOL,pending=0,capacity=104832,durable_ack=65,dropped_new=0,staging_pending=0,write_failures=0,period_ms=3000)
  status_topic=TOP.replace('/telemetry','/status');r=self.store.ingest(status_topic,json.dumps(p).encode());self.assertTrue(r['valid'])
  self.assertEqual(self.store.db.execute('SELECT storage_key FROM spool_records').fetchall()[0][0],66)
  p['durable_ack']=64;self.store.ingest(status_topic,json.dumps(p).encode())
  self.assertEqual(self.store.db.execute('SELECT durable_ack FROM spool_state').fetchone()[0],65)
  p['device_id']='ml-b81f3fc62e74';self.assertFalse(self.store.ingest(status_topic,json.dumps(p).encode())['valid'])
if __name__=='__main__':unittest.main()
