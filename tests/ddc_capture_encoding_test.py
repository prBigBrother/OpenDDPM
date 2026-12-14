#!/usr/bin/env python3
import pathlib,sys,unittest,struct,zlib
sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[1]/'scripts'))
from ddc_capture_encoding import unpack_capture
class CaptureEncodingTests(unittest.TestCase):
 def setUp(self):
  self.raw=b'\x07'*1500+b'\x02'*548
  self.meta={'samples':2048,'crc32':zlib.crc32(self.raw),'encoding':'rle32le'}
  self.packed=struct.pack('<IBIB',1500,7,548,2)
 def test_roundtrip(self):
  self.assertEqual(unpack_capture(self.packed,self.meta),self.raw)
  self.assertEqual(unpack_capture(self.raw,{**self.meta,'encoding':'raw'}),self.raw)
 def test_malformed_runs(self):
  for data in [self.packed[:-1],struct.pack('<IB',0,7),struct.pack('<IB',2049,7),struct.pack('<IB',2047,7)]:
   with self.assertRaises(ValueError):unpack_capture(data,self.meta)
 def test_integrity(self):
  with self.assertRaises(ValueError):unpack_capture(self.packed,{**self.meta,'crc32':0})
  with self.assertRaises(ValueError):unpack_capture(self.packed,{**self.meta,'encoding':'unknown'})
if __name__=='__main__':unittest.main()
