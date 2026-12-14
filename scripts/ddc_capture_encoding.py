"""Decode raw and run-length encoded samples from the S3 analyzer."""
import struct
import zlib


def unpack_capture(payload, metadata):
    count=metadata['samples']
    if not isinstance(count,int) or not 1024<=count<=4000000:
        raise ValueError('Invalid sample count')
    encoding=metadata.get('encoding','raw')
    if encoding=='raw':
        data=bytes(payload)
    elif encoding=='rle32le':
        if len(payload)%5:
            raise ValueError('Truncated RLE record')
        data=bytearray()
        for length, value in struct.iter_unpack('<IB',payload):
            if not length or length>count-len(data):
                raise ValueError('Invalid RLE run length')
            data.extend(bytes([value])*length)
    else:
        raise ValueError('Unsupported capture encoding')
    if len(data)!=count or zlib.crc32(data)!=metadata['crc32']:
        raise ValueError('Capture length/CRC mismatch')
    return data
