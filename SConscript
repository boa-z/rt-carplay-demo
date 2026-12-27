# SPDX-License-Identifier: GPL-3.0-or-later
import os
from building import *

cwd = GetCurrentDir()
sdk_root = os.environ.get('AIC_ROOT') or Dir('#').abspath
cpppath = [cwd, cwd + '/platform']

group = SConscript('runtime/SConscript')
src = Glob('main.c')
if GetDepend('RTCARPLAY_DEMO_LAUNCHER'):
    src += Glob('ui/*.c') + Glob('ui/fonts/*.c') + Glob('ui/icons/*.c')
if GetDepend('RTCARPLAY_OTA'):
    src += Glob('platform/ota_lubanlite.c')
    if not GetDepend('RTCARPLAY_INTERNET_SHARE'):
        src += Glob('runtime/app/network_manager.c')
if GetDepend('RTCARPLAY_WIFI_STA_MAINTENANCE'):
    src += Glob('platform/wifi_sta_lubanlite.c')

if GetDepend('RTCARPLAY_NETWORK_TIME'):
    src += Glob('platform/network_time_lubanlite.c')
if GetDepend('RTCARPLAY_USB_FILE_SYNC'):
    # Application composition: reuse the upstream class, sync service, DFS
    # adapter and development descriptors. Do not link its shell.
    usb_root = os.path.join(sdk_root, 'packages', 'third-party', 'cherryusb')
    src += Glob('platform/usb_file_sync.c')
    for source in ('class/adb/usbd_adb.c', 'class/adb/usbd_adb_sync.c',
                   'demo/adb_template.c'):
        src += Glob(os.path.join(usb_root, source))
    # newlib defines st_mtime as st_mtim.tv_sec, colliding with the upstream
    # VFS field name. Compile a narrowly adapted copy, leaving upstream intact.
    import building
    def prepare_usb_vfs(target, source, env):
        import subprocess, sys
        return subprocess.call([sys.executable, str(source[1]),
                                str(source[0]), str(target[0])])
    src += building.Env.Command(
        os.path.join(cwd, 'generated/rt_vfs_dfs.c'),
        [os.path.join(usb_root, 'platform/rtthread/rt_vfs_dfs.c'),
         os.path.join(cwd, 'tools/prepare_usb_vfs.py')], prepare_usb_vfs)
    cpppath += [os.path.join(usb_root, directory)
                for directory in ('common', 'core', 'class/adb')]
    cpppath.append(os.path.join(sdk_root, 'packages', 'third-party',
                                'cherryusb-luban'))

# Firmware version shown on the Settings page. image_cfg.json is the single
# source of truth: mkcpio.py copies the same string into the OTA package.
def firmware_version():
    chip = GetDepend('PRJ_CHIP')
    board = GetDepend('PRJ_BOARD')
    if not isinstance(chip, str) or not isinstance(board, str):
        return 'unknown'
    path = os.path.join(sdk_root, 'target', chip.strip('"'), board.strip('"'),
                        'pack', 'image_cfg.json')
    try:
        import json
        with open(path) as cfg:
            # image_cfg.json allows // comments; strip them before parsing.
            text = ''.join(line.split('//')[0].strip()
                           for line in cfg.readlines())
        text = text.replace(',}', '}').replace(',]', ']')
        return str(json.loads(text)['image']['info']['version'])
    except Exception as error:
        print('[rtcarplay] firmware version unavailable: %s' % error)
        return 'unknown'

# Commit hash of the running image; the nightly channel treats a different
# published hash as a new build even when the version string is unchanged.
def build_commit():
    try:
        import subprocess
        import re
        override = os.environ.get('RTCARPLAY_BUILD_COMMIT', '')
        if override:
            if not re.match(r'^[0-9a-f]{40}$', override):
                raise ValueError('invalid RTCARPLAY_BUILD_COMMIT')
            return override
        out = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=sdk_root)
        if not isinstance(out, str):
            out = out.decode('ascii', 'replace')
        dirty = subprocess.check_output(
            ['git', 'status', '--porcelain', '--untracked-files=no'],
            cwd=sdk_root)
        return out.strip() + ('-dirty' if dirty.strip() else '')
    except Exception as error:
        print('[rtcarplay] build commit unavailable: %s' % error)
        return 'unknown'

# The values are passed unquoted and stringified in C: quoted definitions do
# not survive SCons' command-line splitting on every host.
commit = build_commit()
cppdefines = ['RTCARPLAY_FW_VERSION=%s' % firmware_version(),
              'RTCARPLAY_BUILD_COMMIT=%s' % commit]

group += DefineGroup('Applications', src, depend=[''], CPPPATH=cpppath,
                     LOCAL_CPPDEFINES=cppdefines)

if GetDepend('RTCARPLAY_DEMO_LAUNCHER'):
    import time
    epoch = os.environ.get('SOURCE_DATE_EPOCH')
    build_time = time.gmtime(int(epoch)) if epoch is not None else time.gmtime()
    timestamp = time.strftime('%Y-%m-%dT%H:%M:%SZ', build_time)
    build_info_group = DefineGroup('CarPlay build info', Glob('platform/carplay_build_info.c'),
                                   depend=[''],
                                   LOCAL_CPPDEFINES=cppdefines + ['RTCARPLAY_BUILD_TIME_UTC=%s' % timestamp])
    import building
    build_info_object = File('platform/carplay_build_info' + building.Env.subst('$OBJSUFFIX'))
    Depends(build_info_object, Value(timestamp))
    group = group + build_info_group

Return('group')
