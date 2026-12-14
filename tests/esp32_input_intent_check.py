#!/usr/bin/env python3
"""Compatibility entry point for the complete owner/storage regression harness."""
import runpy
from pathlib import Path
runpy.run_path(str(Path(__file__).with_name('esp32_owner_storage_check.py')), run_name='__main__')
