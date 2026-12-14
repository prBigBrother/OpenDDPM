#!/usr/bin/env python3
"""Fetch pinned HomeSpan/Arduino sources and apply the small IDF adapter patches."""
from pathlib import Path
import hashlib
import shutil
import tarfile
import tempfile
import urllib.request

root = Path(__file__).resolve().parents[1]
vendor = root / 'local/homekit-controller-vendor'
vendor.mkdir(parents=True, exist_ok=True)
sources = [
    ('https://codeload.github.com/HomeSpan/HomeSpan/tar.gz/refs/tags/2.1.8',
     '292f8d45344728752bdc4fa1330604dca38774cce17fde83050b2a90b8433424', 'HomeSpan-2.1.8', 'HomeSpan-2.1.8'),
    ('https://codeload.github.com/espressif/arduino-esp32/tar.gz/refs/tags/3.3.2',
     '51bfc77065a0db9418f7963dca35f13d33b0f0d432b9773a288421a370866960', 'arduino-esp32-3.3.2', 'arduino'),
]
for url, digest, extracted, name in sources:
    target = vendor / name
    if target.exists():
        continue
    with tempfile.TemporaryDirectory(prefix='openddpm-homekit-') as temporary:
        archive = Path(temporary) / 'source.tar.gz'
        urllib.request.urlretrieve(url, archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
            raise SystemExit(f'Checksum mismatch for {name}; no sources installed')
        with tarfile.open(archive) as tar:
            tar.extractall(temporary, filter='data')
        shutil.move(str(Path(temporary) / extracted), target)

arduino = vendor / 'arduino'
# Use only the libraries selected by sdkconfig; upstream's registry manifest
# otherwise fetches unused speech/Zigbee/RainMaker dependencies.
manifest = arduino / 'idf_component.yml'
if manifest.exists():
    manifest.rename(arduino / 'idf_component.yml.upstream')
p = arduino / 'CMakeLists.txt'
s = p.read_text()
if 'list(APPEND requires espressif__mdns)' not in s:
    s = s.replace('set(priv_requires fatfs', 'list(APPEND requires espressif__mdns)\nset(priv_requires fatfs', 1)
p.write_text(s)

hs = vendor / 'HomeSpan-2.1.8/src'
p = hs / 'HomeSpan.h'
s = p.read_text()
if 'StatusCode readStatus=' not in s:
    s = s.replace('  uint8_t updateFlag=0;', '  StatusCode readStatus=StatusCode::OK;\n  uint8_t updateFlag=0;', 1)
    s = s.replace('  SpanCharacteristic *setPerms(uint8_t perms);',
                  '  SpanCharacteristic *setReadStatus(StatusCode status){readStatus=status;return this;}\n  SpanCharacteristic *setPerms(uint8_t perms);', 1)
p.write_text(s)
p = hs / 'HomeSpan.cpp'
s = p.read_text()
s = s.replace('status[i]=StatusCode::OK;                                   // always set status to OK (since no actual reading of device is needed)',
              'status[i]=Characteristics[i]->readStatus;\n        if(status[i]!=StatusCode::OK){Characteristics[i]=NULL;flags|=GET_STATUS;}', 1)
p.write_text(s)
p = hs / 'Span.h'
s = p.read_text()
if 'OPT(InputSourceType);' not in s:
    s = s.replace('      REQ(Identifier);\n      OPT(ConfiguredName);', '      REQ(Identifier);\n      OPT(InputSourceType);\n      OPT(ConfiguredName);', 1)
if 'OPT(SleepDiscoveryMode);' not in s:
    s = s.replace('    REQ(Active);\n    OPT(ActiveIdentifier);', '    REQ(Active);\n    OPT(SleepDiscoveryMode);\n    OPT(ActiveIdentifier);', 1)
p.write_text(s)
print('Pinned HomeSpan 2.1.8 and Arduino 3.3.2 prepared; upstream licenses remain with sources.')
