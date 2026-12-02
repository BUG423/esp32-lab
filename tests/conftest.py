import sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
for path in (ROOT, ROOT / 'openpal/server', ROOT / 'openharmony-certification'):
    sys.path.insert(0, str(path))
