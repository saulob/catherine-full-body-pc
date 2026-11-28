"""Per-title facts for the games this port knows, keyed by TITLE_ID in sce_sys/param.sfo.

A version's layers are its packages, the base first and then the updates applied over it; the
last layer's param.sfo is the finished game's. launcher/game_profile.cpp mirrors these values,
and tests/game_tests.cpp checks that the two agree.
"""
from pathlib import Path

from ps4_module import parse_sfo

DATA_FILES = ('data/Base.cpk', 'data/Model.cpk', 'data/Patch.cpk', 'data/Puzzle.cpk', 'data/Shader.cpk',
              'data/keyfree.cpk')
BASE_LAYER = {'app_ver': '01.00', 'sfo_version': '01.00', 'update': False}
COMMON = {
    'entry': 'eboot.bin',
    'extra_executables': (),
    # Linked after the eboot in this order (libc.prx needs libSceFios2.prx).
    'modules': ('libc.prx', 'libSceFios2.prx'),
    # What the loader needs; the game data (data/) is only unpacked with --scope full.
    'core_patterns': ('eboot.bin', 'sce_module/*', 'sce_sys/*', '*.plt'),
}

PROFILES = {
    'CUSA14836': dict(COMMON, **{
        'name': 'Catherine: Full Body',
        'region': 'USA',
        'content_id': 'UP2611-CUSA14836_00-CATHERINEFBUS009',
        'versions': {
            '1.00': {
                'layers': (BASE_LAYER,),
                'eboot_sha256': '715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d',
                'folder': 'CUSA14836-1.00', 'extra_files': (), 'data_files': DATA_FILES,
            },
        },
    }),
    'CUSA15036': dict(COMMON, **{
        'name': 'Catherine: Full Body',
        'region': 'Europe',
        'content_id': 'EP0177-CUSA15036_00-CATHERINEFBEU009',
        'versions': {
            '1.00': {
                'layers': (BASE_LAYER,),
                'eboot_sha256': 'c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942',
                'folder': 'CUSA15036-1.00', 'extra_files': (), 'data_files': DATA_FILES,
            },
            # The SDK 5.05 backport: the 1.00 code with older SDK version stamps, not a gameplay update.
            '1.01': {
                'layers': (BASE_LAYER, {'app_ver': '01.01', 'sfo_version': '01.00', 'update': True}),
                'eboot_sha256': '77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0',
                'folder': 'CUSA15036-1.01', 'extra_files': ('sce_discmap_patch.plt',), 'data_files': DATA_FILES,
                'backport': True,
            },
        },
    }),
}


def title_id(game):
    """TITLE_ID of a game folder, or None."""
    try:
        return parse_sfo((Path(game) / 'sce_sys' / 'param.sfo').read_bytes()).get('TITLE_ID')
    except (OSError, ValueError, KeyError):
        return None


def profile(game_or_title):
    """The profile for a TITLE_ID or a game folder, or None for an unknown title."""
    key = str(game_or_title)
    if key not in PROFILES:
        key = title_id(game_or_title) or ''
    return PROFILES.get(key)


def finished_layer(build):
    """The layer whose param.sfo the installed game has."""
    return build['layers'][-1]


def layer_identity(title, layer):
    """(TITLE_ID, APP_VER, VERSION, is an update) of the package a layer is."""
    return title, layer['app_ver'], layer['sfo_version'], layer['update']


def package_identity(info):
    """The identity of a package, as layer_identity() names it, or None when it is not a package of a supported title."""
    sfo = info['param_sfo']
    found = PROFILES.get(sfo.get('TITLE_ID', ''))
    if not found or sfo.get('CONTENT_ID') != found['content_id']:
        return None
    return sfo['TITLE_ID'], sfo.get('APP_VER'), sfo.get('VERSION'), sfo.get('CATEGORY') == 'gp'


def finishing_version(title, identity):
    """The version of `title` whose finished game is the package with this identity, or None."""
    for version, build in PROFILES[title]['versions'].items():
        if layer_identity(title, finished_layer(build)) == identity:
            return version
    return None


def version_of(game):
    """The profile version whose finished param.sfo matches the game folder, or None."""
    try:
        sfo = parse_sfo((Path(game) / 'sce_sys' / 'param.sfo').read_bytes())
    except (OSError, ValueError):
        return None
    found = PROFILES.get(sfo.get('TITLE_ID', ''))
    if not found:
        return None
    return next((v for v, build in found['versions'].items()
                 if (finished_layer(build)['app_ver'], finished_layer(build)['sfo_version'])
                 == (sfo.get('APP_VER'), sfo.get('VERSION'))), None)


def package_layer(info):
    """(TITLE_ID, profile version, layer index) of the package of a supported build's finished game, or None.

    `info` is what scripts/pkg_info.py reads. The index is the package's place in the build's layers.
    """
    identity = package_identity(info)
    if identity is None:
        return None
    version = finishing_version(identity[0], identity)
    if version is None:
        return None
    return identity[0], version, len(PROFILES[identity[0]]['versions'][version]['layers']) - 1
