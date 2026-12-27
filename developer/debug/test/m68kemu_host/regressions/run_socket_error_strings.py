#!/usr/bin/env python3
"""Run the socket error string tag regression against the production bridge."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

from run_socket_bridge import main


if __name__ == '__main__':
    main('test_socket_error_strings')
