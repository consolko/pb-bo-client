"""Check catalog coverage and placeholders without requiring Qt build tools."""
from pathlib import Path
import collections
import json
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
catalog = ET.parse(root / 'translations/bookorbit_ru.ts')
messages = {(m.findtext('source'), m.findtext('comment', '')): m.findtext('translation')
            for m in catalog.findall('.//context[name="BookOrbit"]/message')}
for (source, _), translation in messages.items():
    assert translation, f'Empty translation: {source}'
    assert collections.Counter(re.findall(r'%[1-9][0-9]*', source)) == collections.Counter(re.findall(r'%[1-9][0-9]*', translation)), source
    assert source.count('\n') == translation.count('\n'), f'Newlines differ: {source}'
literal = r'("(?:[^"\\]|\\.)*")'
translated_source = re.compile(r'(?:qsTranslate|QCoreApplication::translate|QT_TRANSLATE_NOOP)\("BookOrbit",\s*'
                               + literal + r'(?:,\s*' + literal + r')?')
qml_dir = root / 'qml'
qml_files = sorted(qml_dir.rglob('*.qml'))
resources = ET.parse(qml_dir / 'app.qrc')
resource_files = {}
for group in resources.findall('qresource'):
    for entry in group.findall('file'):
        path = (qml_dir / entry.text).resolve()
        name = group.get('prefix', '').strip('/') + '/' + entry.get('alias', entry.text)
        assert path.is_file(), f'Missing resource file: {path}'
        assert name not in resource_files, f'Duplicate resource: {name}'
        resource_files[name] = path
assert resource_files.get('/Main.qml') == qml_dir / 'Main.qml', 'Missing qrc:/Main.qml'
for path in qml_files:
    assert path in resource_files.values(), f'QML file missing from app.qrc: {path}'

cpp_files = sorted((root / 'src').rglob('*.cpp'))
for path in [*qml_files, *cpp_files, *(root / 'src').rglob('*.h')]:
    for match in translated_source.finditer(path.read_text()):
        source = json.loads(match[1])
        comment = json.loads(match[2]) if match[2] else ''
        assert (source, comment) in messages, f'Missing Russian translation in {path.name}: {source} ({comment})'
for path in cpp_files:
    for match in re.finditer(r'trUpdate\(("(?:[^"\\]|\\.)*")', path.read_text()):
        assert (json.loads(match[1]), '') in messages, f'Missing update translation: {match[1]}'
sources=(root / 'src/i18n.h').read_text()
codes=re.findall(r'\{"([^"\n]+)", QT_TRANSLATE_NOOP\("BookOrbit",\s*("(?:[^"\\]|\\.)*")\)\}', sources)
assert len(codes)==len({code for code, _ in codes}), 'Duplicate message codes'
assert codes, 'No coded message templates'
for path in [*cpp_files, *(root / 'tools').rglob('*.cpp')]:
    for code in re.findall(r'uiMessage\("([^"\n]+)"\)', path.read_text()):
        assert code in {key for key, _ in codes}, f'Unknown message code in {path.name}: {code}'
    for match in re.finditer(r'(?:trUpdate|messageForSource)\(("(?:[^"\\]|\\.)*")', path.read_text()):
        assert json.loads(match[1]) in {json.loads(template) for _, template in codes}, f'Unregistered message template in {path.name}: {match[1]}'
print(f'PASS: {len(messages)} translations, source coverage, placeholders and line breaks')

lrelease = shutil.which('lrelease') or shutil.which('lrelease6')
if not lrelease and Path('/usr/lib/qt6/bin/lrelease').exists():
    lrelease = '/usr/lib/qt6/bin/lrelease'
if lrelease:
    with tempfile.TemporaryDirectory() as directory:
        for ts in (root / 'translations').glob('*.ts'):
            qm = Path(directory) / ts.with_suffix('.qm').name
            subprocess.run([lrelease, '-silent', str(ts), '-qm', str(qm)], check=True)
            assert qm.read_bytes() == ts.with_suffix('.qm').read_bytes(), f'Rebuild {ts.with_suffix(".qm").name}'
    print('PASS: compiled catalogs match their editable sources')
