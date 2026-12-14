#!/usr/bin/env python3
"""Compile production owner/storage code with host I/O adapters; no device access."""
from pathlib import Path
import subprocess
import tempfile
root = Path(__file__).resolve().parents[1]
host = root / 'tests/firmware-host'
firmware = root / 'firmware/monitor-controller'
with tempfile.TemporaryDirectory(prefix='openddpm-owner-storage-') as temporary:
    build = Path(temporary)
    includes = [f'-I{p}' for p in [host/'cec-include', host/'include', host/'vendor', root/'tests/fixtures/esp32-private', firmware/'controller/main', firmware/'protocol', firmware/'read-probe/main']]
    objects = []
    for path in [host/'vendor/cJSON.c', firmware/'protocol/preset_plan.c', firmware/'protocol/ddc.c', firmware/'protocol/cec_wire.c']:
        obj = build/(path.stem+'.o')
        subprocess.run(['clang', '-std=c11', '-Wno-deprecated-declarations', '-fsanitize=address,undefined', *includes, '-c', str(path), '-o', str(obj)], check=True)
        objects.append(str(obj))
    for name, extra in [('storage', []), ('controller', []), ('controller', ['-DOPENDDPM_DIAG_VCP_STAGES=1']), ('homekit', []), ('cec', []), ('hdmi_settings', [])]:
        binary = build/(name + ('-stages' if extra else ''))
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-const-variable', '-fsanitize=address,undefined', *extra, *includes, str(host/(name+'.cpp')), *objects, '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
