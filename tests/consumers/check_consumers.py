"""Static compatibility checks for mods that depend on OSF UI.

Reads each extracted mod under --mods (one folder per mod) and compares what it uses with
the contract of an OSF UI source tree: Papyrus natives and callbacks, page API members,
plugin ABI entry points and versions, view/settings layout, and files OSF UI owns.
Never loads or runs consumer code. With --baseline-src, also checks the previous release
and labels findings that the candidate introduces as regressions.

Run with python -I. Usage:
  python -I tests/consumers/check_consumers.py --mods build/consumers/mods --report out.json
      [--src .] [--baseline-src build/consumers/baseline-src] [--dll path/to/OSFUI.dll]
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pex  # noqa: E402

HERE = Path(__file__).resolve().parent

# Callback shapes OSF UI dispatches into consumer scripts. Mirrors PapyrusAdapter.cpp Dispatch()
# (legacy, arrayArgs defaults to true) and PapyrusApi.cpp MakeSendArgs/MakeRequestArgs (modern).
# Papyrus drops a call whose arity or types differ, so a mismatch silently breaks the consumer.
CALLBACKS = {
    'listenforviewactions': ('OnOSFUIViewAction', ['string', 'string[]']),
    'listenforviewrequests': ('OnOSFUIViewRequest', ['string', 'string[]', 'string']),
    'registerforviewactions': (None, ['string', 'string']),
    'registerforviewactionsargs': (None, ['string', 'string[]']),
    'registerforhotkey': (None, ['string', 'string']),
    'registersend': ('OnOSFUISend', ['string', 'var[]', 'string']),
    'registerrequest': ('OnOSFUIRequest', ['string', 'var[]', 'string', 'string']),
}
STATIC_SUFFIX = 'static'

PATTERNS = {
    'modern_view': re.compile(r'(?:^|/)sfse/plugins/osf/ui/views/([^/]+)/([^/]+)/manifest\.json$'),
    'legacy_view': re.compile(r'(?:^|/)sfse/plugins/osfui/views/([^/]+)/([^/]+)/manifest\.json$'),
    'legacy_settings': re.compile(r'(?:^|/)sfse/plugins/osfui/settings/([^/]+)\.json$'),
    'osf_settings_schema': re.compile(r'(?:^|/)sfse/plugins/osf/settings/schemas/([^/]+)\.json$'),
}
OWNED = [  # (pattern, severity, why)
    (re.compile(r'(?:^|/)scripts/osfui\.pex$'), 'fail', 'replaces OSF UI\'s compiled Papyrus API'),
    (re.compile(r'(?:^|/)sfse/plugins/osfui\.dll$'), 'fail', 'replaces the OSF UI plugin'),
    (re.compile(r'(?:^|/)sfse/plugins/osf/ui/bin/'), 'fail', 'replaces OSF UI browser binaries'),
    (re.compile(r'(?:^|/)sfse/plugins/osf/settings/schemas/osfui\.json$'), 'fail', 'replaces OSF UI\'s settings schema'),
    (re.compile(r'(?:^|/)scripts/source/(?:user/)?osfui\.psc$'), 'warn', 'ships its own OSFUI.psc (compile-time only, may be stale)'),
    (re.compile(r'(?:^|/)sfse/plugins/osf/ui/views/shared/'), 'warn', 'overrides OSF UI\'s shared page helpers'),
    (re.compile(r'(?:^|/)sfse/plugins/osfui/views/shared/'), 'warn', 'overrides the 1.x shared helper (the host serves its own copy)'),
]
JS_MEMBER = re.compile(r'''(?<![\w$./'"`])'''
                       r'(?:window\.)?osfui\s*(?:\?\.|\.)\s*([A-Za-z_$][\w$]*)(?:\s*(?:\?\.|\.)\s*([A-Za-z_$][\w$]*))?')
ABI_IMPORTS = ['OSFUI_RequestAPI', 'OSFUI_RequestBridge', 'OSFUI_RequestSurfaces', 'OSFSettings_RequestAPI']


class Contract:
    """What one OSF UI source tree offers consumers."""

    def __init__(self, src):
        self.src = Path(src)
        text = (self.src / 'data/Scripts/Source/OSFUI.psc').read_text(encoding='utf-8', errors='replace')
        self.natives = {}
        pattern = r'^\s*(?:(\w+(?:\[\])?)\s+)?Function\s+(\w+)\(([^)]*)\)\s+Global\s+Native\b'
        for match in re.finditer(pattern, text, re.I | re.M):
            params = []
            for part in [p.strip() for p in match.group(3).split(',') if p.strip()]:
                kind = part.split()[0].lower()
                params.append((kind, '=' in part))
            self.natives[match.group(2).lower()] = ((match.group(1) or 'none').lower(), params, match.group(2))
        node = subprocess.run(['node', str(HERE / 'api_surface.cjs'), str(self.src)], capture_output=True,
                              text=True, timeout=60)
        if node.returncode:
            raise RuntimeError(f'api_surface.cjs failed for {self.src}: {node.stderr}')
        self.surface = {k: set(v) for k, v in json.loads(node.stdout).items()}


def finding(out, severity, check, detail, key=None):
    if any(f['detail'] == detail for f in out):
        return
    out.append({'severity': severity, 'check': check, 'detail': detail, 'key': key or f'{check}:{detail}'})


def data_relative(path, root):
    rel = path.relative_to(root).as_posix()
    low = rel.lower()
    # Strip archive wrappers and FOMOD option folders down to the Data-relative path.
    match = re.search(r'(?:^|/)((?:sfse|scripts|interface|textures|meshes|sound)/.*|[^/]+\.(?:esm|esp|esl|ba2))$', low)
    return (match.group(1) if match else low), rel


def inventory(mod):
    files = [p for p in mod.rglob('*') if p.is_file()]
    inv = {'files': len(files), 'modern_views': [], 'legacy_views': [], 'legacy_settings': [], 'osf_settings_schemas': [],
           'pex': [], 'dlls': [], 'web': [], 'owned': [], 'fomod': any(p.name.lower() == 'moduleconfig.xml' for p in files)}
    for path in files:
        low, rel = data_relative(path, mod)
        for kind, pattern in PATTERNS.items():
            match = pattern.search(low)
            if match and '/values/' not in low:
                key = {'modern_view': 'modern_views', 'legacy_view': 'legacy_views',
                       'legacy_settings': 'legacy_settings', 'osf_settings_schema': 'osf_settings_schemas'}[kind]
                inv[key].append({'path': rel, 'id': '/'.join(match.groups())})
        for pattern, severity, why in OWNED:
            if pattern.search(low):
                inv['owned'].append((rel, severity, why))
        if low.endswith('.pex'):
            inv['pex'].append(path)
        elif re.search(r'(?:^|/)sfse/plugins/[^/]+\.dll$', low):
            inv['dlls'].append(path)
        elif re.search(r'(?:^|/)sfse/plugins/osf(?:/ui|ui)/views/', low) and low.endswith(('.js', '.mjs', '.html', '.htm')):
            inv['web'].append(path)
    return inv


def check_papyrus(inv, contract, out):
    scripts, used = {}, []
    for path in inv['pex']:
        try:
            for script in pex.read(path):
                scripts[script.name.lower()] = script
        except pex.PexError as error:
            finding(out, 'warn', 'papyrus-parse', f'{path.name}: {error}')
    for script in scripts.values():
        for call in script.calls:
            if call.script.lower() != 'osfui':
                continue
            name = call.function.lower()
            used.append(call.function)
            native = contract.natives.get(name)
            if not native:
                # A script that also asks OSF UI for its version may only make the call on 1.x.
                gated = any(c.script.lower() == 'osfui' and c.function.lower() == 'getversion' for c in script.calls)
                finding(out, 'warn' if gated else 'fail', 'papyrus-native',
                        f'{call.caller} calls OSFUI.{call.function}, which OSF UI no longer declares'
                        + (' (the script checks OSFUI.GetVersion(), so the call may be 1.x-only)' if gated else ''),
                        f'papyrus-native:{name}')
                continue
            params = native[1]
            required = sum(1 for _, optional in params if not optional)
            if not required <= len(call.args) <= len(params):
                finding(out, 'fail', 'papyrus-arity',
                        f'{call.caller} passes {len(call.args)} args to OSFUI.{native[2]} (expects {required}-{len(params)})',
                        f'papyrus-arity:{name}:{len(call.args)}')
            check_callback(script, scripts, call, name, out)
    return sorted(set(used))


def check_callback(script, scripts, call, name, out):
    static = name.endswith(STATIC_SUFFIX) and name[:-len(STATIC_SUFFIX)] in CALLBACKS
    base = name[:-len(STATIC_SUFFIX)] if static else name
    if base not in CALLBACKS:
        return
    fixed, expected = CALLBACKS[base]
    receiver = script
    if static:
        kind, value = call.args[0] if call.args else ('none', None)
        if kind != 'string':
            return  # computed script name; cannot resolve statically
        receiver = scripts.get(value.lower())
        if receiver is None:
            finding(out, 'info', 'papyrus-callback', f'{call.caller}: receiver script {value} is not in this mod; not checked')
            return
    certain = True
    if not static and call.args:
        kind, value = call.args[0]
        if kind != 'identifier':
            return
        if value.lower() != 'self':
            # `self as ScriptObject` compiles to a ::temp; another object in a temp is possible but rare.
            if not value.startswith('::temp'):
                return  # receiver is a property or variable; its script type is not known statically
            certain = False
    fn = fixed
    if fn is None:
        kind, value = call.args[1] if len(call.args) > 1 else ('none', None)
        if kind != 'string':
            return
        fn = value
    signature, owner = None, receiver
    while owner is not None and signature is None:
        signature = owner.functions.get(fn.lower())
        if signature is None:
            owner = scripts.get(owner.parent.lower()) if owner.parent else None
    if signature is None:
        # Vanilla parents cannot define OSF UI callbacks, so a missing one is a break.
        finding(out, 'fail' if certain else 'warn', 'papyrus-callback', f'{receiver.name} registers via OSFUI.{call.function} but defines no {fn}() '
                f'(OSF UI calls {fn}({", ".join(expected)}))', f'papyrus-callback:{receiver.name}:{fn}')
        return
    actual = [kind.lower() for _, kind in signature[1]]
    if actual != expected:
        finding(out, 'fail', 'papyrus-callback',
                f'{owner.name}.{fn}({", ".join(actual)}) does not match what OSF UI dispatches ({", ".join(expected)})',
                f'papyrus-callback:{owner.name}:{fn}')


FILE_SUFFIXES = {'js', 'mjs', 'css', 'json', 'html', 'dll', 'pex', 'psc'}


def in_view(path, mod):
    for folder in path.parents:
        if (folder / 'manifest.json').is_file():
            return True
        if folder == mod or folder.name.lower() == 'views':
            return False
    return False


def check_web(inv, mod, contract, out):
    used = {}
    bundled = [p for p in inv['web'] if p.name.lower() == 'osfui.js' and '/shared/' not in p.as_posix().lower()]
    for path in inv['web']:
        if path in bundled:
            continue
        text = path.read_text(encoding='utf-8', errors='replace')
        if path.suffix.lower() in ('.html', '.htm'):
            text = re.sub(r'''(?:src|href)\s*=\s*("[^"]*"|'[^']*')''', '', text, flags=re.I)  # asset URLs, not members
        legacy = '/sfse/plugins/osfui/views/' in path.as_posix().lower()
        if not in_view(path, mod):
            continue  # not under a manifest, so OSF UI never loads it
        for match in JS_MEMBER.finditer(text):
            first, second = match.groups()
            if first.lower() in FILE_SUFFIXES:
                continue  # a file name (osfui.js), not a member
            member = 'osfui.' + first
            surface = contract.surface['legacy' if legacy else 'modern']
            # A child is checked only under a namespace object (osfui.data.on), not under a function.
            namespace = any(s.startswith(member + '.') for s in surface)
            name = f'{member}.{second}' if second and namespace else member
            used.setdefault(name, set()).add(path.relative_to(mod).as_posix())
            if name not in surface and not bundled:
                finding(out, 'fail', 'web-api', f'{path.relative_to(mod).as_posix()} uses {name}, which the '
                        f'{"1.x compatibility" if legacy else "page"} API does not provide', f'web-api:{name}')
    if bundled:
        finding(out, 'info', 'web-helper', 'bundles its own osfui.js helper: page members come from that copy; '
                'only the injected transport is OSF UI\'s', 'web-helper')
    return {k: sorted(v) for k, v in sorted(used.items())}


def scan_dll(path):
    data = path.read_bytes()
    names = [name for name in ABI_IMPORTS if name.encode() in data]
    imports_osfui = b'OSFUI.dll' in data or 'OSFUI.dll'.encode('utf-16le') in data
    # mov ecx, imm32 with a plausible ABI version; heuristic, reported as candidates only.
    versions = sorted({int.from_bytes(m.group(1), 'little') for m in re.finditer(rb'\xB9(.{2}[\x01\x02]\x00)', data, re.S)
                       if int.from_bytes(m.group(1), 'little') & 0xFFFF <= 0x0F})
    return names, imports_osfui, versions


def check_dlls(inv, out, dll_support):
    result = []
    for path in inv['dlls']:
        names, imports_osfui, versions = scan_dll(path)
        if not names and not imports_osfui:
            continue
        uses = [n for n in names if n.startswith('OSFUI_')]
        if not uses:
            versions = []  # OSF Settings only: its versions are not OSF UI's
        entry = {'dll': path.name, 'entry_points': names, 'versions_heuristic': [f'{v >> 16}.{v & 0xFFFF}' for v in versions]}
        result.append(entry)
        if 'OSFUI_RequestBridge' in uses:
            finding(out, 'info', 'abi', f'{path.name} uses the 1.x bridge (OSFUI_RequestBridge)')
        if 'OSFUI_RequestAPI' in uses:
            finding(out, 'info', 'abi', f'{path.name} uses the 2.x API (OSFUI_RequestAPI)')
        if dll_support is None:
            continue
        for name in uses:
            if name not in dll_support['exports']:
                finding(out, 'fail', 'abi', f'{path.name} looks up {name}, which the candidate OSFUI.dll does not export',
                        f'abi-export:{name}')
        majors = {'OSFUI_RequestBridge': 1, 'OSFUI_RequestAPI': 2}
        for version in versions:
            major = version >> 16
            entry_name = next((n for n, m in majors.items() if m == major and n in uses), None)
            if entry_name and f'{version:#x}' not in dll_support['served'].get(entry_name, []):
                finding(out, 'warn', 'abi', f'{path.name} may request {entry_name} {major}.{version & 0xFFFF}, which the '
                        'candidate does not serve (heuristic: confirm in a disassembler)', f'abi-version:{version:#x}')
    return result


DLL_PROBE = r'''
import ctypes, json, sys
dll = ctypes.WinDLL(sys.argv[1])
out = {"exports": [], "served": {}}
for name, versions in (("OSFUI_RequestBridge", range(0x10000, 0x10010)), ("OSFUI_RequestAPI", range(0x20000, 0x20010))):
    if not hasattr(dll, name):
        continue
    out["exports"].append(name)
    fn = getattr(dll, name)
    if name == "OSFUI_RequestAPI":
        fn.argtypes = [ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32)]
        call = lambda v: fn(v, ctypes.byref(ctypes.c_uint32()))
    else:
        fn.argtypes = [ctypes.c_uint32]
        call = fn
    fn.restype = ctypes.c_void_p
    out["served"][name] = [hex(v) for v in versions if call(v)]
for name in ("OSFUI_RequestSurfaces",):
    if hasattr(dll, name):
        out["exports"].append(name)
print("@@" + json.dumps(out))
'''


def probe_candidate_dll(path):
    """Ask our own OSFUI.dll (never a consumer's) which entry points and versions it serves."""
    child = subprocess.run([sys.executable, '-I', '-c', DLL_PROBE, str(Path(path).resolve())], capture_output=True,
                           text=True, timeout=30)
    if child.returncode:
        raise RuntimeError(f'candidate DLL probe failed: {child.stderr.strip()}')
    # The DLL logs refused versions to stdout; the result is the marked line.
    return json.loads(next(line[2:] for line in reversed(child.stdout.splitlines()) if line.startswith('@@')))


def check_mod(mod, contract, dll_support):
    inv = inventory(mod)
    out = []
    for rel, severity, why in inv['owned']:
        finding(out, severity, 'owned-file', f'ships {rel}: {why}', f'owned-file:{rel.lower()}')
    for view in inv['modern_views'] + inv['legacy_views']:
        try:
            json.loads((mod / view['path']).read_text(encoding='utf-8-sig'))
        except (ValueError, OSError) as error:
            finding(out, 'fail', 'manifest-json', f'{view["path"]}: {error}')
    for item in inv['legacy_settings'] + inv['osf_settings_schemas']:
        try:
            json.loads((mod / item['path']).read_text(encoding='utf-8-sig'))
        except (ValueError, OSError) as error:
            finding(out, 'fail', 'settings-json', f'{item["path"]}: {error}')
    papyrus = check_papyrus(inv, contract, out)
    web = check_web(inv, mod, contract, out)
    dlls = check_dlls(inv, out, dll_support)
    if inv['fomod']:
        finding(out, 'info', 'layout', 'FOMOD installer: every option folder was scanned')
    uses = {
        'modern_views': [v['id'] for v in inv['modern_views']],
        'legacy_views': [v['id'] for v in inv['legacy_views']],
        'legacy_settings': [v['id'] for v in inv['legacy_settings']],
        'osf_settings_schemas': [v['id'] for v in inv['osf_settings_schemas']],
        'papyrus_natives': papyrus, 'web_members': web, 'plugins': dlls,
    }
    calls_osfui = any(e.startswith('OSFUI_') for p in dlls for e in p['entry_points'])
    if not calls_osfui and not any(uses[k] for k in ('modern_views', 'legacy_views', 'legacy_settings', 'papyrus_natives')):
        finding(out, 'warn', 'coverage', 'no OSF UI integration found (wrong archive, optional file, or soft dependency?)')
    # Folder holding SFSE/ and Scripts/ (archives may wrap it in Data/ or an option folder).
    roots = [rel[:len(rel) - len(low)] for low, rel in (data_relative(p, mod) for p in
             [mod / v['path'] for v in inv['modern_views'] + inv['legacy_views'] + inv['legacy_settings']] + inv['pex'])]
    return {'mod': mod.name, 'root': str(mod / roots[0]) if roots else str(mod), 'uses': uses, 'findings': out}


def match_inventory(mod, inventory):
    """Nexus id of an extracted mod: MO2 meta.ini, then the Nexus archive name, then the mod name."""
    meta = mod / 'meta.ini'
    if meta.is_file():
        found = re.search(r'^modid=(\d+)', meta.read_text(encoding='utf-8', errors='replace'), re.I | re.M)
        if found and int(found.group(1)) in inventory:
            return int(found.group(1))
    for number in re.findall(r'(?<!\d)(\d{4,6})(?!\d)', mod.name):
        if int(number) in inventory:
            return int(number)
    for mod_id, entry in inventory.items():
        if entry['name'].lower() == mod.name.lower():
            return mod_id
    return None


STAGED = re.compile(r'^sfse/plugins/(?:osf/ui/views/|osfui/views/|osfui/settings/[^/]+\.json$)')


def stage(mods, target, shared_from):
    """Merge every mod's view and 1.x settings trees into one Data folder, MO2-style (later folders win)."""
    import shutil
    conflicts, owners = [], {}
    for mod in mods:
        for path in sorted(p for p in mod.rglob('*') if p.is_file()):
            low, _ = data_relative(path, mod)
            if not STAGED.search(low) or '/views/shared/' in low:
                continue
            rel = path.relative_to(mod).as_posix()
            rel = rel[len(rel) - len(low):]  # keep the mod's own casing for the Data-relative part
            if low in owners and owners[low] != mod.name:
                conflicts.append({'file': rel, 'mods': [owners[low], mod.name]})
            owners[low] = mod.name
            destination = target / rel
            destination.parent.mkdir(parents=True, exist_ok=True)
            if destination.exists():
                destination.unlink()
            try:
                os.link(path, destination)  # large archives (Starcade) exhaust copy2 resources
            except OSError:
                shutil.copy2(path, destination)
    for shared in ('SFSE/Plugins/OSF/UI/views/shared', 'SFSE/Plugins/OSFUI/views/shared'):
        if (Path(shared_from) / shared).is_dir():
            shutil.copytree(Path(shared_from) / shared, target / shared, dirs_exist_ok=True)
    return conflicts


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--mods', type=Path, required=True, help='folder with one extracted mod per subfolder')
    parser.add_argument('--src', type=Path, default=HERE.parents[1], help='candidate OSF UI source tree')
    parser.add_argument('--baseline-src', type=Path, help='previous release source tree (git archive of its tag)')
    parser.add_argument('--dll', type=Path, help='candidate OSFUI.dll to probe for served ABI versions')
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--inventory', type=Path, default=HERE / 'consumers.json')
    parser.add_argument('--stage', type=Path, help='also merge view/settings trees into this new Data folder')
    parser.add_argument('--shared-from', type=Path, help='OSF UI Data folder whose shared page helpers are staged')
    parser.add_argument('--stage-only', action='store_true', help='only stage (for a second OSF UI build)')
    args = parser.parse_args()
    if args.stage_only:
        if args.stage.exists():
            raise SystemExit(f'{args.stage} exists; use a new folder')
        report = json.loads(args.report.read_text(encoding='utf-8'))
        mods = [args.mods / m['mod'] for m in report['mods']]  # the order the full run used
        stage(mods, args.stage, args.shared_from)
        return 0

    candidate = Contract(args.src)
    baseline = Contract(args.baseline_src) if args.baseline_src else None
    dll_support = probe_candidate_dll(args.dll) if args.dll else None
    inventory = {m['nexusId']: m for m in json.loads(args.inventory.read_text(encoding='utf-8'))['mods']}
    ids = {p: match_inventory(p, inventory) for p in args.mods.iterdir() if p.is_dir()}
    # Translations and add-ons stage after their base mod so their files win, as a mod manager orders them.
    mods = sorted(ids, key=lambda p: (bool(ids[p] and inventory[ids[p]].get('patchFor')), p.name.lower()))
    provided = {i for i in ids.values() if i}
    report = {'candidate': str(args.src), 'baseline': str(args.baseline_src or ''), 'dll': dll_support, 'mods': [],
              'coverage': {
                  'tested': sorted(provided),
                  'missing': [{'nexusId': k, 'name': v['name']} for k, v in sorted(inventory.items())
                              if k not in provided and not v.get('unavailable')],
                  'unmatched_folders': sorted(p.name for p, i in ids.items() if not i)}}
    if baseline:
        report['contract_diff'] = {
            'papyrus_removed': sorted(baseline.natives[n][2] for n in set(baseline.natives) - set(candidate.natives)),
            'papyrus_added': sorted(candidate.natives[n][2] for n in set(candidate.natives) - set(baseline.natives)),
            'papyrus_changed': sorted(candidate.natives[n][2] for n in set(candidate.natives) & set(baseline.natives)
                                      if candidate.natives[n][:2] != baseline.natives[n][:2]),
            'web_removed': {k: sorted(baseline.surface[k] - candidate.surface[k]) for k in candidate.surface},
        }
    failed = 0
    for mod in mods:
        result = check_mod(mod, candidate, dll_support)
        result['nexus'] = inventory.get(ids[mod])
        if baseline:
            before = {f['key'] for f in check_mod(mod, baseline, dll_support)['findings'] if f['severity'] == 'fail'}
            for item in result['findings']:
                item['regression'] = item['severity'] == 'fail' and item['key'] not in before
        report['mods'].append(result)
        fails = [f for f in result['findings'] if f['severity'] == 'fail']
        failed += bool(fails)
        marks = {'fail': 'FAIL', 'warn': 'warn', 'info': 'info'}
        print(f'{"FAIL" if fails else "ok  "}  {mod.name}')
        for item in result['findings']:
            tag = 'REGRESSION' if item.get('regression') else marks[item['severity']]
            print(f'      {tag:10} {item["check"]}: {item["detail"]}')
    if args.stage:
        if args.stage.exists():
            raise SystemExit(f'{args.stage} exists; use a new folder')
        report['stage'] = {'data': str(args.stage), 'conflicts': stage(mods, args.stage, args.shared_from or args.src)}
        for conflict in report['stage']['conflicts']:
            print(f'      warn       stage: {conflict["file"]} is shipped by {" and ".join(conflict["mods"])}')
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(report, indent=1, default=str), encoding='utf-8')
    coverage = report['coverage']
    print(f'\n{len(mods) - failed}/{len(mods)} mods passed static checks; report: {args.report}')
    print(f'Inventory coverage: {len(coverage["tested"])} of {len(coverage["tested"]) + len(coverage["missing"])} '
          'available Nexus dependents provided')
    for item in coverage['missing']:
        print(f'  not provided: {item["nexusId"]} {item["name"]}')
    for name in coverage['unmatched_folders']:
        print(f'  not in inventory (tested anyway): {name}')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
