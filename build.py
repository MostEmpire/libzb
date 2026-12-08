"""
build.py -- build libzb.a without CMake.

    python build.py [-j N] [--clean]      -> build/python/libzb/libzb.a

The dependencies come from the submodules deps/tc32-common and deps/libdrv
(git submodule update --init), or from the directories in the environment
variables TC32_COMMON_DIR and LIBDRV_DIR. A parent project's build.py
imports this file and calls library() with its own paths.
"""
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def library(root, deps):
    """libzb's build description. root is this repository and deps maps each
    dependency's name ('tc32-common', 'libdrv') to its checkout; both
    relative to the directory the build runs in."""
    import tc32build
    j = tc32build.join
    return dict(name='libzb', archive='libzb.a',
                sources=[j(root, 'src/*.c')],
                includes=[j(root, 'include'), j(deps['libdrv'], 'include'),
                          j(deps['tc32-common'], 'include')],
                public_includes=[j(root, 'include')])


if __name__ == '__main__':
    common = Path(os.environ.get('TC32_COMMON_DIR') or HERE / 'deps' / 'tc32-common')
    libdrv = Path(os.environ.get('LIBDRV_DIR') or HERE / 'deps' / 'libdrv')
    if not (common / 'tools' / 'tc32build.py').exists() or not (libdrv / 'include').exists():
        raise SystemExit('deps/ is empty: run `git submodule update --init`.')
    sys.path.insert(0, str(common / 'tools'))
    import tc32build
    deps = {'tc32-common': tc32build.rel(common, HERE), 'libdrv': tc32build.rel(libdrv, HERE)}
    sys.exit(tc32build.library_main(HERE, library('.', deps), __doc__))
