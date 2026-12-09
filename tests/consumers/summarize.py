"""Combine static and runtime consumer reports into summary.md and an exit code.

A runtime view that passes with the baseline release and fails with the candidate, or a static
failure the baseline contract does not have, is a REGRESSION. Without a baseline every failure
counts. --selftest asserts the fixture mod's known outcomes instead.

Usage: python -I tests/consumers/summarize.py <run folder> [--selftest]
"""
import argparse
import json
import sys
from pathlib import Path


def load(path):
    return json.loads(path.read_text(encoding='utf-8')) if path.is_file() else None


def view_ok(view):
    return bool(view and view.get('loaded') and not view.get('exceptions') and not view.get('fatal'))


def owner(view_id, static):
    for mod in static['mods']:
        if view_id in mod['uses']['modern_views'] + mod['uses']['legacy_views']:
            return mod['mod']
    return '?'


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    parser = argparse.ArgumentParser()
    parser.add_argument('run', type=Path)
    parser.add_argument('--selftest', action='store_true')
    args = parser.parse_args()
    static = load(args.run / 'static.json')
    runtime = load(args.run / 'runtime.json')
    baseline = load(args.run / 'runtime-baseline.json')
    before = {v['id']: v for v in (baseline or {}).get('views', [])}
    problems, lines = [], [f'# OSF UI consumer compatibility: {args.run.name}', '']

    lines += ['| Mod | Nexus | OSF UI integration | Static | Runtime views |', '|---|---|---|---|---|']
    runtime_by_mod = {}
    for view in (runtime or {}).get('views', []):
        runtime_by_mod.setdefault(owner(view['id'], static), []).append(view)
    for mod in static['mods']:
        uses = mod['uses']
        parts = [f'{len(uses["modern_views"])} view(s)' if uses['modern_views'] else '',
                 f'{len(uses["legacy_views"])} 1.x view(s)' if uses['legacy_views'] else '',
                 '1.x settings' if uses['legacy_settings'] else '',
                 f'Papyrus ({len(uses["papyrus_natives"])} natives)' if uses['papyrus_natives'] else '',
                 ', '.join(e for p in uses['plugins'] for e in p['entry_points'] if e.startswith('OSFUI_'))]
        fails = [f for f in mod['findings'] if f['severity'] == 'fail']
        regressions = [f for f in fails if f.get('regression', not static.get('baseline'))]
        nexus = mod.get('nexus') or {}
        cells = []
        for view in runtime_by_mod.get(mod['mod'], []):
            ok, was = view_ok(view), before.get(view['id'])
            label = 'ok' if ok else ('FAIL (also on baseline)' if was is not None and not view_ok(was) else
                                     'FAIL' if was is None else 'REGRESSION')
            cells.append(f'{view["id"]}: {label}')
            if not ok and label != 'FAIL (also on baseline)':
                problems.append(f'{view["id"]}: {label}: ' + '; '.join(
                    view.get('exceptions', [])[:2] or [str(view.get('fatal') or view.get('load_failure') or 'did not load')]))
        for item in regressions:
            problems.append(f'{mod["mod"]}: {item["check"]}: {item["detail"]}')
        lines.append(f'| {mod["mod"]} | {nexus.get("nexusId", "")} {nexus.get("version", "")} | '
                     f'{", ".join(p for p in parts if p) or "none found"} | '
                     f'{"FAIL" if fails else "ok"}{f" ({len(regressions)} new)" if regressions and static.get("baseline") else ""} | '
                     f'{"<br>".join(cells) or "-"} |')
    for rejected in (runtime or {}).get('rejected', []):
        problems.append(f'{rejected["id"]}: manifest {rejected["reason"]} by discovery ({rejected["path"]})')
    for settings in (runtime or {}).get('settings', []):
        if not settings['ok']:
            problems.append(f'settings {settings["file"]}: {settings["error"]}')

    deep = args.run / 'deep.log'
    if deep.is_file():
        text = deep.read_text(encoding='utf-8', errors='replace')
        failed = [line for line in text.splitlines() if line.startswith('not ok')]
        problems += [f'deep consumer test {line[7:]}' for line in failed]
        lines += ['', f'Deep consumer tests (AISS / Stock Exchange page code): {"FAIL" if failed else "ok"}; see deep.log.']
    coverage = static['coverage']
    lines += ['', f'Nexus dependents provided: {len(coverage["tested"])} of '
              f'{len(coverage["tested"]) + len(coverage["missing"])}.']
    if coverage['missing']:
        lines.append('Not provided: ' + ', '.join(f'{m["name"]} ({m["nexusId"]})' for m in coverage['missing']) + '.')
    if not runtime:
        lines.append('Runtime checks were skipped.')
    elif baseline is None:
        lines.append('No baseline runtime: every runtime failure counts.')
    lines += ['', '## Problems' if problems else '## No problems found', ''] + [f'- {p}' for p in problems]
    (args.run / 'summary.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('\n'.join(lines))

    if args.selftest:
        views = {v['id']: v for v in runtime['views']}
        mod = next(m for m in static['mods'] if m['mod'] == 'Harness Selftest')
        checks = {
            'good modern view passes': view_ok(views.get('harness.selftest/ok')),
            'good 1.x view passes': view_ok(views.get('harness.legacy/ok')),
            'throwing view fails': not view_ok(views.get('harness.selftest/broken')),
            'bad manifest is rejected': any(r['id'] == 'harness.selftest/badmanifest' for r in runtime['rejected']),
            'removed page member is flagged': any(f['check'] == 'web-api' and 'removedInFuture' in f['detail']
                                                  for f in mod['findings']),
            '1.x settings translate': all(s['ok'] for s in runtime['settings']),
            'good pages greet the bridge': views['harness.selftest/ok']['greeted'] and views['harness.legacy/ok']['greeted'],
        }
        for name, passed in checks.items():
            print(f'{"ok  " if passed else "FAIL"} self-test: {name}')
        return 0 if all(checks.values()) else 1
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
