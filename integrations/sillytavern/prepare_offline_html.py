#!/usr/bin/env python3
"""Build candidate-only HTML from exact pinned index. Never replace production index.

python prepare_offline_html.py PINNED_SOURCE/public/index.html NEW_ISOLATED_OUTPUT.html
The result is not a complete runnable installation. Original module libraries and
server startup must be independently materialized and verified before browser QA.
"""
from pathlib import Path
import hashlib, re, sys
UPSTREAM_COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
INPUT_GIT_BLOB = '7b028e4098dd67ffde59f6b1968eec5c7a96a7a0'
INPUT_URL = 'https://github.com/SillyTavern/SillyTavern/blob/' + UPSTREAM_COMMIT + '/public/index.html'
EXPECTED = '647c22a47feff92148c07a0f821bbd84feea7400e543085841a95a418679419f'
ROOTS = ['lib/structured-clone/monkey-patch.js', 'lib/swiped-events.js', 'lib/eventemitter.js', 'scripts/i18n.js', 'script.js']
def transform(data):
    if hashlib.sha256(data).hexdigest() != EXPECTED:
        raise ValueError('Pinned index digest mismatch')
    text = data.decode('utf-8')
    scripts = re.findall(r'<script\b[^>]*type="module"[^>]*>', text)
    expected = [f'<script type="module" src="{name}">' for name in ROOTS]
    if scripts != expected:
        raise ValueError('Unexpected module root topology')
    for index, root in enumerate(ROOTS):
        old = f'<script type="module" src="{root}"></script>'
        if text.count(old) != 1:
            raise ValueError('Missing or duplicated module root')
        text = text.replace(old, '<script type="module" src="scripts/stsync-offline-entry.js"></script>' if index == 0 else '')
    # A parser-blocking script precedes every library and inline event binding.
    text = text.replace('<base href="/">', '<base href="/">\n    <script src="scripts/stsync-input-fence-early.js"></script>', 1)
    return text.encode('utf-8')
if __name__ == '__main__':
    source, target = map(Path, sys.argv[1:])
    if source.is_symlink() or target.exists() or target.is_symlink() or source.resolve() == target.resolve():
        raise ValueError('Fresh separate output and regular input required')
    output = transform(source.read_bytes())
    with target.open('xb') as stream:
        stream.write(output)
