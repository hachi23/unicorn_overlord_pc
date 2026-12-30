# SPDX-License-Identifier: GPL-2.0-or-later
"""Unattended Linux verification with private logs and disposable game data."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

from tools.native.headless import Game, _stop

ROOT = Path(__file__).resolve().parents[2]
GAPS = [
    'Windows and Android packages, signing, upgrades and Android device thermals',
    'Physical audio, display edges, Deck battery, rumble, Steam Input and suspend',
    'Cross-device saves, full campaign, DLC, endgame and other languages',
]


class Suite:
    def __init__(self, root):
        self.root = root.resolve()
        self.root.mkdir(mode=0o700, parents=True)
        self.rows = []
        self.ok = True
        self.save()

    def save(self, complete=False):
        tmp = self.root / 'summary.json.tmp'
        tmp.write_text(json.dumps(dict(complete=complete, passed=complete and bool(self.rows) and self.ok,
                                       checks=self.rows, unverified=GAPS), indent=2) + '\n')
        tmp.replace(self.root / 'summary.json')

    def record(self, name, status, reason='', *, optional=False, **details):
        if status not in ('PASS', 'FAIL', 'BLOCKED', 'SKIP') or type(optional) is not bool:
            raise ValueError('Invalid verification status or optional flag')
        print(f'{status} {name} {reason}', flush=True)
        self.rows.append(dict(name=name, status=status, reason=reason, optional=optional, **details))
        self.ok &= status == 'PASS' or (optional and status == 'SKIP')
        self.save()
        return status == 'PASS'

    def run(self, name, command, timeout=600, validate=None):
        log = self.root / (name + '.log')
        env = dict(PATH='/usr/bin:/bin', HOME=os.environ['HOME'], TMPDIR='/tmp',
                   PYTHONPATH=str(ROOT), PYTHONUNBUFFERED='1')
        start = time.monotonic()
        status, reason, metrics = 'PASS', '', {}
        launched = False
        try:
            with log.open('xb') as output:
                proc = subprocess.Popen(command, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                                        stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
                launched = True
                try:
                    code = proc.wait(timeout=timeout)
                except BaseException:
                    _stop(proc, grace=8)
                    raise
            if code:
                status, reason = 'FAIL', f'exit {code}'
            elif validate:
                metrics = validate(self.root / name)
        except subprocess.TimeoutExpired:
            status, reason = 'FAIL', f'timeout after {timeout}s'
        except FileNotFoundError as error:
            status, reason = ('FAIL' if launched
                              else 'BLOCKED'), str(error)
        except (OSError, ValueError, KeyError, TypeError) as error:
            status, reason = 'FAIL', str(error)
        except KeyboardInterrupt:
            self.record(name, 'FAIL', 'interrupted', log=log.name)
            raise
        return self.record(name, status, reason, log=log.name, seconds=round(time.monotonic()-start, 2),
                           metrics=metrics)


ROUTE = ('start continue paused stage unit move ordered preview combat win return '
         'stage-after-win system exit confirm').split()


PROGRESSION = ROUTE[:-3] + (
    'unit-2 move-2 target-2 attack-2 ordered-2 preview-2 combat-2 win-2 return-2 stage-after-win-2'
).split() + ROUTE[-3:]


def battle_result(folder, mode='normal'):
    report = json.loads((folder / 'report.json').read_text())
    if not isinstance(report, dict) or report.get('completed') is not True:
        raise ValueError('Game did not exit normally')
    times = report.get('checkpoints')
    route = PROGRESSION if mode == 'progression' else ROUTE
    if not isinstance(times, dict) or list(times) != route:
        raise ValueError('Incomplete or out-of-order battle checkpoints')
    if not all(type(t) in (int, float) and math.isfinite(t) and t >= 0 for t in times.values()):
        raise ValueError('Invalid checkpoint timing')
    if any(times[a] >= times[b] for a, b in zip(route, route[1:])):
        raise ValueError('Non-increasing checkpoint timing')
    log = (folder / 'game.log').read_text(errors='replace')
    if "save data 'SAVEDATA0' mounted at /savedata0 (existing" not in log:
        raise ValueError('Expected a mounted existing autosave')
    if 'Runtime: gamepad connected:' in log:
        raise ValueError('Unexpected host controller in isolated game')
    if mode == 'control' and report.get('fast_forward'):
        raise ValueError('Control run used fast-forward')
    size = [2560, 1080] if mode == 'wide' else [1920, 1080]
    if report.get('resolution') != 'native' or report.get('expected_size') != size:
        raise ValueError('Incorrect render resolution')
    captures = ['paused', 'stage-after-win']
    if mode == 'progression':
        mounts = re.findall(r"save data 'SAVEDATA[0-9]+' mounted at .*", log)
        if mounts != ["save data 'SAVEDATA0' mounted at /savedata0 (existing, read-only)"]:
            raise ValueError('Progression requires a single save load')
        captures.append('stage-after-win-2')
    if not all(report['native_captures'].get(key) == size for key in captures):
        raise ValueError('Unexpected native capture size')
    result = dict(checkpoints=len(times), combat_seconds=times['win'] - times['combat'])
    if mode == 'progression':
        result['second_combat_seconds'] = times['win-2'] - times['combat-2']
    elif mode == 'normal':
        result.update(startup=report['startup_audio'], combat=report['combat_audio'])
        if report['combat_audio']['starved'] or report['combat_audio']['clipped']:
            raise ValueError('Unhealthy combat audio')
    elif mode == 'r2' and report.get('fast_forward') is not True:
        raise ValueError('R2 not confirmed')
    elif mode == 'wide' and (not report['safe_wide'] or report['aspect'] != '21:9'):
        raise ValueError('Missing 32:9 Safe evidence')
    elif mode == 'profile' and (not report['combat_profile']['scene_confirmed']
                                or not report['map_measurement']['scene_confirmed']
                                or len(report['map_measurement']['windows']) != 12):
        raise ValueError('Incomplete profile')
    elif mode == 'soak' and report['selection_cycles']['completed'] != 180:
        raise ValueError('Incomplete selection soak')
    return result


def validate_imports(log):
    summaries = [line for line in log.splitlines() if line.startswith('Imports:')]
    if summaries != ['Imports: 0 missing'] or 'MISSING:' in log:
        raise ValueError('Missing or inconsistent import evidence')
    return 0


def imports(suite, game):
    folder = suite.root / 'imports'
    try:
        with Game(game, None, folder, 120, imports_only=True) as session:
            if session.process.wait(timeout=session.remaining()):
                raise ValueError('Probe failed')
            missing = validate_imports(session.log())
    except FileNotFoundError as error:
        suite.record('imports', 'BLOCKED', str(error))
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        suite.record('imports', 'FAIL', str(error), log='imports/game.log')
    else:
        suite.record('imports', 'PASS', log='imports/game.log', metrics=dict(missing=missing))


def shader_results(path):
    # CUSA36381 01.04 inventory recorded in docs/dev/NATIVE_PERFORMANCE.md.
    lines = path.with_suffix('.log').read_text(errors='replace').splitlines()
    if ('Native: 1728 shaders translated, 0 failed' not in lines
            or '1728 shaders, 0 invalid' not in lines):
        raise ValueError('Missing complete 1,728-shader validation for CUSA36381 01.04')
    return dict(validated=1728)


def python_results(path):
    log = path.with_suffix('.log').read_text(errors='replace')
    count = re.search(r'^Ran (\d+) tests? in ', log, re.M)
    if not count or not int(count[1]) or not log.rstrip().endswith('OK'):
        raise ValueError('Incomplete, skipped or empty Python suite')
    return dict(tests=int(count[1]))


def _fixtures_present(fixtures, progression):
    if not fixtures or not (fixtures / 'savedata/1/CUSA36381/SAVEDATA0/UCSAVEFILE.DATA').is_file():
        return False
    from tools.native.gameplay import REGIONS, PROGRESSION_REGIONS
    refs = fixtures / 'references'
    return (all((refs / f'{name}.png').is_file() for name in REGIONS)
            and (not progression or all((refs / 'progression' / f'{name}.png').is_file()
                                        for name in PROGRESSION_REGIONS)))


def verify(suite, profile, game, fixtures, progression=False):
    python = '/usr/bin/python3'
    check = ['bash', 'tools/native/check.sh']
    if any(path.resolve(strict=False) == ROOT / 'out/vwport' for path in Path('/proc').glob('[0-9]*/exe')
           if path.is_file() and os.access(path, os.R_OK)):
        suite.record('native', 'BLOCKED', 'Development game is running in this checkout')
        return
    built = suite.run('native', ['bash', 'build.sh', '--test'], timeout=1200)
    suite.run('python', [python, '-m', 'unittest', 'discover', '-s', 'tests'], validate=python_results)
    if built:
        suite.run('cpp', check + ['--local-cpp'])
    else:
        suite.record('cpp', 'BLOCKED', 'Native build or tests failed')
    if profile == 'quick':
        suite.record('integration', 'SKIP', 'Quick profile excludes launcher, game and shader integration', optional=True)
        return
    if not game or not (game / 'eboot.bin').is_file():
        suite.record('shaders', 'BLOCKED', 'Missing game executable')
    else:
        suite.run('shaders', check + ['--shaders', str(game / 'eboot.bin')], validate=shader_results)
    if not any(Path('/dev/dri').glob('renderD*')):
        for name in ('imports', 'battle', 'launcher'):
            suite.record(name, 'BLOCKED', 'No DRM render device')
        return
    if built and game and (game / 'eboot.bin').is_file():
        imports(suite, game)
    else:
        suite.record('imports', 'BLOCKED', 'Requires native build and game')
    if not built or not game or not (game / 'eboot.bin').is_file() or not _fixtures_present(fixtures, progression):
        suite.record('battle', 'BLOCKED', 'Requires native build, game, savedata and references')
    else:
        route = [python, '-m', 'tools.native.gameplay', str(game), str(fixtures)]
        runs = [('normal', '--audio-check'), ('control', '--timed-control'), ('r2', '--fast-forward')]
        if progression:
            runs.append(('progression', '--progression'))
        if profile == 'extended':
            runs.extend([('wide', '--aspect', '21:9', '--safe-wide'),
                         ('profile', '--combat-profile', '--measure'),
                         ('soak', '--selection-cycles', '180', '--timeout', '2200')])
        for name, *options in runs:
            suite.run(name, route + [str(suite.root / name), '--resolution', 'native', *options],
                      timeout=2250 if name == 'soak' else 270,
                      validate=lambda directory: battle_result(directory, name))
        metrics = {r['name']: r['metrics'] for r in suite.rows
                   if r['name'] in ('control', 'r2') and r['status'] == 'PASS'}
        if len(metrics) == 2:
            ratio = metrics['r2']['combat_seconds'] / metrics['control']['combat_seconds']
            suite.record('comparison', 'PASS' if ratio <= .8 else 'FAIL',
                         f'R2 duration was {ratio:.1%} of control')
        else:
            suite.record('comparison', 'BLOCKED', 'Both combat runs must pass')
    suite.run('launcher', [python, '-m', 'tools.native.launcher_smoke', str(suite.root / 'launcher')],
              timeout=90)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('results', type=Path)
    parser.add_argument('--profile', choices=('quick', 'full', 'extended'), default='full')
    parser.add_argument('--game', type=Path)
    parser.add_argument('--fixtures', type=Path)
    parser.add_argument('--progression', action='store_true', help='Add the two-encounter replay.')
    args = parser.parse_args()
    if args.progression and args.profile == 'quick':
        parser.error('--progression requires full or extended verification')
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    suite = Suite(args.results)
    verify(suite, args.profile, args.game and args.game.resolve(), args.fixtures and args.fixtures.resolve(),
           progression=args.progression)
    suite.save(complete=True)
    return 0 if suite.ok else 1


if __name__ == '__main__':
    sys.exit(main())
