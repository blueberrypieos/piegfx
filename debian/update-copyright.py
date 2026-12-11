# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
# Usage: python3 debian/update-copyright.py [--check]
from pathlib import Path
import re
import sys
root = Path(__file__).resolve().parent.parent
makefile = re.sub(r'\\\n\s*', ' ', (root / 'Makefile').read_text())
sources = re.search(r'^KEXT_SOURCES\s*:=\s*(.*)$', makefile, re.M)
assert sources
inputs = set(sources[1].split()) | {'Makefile', 'Info.plist', 'LICENSE', 'tools/Makefile'}
inputs.update(str(path.relative_to(root)) for path in (root / 'tools').glob('*.c'))
inputs.update(str(path.relative_to(root)) for path in (root / 'include').glob('*.h'))
pending = list(inputs)
while pending:
    name = pending.pop()
    source = root / name
    assert source.is_file(), name
    if source.suffix not in ('.c', '.cpp', '.h'):
        continue
    for include in re.findall(r'^\s*#include\s*"([^"]+)"', source.read_text(), re.M):
        candidates = (source.parent / include, root / include, root / 'include' / include)
        included = next((path.resolve() for path in candidates if path.is_file()), None)
        assert included is not None, (name, include)
        relative = str(included.relative_to(root))
        if relative not in inputs:
            inputs.add(relative)
            pending.append(relative)
path = root / 'debian/copyright'
previous = path.read_text()
start = previous.index('Files-Included:\n')
end = previous.index('\n\n', start)
updated = previous[:start] + 'Files-Included:\n' + '\n'.join(' ' + name for name in sorted(inputs)) + previous[end:]
if '--check' in sys.argv:
    assert updated == previous, 'Regenerate the copyright build-input list'
else:
    path.write_text(updated)
print(f'Copyright build inputs: {len(inputs)} files; local include closure complete')
