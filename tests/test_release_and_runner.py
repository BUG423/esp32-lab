import json
from pathlib import Path
import subprocess
import sys
import time
import unittest
import pytest
from tools.package_firmware import package
from xts_suite.runner.xts_runner import XtsTestRunner
from xts_suite.core.xts_test_case import XtsTestCase

class Probe(XtsTestCase):
    def test_caught_failure(self):
        try: self.assert_true(False)
        except AssertionError: pass
    def test_no_assertions(self): pass
    def test_hang(self): time.sleep(10)
    def test_skip(self): raise unittest.SkipTest('missing physical fixture')
    def test_ok(self): self.assert_equal(2+2, 4)

class BadCleanup(Probe):
    def tearDown(self): raise RuntimeError('cleanup failed')

@pytest.mark.parametrize('cls,method,status', [(Probe,'test_caught_failure','FAIL'),(Probe,'test_no_assertions','ERROR'),
    (Probe,'test_hang','TIMEOUT'),(Probe,'test_skip','SKIP'),(Probe,'test_ok','PASS'),(BadCleanup,'test_ok','ERROR')])
def test_runner_failure_paths(tmp_path, cls, method, status):
    runner = XtsTestRunner(tmp_path, False, timeout=0.1)
    started = time.monotonic()
    record = runner.run_test_method(cls, method)
    assert record['status'] == status
    assert time.monotonic() - started < 3
    if status != 'PASS': assert record['status'] != 'PASS'


def test_runner_empty_selection_fails(tmp_path):
    runner = XtsTestRunner(tmp_path, False)
    assert not runner.run_modules([])
    report = json.loads((tmp_path/'CTR_COMPATIBILITY_TEST_REPORT.json').read_text())
    assert report['summary']['verdict'] == 'FAILED'
    assert report['environment']['official_certification'] == 'NOT_ASSESSED'


def fixture_build(tmp_path):
    build=tmp_path/'build'; build.mkdir()
    (build/'boot.bin').write_bytes(b'B'*64)
    (build/'app.bin').write_bytes(b'A'*256)
    (build/'flasher_args.json').write_text(json.dumps({'flash_files':{'0x1000':'boot.bin','0x20000':'app.bin'},
        'app':{'offset':'0x20000','file':'app.bin'},'write_flash_args':['--flash_freq','40m'],
        'extra_esptool_args':{'chip':'esp32'}}))
    return build


def test_package_uses_metadata_and_flashes_from_any_directory(tmp_path):
    build=fixture_build(tmp_path); output=tmp_path/'release'
    manifest=package(build, output)
    assert manifest['app_offset'] == '0x20000'
    result=subprocess.run([sys.executable,str(output/'flash.py'),'--port','TEST','--dry-run'],cwd='/',capture_output=True,text=True)
    assert result.returncode == 0
    command=json.loads(result.stdout)
    assert '0x20000' in command and '40m' in command
    (output/'app.bin').write_bytes(b'corrupt')
    assert subprocess.run([sys.executable,str(output/'flash.py'),'--port','TEST','--dry-run'],capture_output=True).returncode != 0


@pytest.mark.parametrize('failure', ['missing','empty','overlap'])
def test_package_rejects_invalid_images(tmp_path, failure):
    build=fixture_build(tmp_path)
    if failure == 'missing': (build/'app.bin').unlink()
    elif failure == 'empty': (build/'app.bin').write_bytes(b'')
    else:
        data=json.loads((build/'flasher_args.json').read_text())
        data['flash_files']['0x1001']=data['flash_files'].pop('0x20000')
        data['app']['offset']='0x1001'
        (build/'flasher_args.json').write_text(json.dumps(data))
    with pytest.raises(ValueError): package(build, tmp_path/'release')
    assert not (tmp_path/'release').exists()
