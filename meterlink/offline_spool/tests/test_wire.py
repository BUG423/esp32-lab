import json,pathlib,subprocess,sys,tempfile,unittest
ROOT=pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'cloud_collector'))
from collector import Store,decode_packet
class WireCompatibility(unittest.TestCase):
 def test_real_c_payloads_and_strict_ack_parser(self):
  with tempfile.TemporaryDirectory() as tmp:
   binary=pathlib.Path(tmp)/'wire'
   subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'meter_cellular_standalone/main'),str(ROOT/'meter_cellular_standalone/main/spool_wire.c'),str(ROOT/'meter_cellular_standalone/main/spool_core.c'),str(pathlib.Path(__file__).with_name('test_wire.c')),'-o',str(binary)],check=True)
   bodies=subprocess.check_output([str(binary)]).splitlines()
   for i,body in enumerate(bodies):
    store=Store(pathlib.Path(tmp)/str(i));p=json.loads(body);topic=f"meterlink/standalone/{p['device_id']}/telemetry"
    result=store.ingest(topic,body);self.assertTrue(result['valid'],result);self.assertEqual(result['added'],len(p['samples']));self.assertIsNotNone(result['app_ack']);store.close()
if __name__=='__main__':unittest.main()
