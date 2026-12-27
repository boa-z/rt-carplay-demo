# SPDX-License-Identifier: GPL-3.0-or-later
from building import *

group = SConscript('runtime/SConscript')
src = Glob('main.c')
if GetDepend('RTCARPLAY_DEMO_LAUNCHER'):
    src += Glob('ui/*.c') + Glob('ui/fonts/*.c') + Glob('ui/icons/*.c')
group += DefineGroup('Applications', src, depend=[''], CPPPATH=[GetCurrentDir()])
Return('group')
