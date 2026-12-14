import subprocess
import sys
import tempfile
from pathlib import Path


tool = Path(__file__).resolve().parents[1] / 'tools' / 'aa_logcat.py'
session = ('AA AAP IN state=3 id=0x0005 DiscoveryRequest epoch_ms=20000\n'
           'AA USB session failed before first successful ChannelOpen epoch_ms=30000\n')
phone = '''18.999 1 2 E CAR.GAL: invalid display id
20.000 1 2 E other: SecurityException
20.001 1 2 E CAR.GAL: ServiceDiscovery invalid VideoConfig private-value
21.003 1 2 W System: SecurityException SYSTEM_AUTOMOTIVE_PROJECTION
22.501 1 2 E GH.ConnLoggerV2: Failed to register vehicle with CDM
31.001 1 2 E CAR.GAL: error
'''
with tempfile.TemporaryDirectory() as directory:
    board = Path(directory) / 'board.log'
    command = [sys.executable, str(tool), '--board', str(board)]
    board.write_text(session)
    result = subprocess.run(command, input=phone, text=True, capture_output=True, check=True)
    assert result.stdout.splitlines() == [
        'epoch_ms=20001 line=3 events=discovery,display,failure',
        'epoch_ms=21003 line=4 events=projection-role,security-exception,failure',
        'epoch_ms=22501 line=5 events=vehicle-registration-failed,failure',
    ]
    for invalid in ('', session * 2, session.replace('AA USB', 'AA Idle -> AAP Version\nAA USB')):
        board.write_text(invalid)
        result = subprocess.run(command, input=phone, text=True, capture_output=True)
        assert result.returncode and not result.stdout
