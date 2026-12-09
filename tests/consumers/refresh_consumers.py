"""Refresh consumers.json from Nexus and print what changed since the last refresh.

Queries the public Nexus GraphQL API (no account needed) for mods that list OSF UI as a
requirement, plus the current version of every mod already in the inventory. Nexus's mod page
widget shows some dependents the API omits (and vice versa), so entries are only ever added
here; check https://www.nexusmods.com/starfield/mods/17711 ("Mods using this mod") by hand
and add page-only entries with "listedBy": ["page"].

Usage: python -I tests/consumers/refresh_consumers.py [--write]
"""
import argparse
import datetime
import json
import sys
import urllib.request
from pathlib import Path

ENDPOINT = 'https://api-router.nexusmods.com/graphql'
GAME_ID, OSFUI_ID = '4187', '17711'
INVENTORY = Path(__file__).resolve().parent / 'consumers.json'


def query(text, variables):
    body = json.dumps({'query': text, 'variables': variables}).encode()
    request = urllib.request.Request(ENDPOINT, body, {'content-type': 'application/json',
                                                      'user-agent': 'osfui-consumer-harness'})
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--write', action='store_true', help='update consumers.json in place')
    args = parser.parse_args()
    inventory = json.loads(INVENTORY.read_text(encoding='utf-8'))
    known = {m['nexusId']: m for m in inventory['mods']}

    dependents = query('query($m:ID!,$g:ID!){mod(modId:$m,gameId:$g){modRequirements{modsRequiringThisMod{'
                       'nodes{modId modName notes}}}}}', {'m': OSFUI_ID, 'g': GAME_ID})
    nodes = dependents['data']['mod']['modRequirements']['modsRequiringThisMod']['nodes']
    for node in nodes:
        mod_id = int(node['modId'])
        if mod_id not in known:
            print(f'NEW      {mod_id} {node["modName"]} ({node["notes"] or "no note"})')
            known[mod_id] = {'nexusId': mod_id, 'name': node['modName'], 'author': '', 'version': '', 'updated': '',
                             'note': node['notes'] or '', 'listedBy': ['graphql']}
    listed = {int(n['modId']) for n in nodes}
    for mod_id, entry in sorted(known.items()):
        if 'graphql' in entry['listedBy'] and mod_id not in listed:
            print(f'UNLISTED {mod_id} {entry["name"]}: no longer requires OSF UI via the API (check the mod page)')
        result = query('query($m:ID!,$g:ID!){mod(modId:$m,gameId:$g){name version updatedAt uploader{name}}}',
                       {'m': str(mod_id), 'g': GAME_ID})
        mod = (result.get('data') or {}).get('mod')
        if not mod:
            if not entry.get('unavailable'):
                print(f'GONE     {mod_id} {entry["name"]}: not publicly visible')
            entry['unavailable'] = True
            continue
        entry.pop('unavailable', None)
        if mod['version'] != entry['version']:
            print(f'UPDATED  {mod_id} {mod["name"]}: {entry["version"] or "?"} -> {mod["version"]}')
        entry.update(name=mod['name'], version=mod['version'], updated=(mod['updatedAt'] or '')[:10],
                     author=(mod.get('uploader') or {}).get('name', entry['author']))
    inventory['mods'] = [known[k] for k in sorted(known)]
    if args.write:
        inventory['refreshed'] = datetime.date.today().isoformat()
        INVENTORY.write_text(json.dumps(inventory, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
        print(f'wrote {INVENTORY}')


if __name__ == '__main__':
    main()
