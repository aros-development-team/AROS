#!/usr/bin/env python3
"""Run the GadTools/Intuition menu strip ownership and lifecycle regression."""
# Copyright (C) 2026, The AROS Development Team. All rights reserved.

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess  # nosec B404 - invokes developer-selected compiler and test
import tempfile


def function(path, name):
    """Extract one top-level C function definition, preserving line numbers."""
    source = path.read_text(encoding='latin-1')
    masked = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source)
    match = re.search(r'(?m)^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', masked)
    if not match:
        raise ValueError(f'{path}: definition of {name} not found')
    end = masked.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    line = source[:match.start()].count('\n') + 1
    return f'#line {line} "{path.name}"\n' + source[match.start():end] + '\n'


def has_function(source, name):
    masked = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                    lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0]), source)
    return re.search(r'(?m)^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)[^;{}]*\{', masked) is not None


def menu_constants(root, bridge, header_text, offsets_text, thunks_text, intuition, abi):
    consts = []
    includes = root / 'compiler/include'
    gadtools = (includes / 'libraries/gadtools.h').read_text(encoding='latin-1')
    graphics = (includes / 'graphics/text.h').read_text(encoding='latin-1')
    tags = (includes / 'utility/tagitem.h').read_text(encoding='latin-1')
    shadow = (bridge / 'm68kemu_shadow.h').read_text(encoding='latin-1')
    consts.append(re.search(r'^typedef ULONG Tag;.*?^} [^\n]*;\n', tags, re.M | re.S)[0])
    for name in ('TAG_DONE', 'TAG_IGNORE', 'TAG_MORE', 'TAG_SKIP', 'TAG_USER'):
        consts.append(re.search(r'^#define ' + name + r'\s+\S+', tags, re.M)[0] + '\n')
    for source, name in ((gadtools, 'NewMenu'), (graphics, 'TextAttr'),
                         (header_text, 'M68KMenuEntry'), (thunks_text, 'MenuLink'),
                         (thunks_text, 'MenuFont')):
        consts.append(re.search(r'^struct ' + name + r'\s*\{[^}]*\};\n', source, re.M)[0])
    for source, names in (
            (gadtools, ('NM_END', 'NM_IGNORE', 'NM_TITLE', 'NM_ITEM', 'NM_SUB', 'NM_BARLABEL')),
            (gadtools, ('GT_TagBase', 'GTMN_Menu', 'GTMN_TextAttr', 'IM_ITEM', 'IM_SUB')),
            (intuition, ('CHECKIT', 'MENUTOGGLE')),
            (graphics, ('FSB_TAGGED', 'FSF_TAGGED')),
            (shadow, ('M68K_SHADOW_WINDOW',)),
            (offsets_text, ('M68K_TA_NAME', 'M68K_TA_YSIZE', 'M68K_TA_STYLE', 'M68K_TA_FLAGS')),
            (intuition, ('CHECKED', 'ITEMENABLED', 'MENUENABLED',
                         'IDCMP_MENUPICK', 'IDCMP_MENUVERIFY')),
            (offsets_text, ('M68K_IMSG_IDCMPWINDOW', 'M68K_WIN_MOUSEX', 'M68K_WIN_MOUSEY'))):
        for name in names:
            consts.append(re.search(r'^#define ' + name + r'\b.*\n', source, re.M)[0])
    for name in ('NewMenu', 'MenuItem', 'IntuiMessage', 'TagItem', 'TextAttr'):
        size = re.search(r'^SIZ\|' + name + r'\|(\d+)\|', abi, re.M)[1]
        consts.append(f'#define {name}_Size {size}\n')
    for name, field in (('NewMenu', 'nm_Label'), ('NewMenu', 'nm_UserData'),
                        ('IntuiMessage', 'Code'), ('TagItem', 'ti_Data')):
        offset = re.search(r'^OFF\|' + name + r'\|' + field + r'\|(\d+)\|', abi, re.M)[1]
        consts.append(f'#define {name}_{field} {offset}\n')
    return consts


def prepare(root, output):
    bridge = root / 'rom/m68kemu'
    header = bridge / 'm68kemu_intern.h'
    offsets = bridge / 'm68kemu_offsets.h'
    thunks = bridge / 'm68kemu_thunks.c'

    header_text = header.read_text(encoding='latin-1')
    offsets_text = offsets.read_text(encoding='latin-1')
    thunks_text = thunks.read_text(encoding='latin-1')

    # Extract menustrips/gtmenus capacity constants if defined, else fall back to legacy sizes.
    consts = []
    for name, fallback in (('M68KEMU_MAX_MENUITEMS', '512'),
                           ('M68KEMU_MAX_MENUSTRIPS', '8'),
                           ('M68KEMU_MAX_GTMENUS', '16')):
        m = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', header_text, re.M)
        consts.append(f'#define {name} {m[1] if m else fallback}\n')
    for name in ('M68K_WIN_USERPORT',):
        m = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', offsets_text, re.M)
        if not m:
            raise ValueError(f'{offsets}: #define {name} not found')
        consts.append(f'#define {name} {m[1]}\n')
    for name in ('M68K_MENU_NEXT', 'M68K_MENU_LEFT', 'M68K_MENU_TOP', 'M68K_MENU_WIDTH',
                 'M68K_MENU_HEIGHT', 'M68K_MENU_FLAGS', 'M68K_MENU_NAME', 'M68K_MENU_FIRST',
                 'M68K_MI_NEXT', 'M68K_MI_LEFT', 'M68K_MI_TOP', 'M68K_MI_WIDTH',
                 'M68K_MI_HEIGHT', 'M68K_MI_FLAGS', 'M68K_MI_MUTEX', 'M68K_MI_ITEMFILL',
                 'M68K_MI_SELECTFILL', 'M68K_MI_COMMAND', 'M68K_MI_SUBITEM', 'M68K_MI_NEXTSELECT'):
        m = re.search(r'^[ \t]*#define[ \t]+' + name + r'[ \t]+([^\n]+)', thunks_text, re.M)
        if not m:
            raise ValueError(f'{thunks}: #define {name} not found')
        consts.append(f'#define {name} {m[1]}\n')

    has_owned = 'BOOL owned;' in header_text and 'menustrips[' in header_text
    consts.append(f'#define HAS_MENUSTRIP_OWNED {1 if has_owned else 0}\n')
    consts.extend(re.findall(r'^#define M68K_WIN_MENUSTRIP\b.*\n', offsets_text, re.M))
    abi = (bridge / 'm68k_offsets.txt').read_text(encoding='latin-1')
    offset = re.search(r'^OFF\|Window\|MenuStrip\|(\d+)\|', abi, re.M)[1]
    consts.append(f'#define Window_MenuStrip {offset}\n')
    intuition = (root / 'compiler/include/intuition/intuition.h').read_text(encoding='latin-1')
    consts.extend(menu_constants(root, bridge, header_text, offsets_text, thunks_text,
                                 intuition, abi))
    for name in ('NOITEM', 'NOSUB', 'MENUNUM', 'ITEMNUM', 'SUBNUM',
                 'SHIFTMENU', 'SHIFTITEM', 'SHIFTSUB', 'FULLMENUNUM'):
        consts.append(re.search(r'^#define ' + name + r'\b.*\n', intuition, re.M)[0])
    (output / 'constants.inc').write_text(''.join(consts))

    prod = ''
    prod += function(thunks, 'strip_contains')
    prod += function(header, 'm68k_in_mem')
    for fn in ('gt_find', 'gt_attached', 'gt_collect', 'gt_swap_links', 'gt_prepare_links'):
        prod += function(thunks, fn)
    for fn in ('menumap_add', 'menu_fill_from_m68k', 'menu_fill_free',
               'items_from_m68k', 'menus_from_m68k', 'items_free', 'menus_free'):
        prod += function(thunks, fn)

    if has_function(thunks_text, 'gt_native_of'):
        prod += function(thunks, 'gt_native_of')
    if has_function(thunks_text, 'gt_strip_native'):
        prod += function(thunks, 'gt_strip_native')
    for fn in ('strip_of', 'strip_detach_window', 'strip_detach_native'):
        if has_function(thunks_text, fn):
            prod += function(thunks, fn)

    for fn in ('menu_m68k_of', 'textattr_in', 'gt_sync_item', 'gt_sync_mirror',
               'gt_drop_font', 'gt_finish_layout', 'gt_layout_value', 'menu_layout_tags',
               'gt_prepare_layout', 'gt_mirror_items',
               'gt_mirror_menus', 'gt_free_mirror', 'gt_unlink', 'thunk_gadtools_CreateMenusA_t',
               'thunk_gadtools_LayoutMenusA_t', 'thunk_gadtools_LayoutMenuItemsA_t',
               'menus_sync_back', 'imsg_to_m68k'):
        prod += function(thunks, fn)

    prod += function(thunks, 'thunk_intuition_CloseWindow')
    prod += function(thunks, 'thunk_intuition_SetMenuStrip_t')
    prod += function(thunks, 'thunk_intuition_ClearMenuStrip_t')
    prod += function(thunks, 'thunk_intuition_ItemAddress_t')
    prod += function(thunks, 'thunk_gadtools_FreeMenus_t')

    (output / 'production.inc').write_text(prod, encoding='latin-1')


def run(args, output):
    output.mkdir(parents=True, exist_ok=True)
    prepare(args.source_root, output)
    if args.prepare_only:
        return 0
    exe = output / 'test_menu_strip_lifecycle'
    command = shlex.split(args.cc) + [
        '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-unused-function', '-g', '-O1', '-I' + str(output),
        str(Path(__file__).with_name('test_menu_strip_lifecycle.c')), '-o', str(exe),
    ]
    if args.sanitize:
        command += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run(command, check=True)  # nosec B603
    env = os.environ.copy()
    env.setdefault('ASAN_OPTIONS', 'detect_leaks=0')
    return subprocess.run([exe], env=env).returncode  # nosec B603


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path,
                        default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    if args.build_dir:
        return run(args, args.build_dir.resolve())
    if args.prepare_only:
        parser.error('--prepare-only requires --build-dir')
    with tempfile.TemporaryDirectory(prefix='m68kemu-menu-strip-') as path:
        return run(args, Path(path))


if __name__ == '__main__':
    raise SystemExit(main())
