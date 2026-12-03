"""Add the NID -> symbol names of a prepared game's imports to src/import_names.inc.

The runtime binds host functions by symbol name (runtime_symbol), so every import of a new game
needs its entry here. Names come from shadPS4's aerolib.inl (GPL-2.0-or-later, public PS4 symbol
lists); existing entries are kept, new ones are appended in sorted order.
Usage: python tools/gen_import_names.py <out dir with link.json> <path to aerolib.inl>
"""
import json, re, sys
from pathlib import Path

here = Path(__file__).resolve().parent.parent
out, aerolib = Path(sys.argv[1]), Path(sys.argv[2])
names = dict(re.findall(r'STUB\("([^"]+)",\s*([^)\s]+)\s*\)', aerolib.read_text(encoding='utf-8')))
inc = here / 'src/import_names.inc'
text = inc.read_text(encoding='utf-8')
known = set(re.findall(r'\{"([^"]+)","[^"]+"\}', text))
link = json.loads((out / 'link.json').read_text())
# runtime.c canonical_name(): libScePosix shares libkernel's keys.
wanted = {key.replace('#libScePosix', '#libkernel') for key in link['unresolved_imports']}
added = sorted((key, names[key.split('#')[0]]) for key in wanted - known if key.split('#')[0] in names)
unnamed = sorted(key for key in wanted - known if key.split('#')[0] not in names)
if added:
    if not text.endswith('\n'):
        text += '\n'
    text += ''.join(f'{{"{key}","{name}"}},\n' for key, name in added)
    inc.write_text(text, encoding='utf-8', newline='\n')
print(f'{len(added)} names added, {len(unnamed)} without a public name: {" ".join(unnamed)}')
