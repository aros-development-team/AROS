#!/usr/bin/env python3
"""Check guest Process stack fields through actual child and Exec thunks."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

from run_child_projection import main


if __name__ == '__main__':
    raise SystemExit(main('process_stack', __doc__))
