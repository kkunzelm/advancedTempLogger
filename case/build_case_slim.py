# SPDX-License-Identifier: GPL-2.0-or-later
"""Slim case for a Raspberry Pi Zero W without pin header.

Same design as build_case.py, only lower. Run in this folder (close
pi-zero-case-slim.FCStd in FreeCAD first):
    freecadcmd build_case_slim.py
"""

import os
import runpy

os.environ["PI_CASE"] = "slim"
runpy.run_path(os.path.join(os.path.dirname(os.path.abspath(__file__)), "build_case.py"))
