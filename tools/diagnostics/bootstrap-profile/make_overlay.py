#!/usr/bin/env python3
"""Create an isolated profiling copy; never edit the source checkout."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path

p = argparse.ArgumentParser()
p.add_argument('--source', required=True, type=Path)
p.add_argument('--output', required=True, type=Path)
p.add_argument('--expected-sha256', required=True)
a = p.parse_args()
source, output = a.source.resolve(), a.output.resolve()
if output == source or source.parent in output.parents:
    raise SystemExit('Output must be outside the runtime source directory.')
source_hash = hashlib.sha256(source.read_bytes()).hexdigest()
if source_hash != a.expected_sha256.lower():
    raise SystemExit(f'Source SHA-256 mismatch: {source_hash}')
original = source.read_text(encoding='utf-8')
text = original

def replace(old, new, count=1):
    global text
    actual = text.count(old)
    if actual != count:
        raise SystemExit(f'Anchor count mismatch: {actual} != {count}: {old[:100]!r}')
    text = text.replace(old, new)

def start_span(anchor, name, bucket, guard=False):
    added = f'    bootstrap_profile::Span {name}(bootstrap_profile::Bucket::{bucket});\n'
    if guard:
        added = '#ifdef STSYNC_BOOTSTRAP_TEST_BUILD\n' + added + '#endif\n'
    replace(anchor, anchor + added)

replace('#include "runtime/native_bootstrap.hpp"', '#include "runtime/native_bootstrap.hpp"\n#ifdef STSYNC_BOOTSTRAP_TEST_BUILD\n#include "bootstrap_profile.hpp"\n#endif')
start_span('                const StorageCheckpoint& storage, QString* digest) {\n', 'profile_sort', 'Sort')
replace('    QStorageInfo storage(directory); storage.refresh();', '''    bootstrap_profile::Span profile_query(bootstrap_profile::Bucket::StorageQuery);
    bootstrap_profile::Span profile_construct(bootstrap_profile::Bucket::StorageConstruct);
    QStorageInfo storage(directory);
    profile_construct.stop();
    bootstrap_profile::timed(bootstrap_profile::Bucket::StorageRefresh, [&] { storage.refresh(); });''')
start_span('                        const std::atomic<bool>& cancelled) {\n', 'profile_verify', 'Verify')
replace('    m_thread = std::thread([work] {\n', '    m_thread = std::thread([work] {\n        bootstrap_profile::Profile profile;\n')
replace('        const StorageCheckpoint storage = [&](const QString& stage, quint64 bytes) {\n', '''        const StorageCheckpoint storage = [&](const QString& stage, quint64 bytes) {
            std::size_t profile_stage = 0;
            for (; profile_stage + 1 < bootstrap_profile::checkpoints.size(); ++profile_stage)
                if (stage == QLatin1StringView(bootstrap_profile::checkpoints[profile_stage])) break;
            bootstrap_profile::Checkpoint profile_checkpoint(profile_stage, bytes);
''')
replace('        namespace fs = std::filesystem;\n', '        bootstrap_profile::Span profile_scan(bootstrap_profile::Bucket::Scan);\n        namespace fs = std::filesystem;\n')
replace('                    ++work->entries; work->bytes += size;', '                    ++work->entries; work->bytes += size;\n                    bootstrap_profile::file_done();')
replace('        records.close(); offsets.close();', '        records.close(); offsets.close();\n        profile_scan.stop();\n        bootstrap_profile::phase("sort_begin");')
replace('        if (work->before_source_verification && !work->cancelled)', '        bootstrap_profile::phase("verify_begin");\n        if (work->before_source_verification && !work->cancelled)')
replace('        QJsonArray default_exclusions;', '        bootstrap_profile::phase("verify_end");\n        QJsonArray default_exclusions;')
replace('        QStorageInfo remaining(work->directory); remaining.refresh();', '''        auto remaining = bootstrap_profile::timed(bootstrap_profile::Bucket::StorageQuery, [&] {
            bootstrap_profile::Span profile_construct(bootstrap_profile::Bucket::StorageConstruct);
            QStorageInfo observed(work->directory);
            profile_construct.stop();
            bootstrap_profile::timed(bootstrap_profile::Bucket::StorageRefresh, [&] { observed.refresh(); });
            return observed;
        });''')
output.mkdir(parents=True, exist_ok=True)
result = output / 'native_bootstrap_profiled.cpp'
result.write_text(text, encoding='utf-8')
header = Path(__file__).with_name('bootstrap_profile.hpp')
if header.resolve() != (output / header.name).resolve():
    (output / header.name).write_bytes(header.read_bytes())
(output / 'native_bootstrap_profile.patch').write_text(''.join(difflib.unified_diff(original.splitlines(True), text.splitlines(True), fromfile='a/apps/desktop/src/runtime/native_bootstrap.cpp', tofile='b/apps/desktop/src/runtime/native_bootstrap.cpp')), encoding='utf-8')
manifest = {'source': str(source), 'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(), 'profiled_sha256': hashlib.sha256(result.read_bytes()).hexdigest(), 'header_sha256': hashlib.sha256(header.read_bytes()).hexdigest(), 'timing': 'inclusive wall nanoseconds, not CPU time', 'behavior': 'all original storage calls/checks and timeout values preserved'}
(output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
print(json.dumps(manifest, indent=2))
