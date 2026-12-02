import os
from pathlib import Path
import shutil
import subprocess
import pytest
ROOT=Path(__file__).resolve().parents[1]

def test_native_invariants_with_sanitizers(tmp_path):
    compiler=shutil.which('gcc')
    if not compiler: pytest.skip('gcc unavailable')
    source=ROOT/'tests/native'
    adapter=ROOT/'openharmony-certification/firmware/components/liteos_m_adapter'
    directories=[source/'fakes', ROOT/'iceclock/firmware/main', ROOT/'bassline/firmware/main',
        ROOT/'esp-csi-radar/firmware/main', ROOT/'components/lab_support/include',ROOT/'openpal/firmware/main',adapter/'include']
    sources=[source/'test_core.c',source/'fakes.c',ROOT/'iceclock/firmware/main/calendar.c',
        ROOT/'bassline/firmware/main/fft.c',ROOT/'openpal/firmware/main/pal_state.c',ROOT/'esp-csi-radar/firmware/main/csi_processor.c']
    sources += [adapter/'src'/name for name in ('los_queue.c','los_sem.c','los_mux.c')]
    command=[compiler,'-std=gnu11','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-omit-frame-pointer']
    command += [f'-I{path}' for path in directories]+[str(p) for p in sources]+['-lm','-o',str(tmp_path/'native')]
    subprocess.run(command,check=True,capture_output=True,text=True)
    env=os.environ.copy();env['ASAN_OPTIONS']='detect_leaks=0'
    result=subprocess.run([str(tmp_path/'native')],check=True,capture_output=True,text=True,env=env)
    assert 'invariants passed' in result.stdout
