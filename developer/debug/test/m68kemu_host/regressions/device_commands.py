# Copyright (C) 2026, The AROS Development Team. All rights reserved.
"""Public device commands and clipboard layout for the host I/O doubles."""

import re


def clipboard_request(root):
    source = (root / 'compiler/include/devices/clipboard.h').read_text(encoding='latin1')
    return re.search(r'^struct IOClipReq\s*\{[^}]*\};', source, re.M)[0] + '\n'


def device_commands(root):
    headers = root / 'compiler/include'
    result = []
    for path, names in (
        ('exec/io.h', ('CMD_NONSTD',)),
        ('devices/input.h', ('IND_ADDEVENT', 'IND_SETTHRESH', 'IND_SETPERIOD')),
        ('../../rom/devs/console/include/console.h',
         ('CD_ASKKEYMAP', 'CD_ASKDEFAULTKEYMAP', 'CD_SETKEYMAP', 'CD_SETDEFAULTKEYMAP')),
        ('devices/clipboard.h', ('CBD_CHANGEHOOK', 'CBD_POST', 'CBD_CURRENTREADID',
                                 'CBD_CURRENTWRITEID')),
        ('devices/trackdisk.h', ('TD_ADDCHANGEINT', 'TD_REMCHANGEINT', 'TD_REMOVE',
                                 'TD_FORMAT', 'TD_CHANGENUM', 'TD_MOTOR', 'TDF_EXTCOM',
                                 'ETD_READ', 'ETD_WRITE', 'ETD_UPDATE', 'ETD_CLEAR')),
        ('devices/keyboard.h', ('KBD_ADDRESETHANDLER', 'KBD_REMRESETHANDLER',
                               'KBD_RESETHANDLERDONE', 'KBD_READMATRIX',
                               'KBD_READEVENT')),
    ):
        source = (headers / path).read_text(encoding='latin1')
        for name in names:
            result.append(re.search(rf'^#define[ \t]+{name}[ \t]+.*$', source, re.M)[0])
    return '\n'.join(result) + '\n' + clipboard_request(root)
