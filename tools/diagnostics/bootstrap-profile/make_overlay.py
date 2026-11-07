#!/usr/bin/env python3
"""Create an isolated profiling copy; never edit the source checkout."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import re

p = argparse.ArgumentParser()
p.add_argument('--source', required=True, type=Path)
p.add_argument('--output', required=True, type=Path)
p.add_argument('--expected-sha256', required=True)
p.add_argument('--windows-stamp-candidate', action='store_true')
a = p.parse_args()
source, output = a.source.resolve(), a.output.resolve()
if output in (source, source.parent) or source.parent in output.parents:
    raise SystemExit('Output must be outside the runtime source directory.')
source_bytes = source.read_bytes()
source_hash = hashlib.sha256(source_bytes).hexdigest()
if source_hash != a.expected_sha256.lower():
    raise SystemExit(f'Source SHA-256 mismatch: {source_hash}')
original = source_bytes.decode('utf-8')
# The flat candidate has separate timing tools. Hide its complete conditional
# blocks while matching legacy expression anchors, then restore them unchanged.
# Neither branch of those blocks is instrumented by this overlay.
flat_blocks = []
masked = []
lines = original.splitlines(keepends=True)
i = 0
while i < len(lines):
    if lines[i].strip() != "#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)":
        masked.append(lines[i]); i += 1; continue
    start, depth = i, 1
    i += 1
    while i < len(lines) and depth:
        directive = lines[i].strip()
        if re.match(r"#\s*(if|ifdef|ifndef)\b", directive):
            depth += 1
        elif directive == "#endif":
            depth -= 1
        i += 1
    if depth:
        raise SystemExit("Unclosed flat candidate conditional block")
    token = f"/*STSYNC_PROFILE_FLAT_PRESERVE_{len(flat_blocks)}*/\n"
    if token in original:
        raise SystemExit("Reserved flat-preservation marker in source")
    flat_blocks.append((token, "".join(lines[start:i])))
    masked.append(token)
text = "".join(masked)


def replace(old, new, count=1):
    global text
    actual = text.count(old)
    if actual != count:
        raise SystemExit(f'Anchor count mismatch: {actual} != {count}: {old[:100]!r}')
    text = text.replace(old, new)


def insert_after(anchor, added, count=1):
    replace(anchor, anchor + '/*STSYNC_PROFILE_INSERT_BEGIN*/' + added + '/*STSYNC_PROFILE_INSERT_END*/', count)


def start_span(anchor, name, bucket):
    insert_after(anchor, f'    bootstrap_profile::Span {name}(bootstrap_profile::Bucket::{bucket});\n')


def operation(expression, name, count=1):
    replace(expression, '/*STSYNC_PROFILE_EXPR_BEGIN*/bootstrap_profile::timed_operation('
            f'bootstrap_profile::Operation::{name}, [&]() -> decltype(auto) {{ return {expression}; }})/*STSYNC_PROFILE_EXPR_END*/', count)


def diagnostic_expression(expression, function, enumeration, name):
    return ('/*STSYNC_PROFILE_EXPR_BEGIN*/bootstrap_profile::' + function + '('
            f'bootstrap_profile::{enumeration}::{name}, [&]() -> decltype(auto) {{ return {expression}; }})/*STSYNC_PROFILE_EXPR_END*/')


insert_after('#include "runtime/native_bootstrap.hpp"\n', '#include "bootstrap_profile.hpp"\n#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)\n#error "The flat candidate requires its separate synthetic probe."\n#endif\n')
start_span('                const StorageCheckpoint& storage, QString* digest) {\n', 'profile_sort', 'Sort')
start_span('                           quint64 file_bytes, bool resolve, const std::atomic<bool>& cancelled) {\n', 'profile_query', 'StorageQuery')
# Keep constructor and refresh as their own inclusive sub-buckets.
replace('        [&] { return QStorageInfo(directory); },', '        [&] {/*STSYNC_PROFILE_INSERT_BEGIN*/ bootstrap_profile::Span profile_construct(bootstrap_profile::Bucket::StorageConstruct); /*STSYNC_PROFILE_INSERT_END*/ return QStorageInfo(directory); },')
insert_after('        [](QStorageInfo& storage) {', '\n            bootstrap_profile::Span profile_refresh(bootstrap_profile::Bucket::StorageRefresh);\n')
start_span('                        std::atomic<bool>& cancelled) {\n', 'profile_verify', 'Verify')
start_span('    ~IncompleteSnapshotCleanup() {\n', 'profile_cleanup', 'Cleanup')
insert_after('    m_thread = std::thread([work] {\n', '        bootstrap_profile::Profile profile;\n')
insert_after('        const StorageCheckpoint storage = [&](const QString& stage, quint64 bytes) {\n', '''            std::size_t profile_stage = 0;
            for (; profile_stage + 1 < bootstrap_profile::checkpoints.size(); ++profile_stage)
                if (stage == QLatin1StringView(bootstrap_profile::checkpoints[profile_stage])) break;
            bootstrap_profile::Checkpoint profile_checkpoint(profile_stage, bytes);
''')
insert_after('        namespace fs = std::filesystem;\n', '        bootstrap_profile::Span profile_scan(bootstrap_profile::Bucket::Scan);\n')
insert_after('                    ++work->entries; work->bytes += size;', '\n                    bootstrap_profile::file_done();')
insert_after('        records.close(); offsets.close();', '\n        profile_scan.stop();\n        bootstrap_profile::phase("sort_begin");')
# Put the boundary before the callback without changing its condition or scope.
anchor = '        if (work->before_source_verification && !work->cancelled)'
replace(anchor, '/*STSYNC_PROFILE_INSERT_BEGIN*/        bootstrap_profile::phase("verify_begin");\n/*STSYNC_PROFILE_INSERT_END*/' + anchor)
insert_after('        QJsonArray default_exclusions;', '\n        bootstrap_profile::phase("verify_end");\n        bootstrap_profile::set_region(bootstrap_profile::Region::Finalize);')

# All expressions remain in their original position and short-circuit order.
# Operations are disjoint leaves; their phase is captured at entry.
insert_after('bool safe_path(const QString& root, const QString& relative) {\n',
             '    bootstrap_profile::SafePathSpan profile_safe_path;\n')
# These child spans are recorded outside the disjoint operation counters. Keep
# the original || and != expression structure, including skipped RHS calls.
for expression, part in (("NativeBootstrapSource::valid_relative_path(relative)", 'Validate'),
                         ("relative.split('/')", 'Split'),
                         ('QDir(current).filePath(component)', 'Join'),
                         ('info.isSymLink()', 'IsSymlink'),
                         ('info.canonicalFilePath()', 'Canonical'),
                         ('QDir::cleanPath(current)', 'Clean')):
    # Restrict edits to this exact helper, not identically spelled expressions
    # in other runtime functions.
    start = text.index('bool safe_path(')
    end = text.index('\n#ifdef STSYNC_BOOTSTRAP_TEST_BUILD', start)
    helper = text[start:end]
    if helper.count(expression) != 1:
        raise SystemExit(f'Safe-path child anchor mismatch: {expression}')
    replace(helper, helper.replace(expression, diagnostic_expression(
        expression, 'timed_safe_path_part', 'SafePathPart', part)))
for root, context in (('work->mapping.root_path', 'ScanBefore'), ('mapping.root_path', 'Verify')):
    expression = f'safe_path({root}, path)'
    anchor = f'if (it.depth() >= 64 || !{expression})'
    replace(anchor, anchor.replace(expression, diagnostic_expression(
        expression, 'with_safe_path_context', 'SafePathContext', context)))
expression = 'safe_path(work->mapping.root_path, path)'
# The pre-copy call is now wrapped and still contains its original expression.
# Target the post-copy checkpoint using its unchanged enclosing line suffix.
anchor = f'|| !{expression}) {{ finish(QStringLiteral("初始化源内容变化：%1").arg(path)); return; }}'
replace(anchor, anchor.replace(expression, diagnostic_expression(
    expression, 'with_safe_path_context', 'SafePathContext', 'ScanAfter')))
insert_after('QString row_key(const QByteArray& line) {\n',
             '    bootstrap_profile::OperationSpan profile_sort_key(bootstrap_profile::Operation::SortKey);\n')
insert_after('QString path_key(const std::string& path) {\n',
             '    bootstrap_profile::OperationSpan profile_path_key(bootstrap_profile::Operation::PathKey);\n')
operation('detail::bootstrap_relative_path_utf8(it->path(), root)', 'RelativePath', 2)
operation('core::is_excluded(relative, core::default_exclusion_rules())', 'Exclusion')
operation('core::is_excluded(relative, rules)', 'Exclusion')
operation('core::is_excluded(relative, {rule})', 'Exclusion')
operation('it->symlink_status(ec)', 'EntryStatus', 3)
operation('it.increment(ec)', 'IteratorNext', 4)
iterator = '    fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;'
replace(iterator, '/*STSYNC_PROFILE_INSERT_BEGIN*/    bootstrap_profile::OperationSpan profile_iterator_open(bootstrap_profile::Operation::IteratorOpen);\n/*STSYNC_PROFILE_INSERT_END*/' + iterator, 2)
insert_after(iterator, '\n    profile_iterator_open.stop();', 2)
# The scoped timer for iterator construction must stop before the scan loop.
# OperationSpan supports stop() just like Span, so no scope around the iterator is added.
operation('core::fold_for_comparison(relative, core::PathRules::windows())', 'PathKey', 2)
# The directory fold is nested in sha256_hex; only folding is timed there.
operation('core::sha256_hex(folded)', 'PathKey')
operation('QDir().mkpath(keys)', 'KeyMkdir', 2)
operation('keyfile.open(QIODevice::WriteOnly | QIODevice::NewOnly)', 'KeyOpen')
operation('marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)', 'KeyOpen')
operation('keyfile.write(stamp)', 'KeyWrite')
operation('marker.write(stamp)', 'KeyWrite')
operation('keyfile.flush()', 'KeyFlush')
operation('marker.flush()', 'KeyFlush')
operation('QDir().mkpath(QFileInfo(blob_path).absolutePath())', 'BlobMkdir')
operation('blob.open(QIODevice::WriteOnly)', 'BlobOpen')
operation('blob.write(bytes)', 'BlobWrite')
operation('blob.commit()', 'BlobCommit')
operation('QFile::setPermissions(blob_path, QFile::ReadOwner)', 'BlobPermissions')
operation('file.open(QIODevice::ReadOnly)', 'SourceOpen', 3)
operation('file.read(256 * 1024)', 'SourceRead', 2)
operation('before.size()', 'SourceMetadata', 2)
operation('after.size()', 'SourceMetadata')
operation('before.lastModified()', 'SourceMetadata', 2)
operation('after.lastModified()', 'SourceMetadata')
operation('hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size()))', 'PayloadHash', 2)
operation('stamp.open(QIODevice::ReadOnly)', 'VerifyStampOpen', 2)
operation('stamp.readAll()', 'VerifyStampRead', 2)
operation('fs::is_empty(it->path(), ec)', 'DirectoryEmpty', 2)
operation('test::WindowsStampReader::open(\n        path_from_utf8(directory.toUtf8().toStdString()).make_preferred().wstring(), stamp_status, cancellation)', 'CandidateStampSetup')
operation('stamp_reader->read(key.toStdString(), stamp_bytes, stamp_status)', 'CandidateStampRead')

for token, block in flat_blocks:
    if text.count(token) != 1:
        raise SystemExit("Flat-preservation marker mismatch")
    text = text.replace(token, block)

# Fail closed if any transformation did more than add timers around the exact
# original expressions. The same restoration is independently checked in tests.
restored = re.sub(r'/\*STSYNC_PROFILE_INSERT_BEGIN\*/.*?/\*STSYNC_PROFILE_INSERT_END\*/', '', text, flags=re.S)
for function, enumeration in (('timed_operation', 'Operation'), ('timed_safe_path_part', 'SafePathPart'),
                              ('with_safe_path_context', 'SafePathContext')):
    pattern = (r'/\*STSYNC_PROFILE_EXPR_BEGIN\*/bootstrap_profile::' + function + r'\(bootstrap_profile::' +
               enumeration + r'::\w+, \[&\]\(\) -> decltype\(auto\) \{ return (.*?); \}\)/\*STSYNC_PROFILE_EXPR_END\*/')
    restored = re.sub(pattern, r'\1', restored, flags=re.S)
if restored != original:
    raise SystemExit('Instrumented source did not restore byte-for-byte to the original text.')
policy = source.with_name('bootstrap_storage_probe.hpp')
policy_hash = hashlib.sha256(policy.read_bytes()).hexdigest()
sort_policy_hash = hashlib.sha256(source.with_name('bootstrap_sort_record.hpp').read_bytes()).hexdigest()
repository = source.parents[4]
stamp_inputs = []
if a.windows_stamp_candidate:
    for path in ('apps/desktop/tests/windows_stamp_reader.hpp', 'apps/desktop/tests/windows_stamp_reader.cpp',
                 'apps/desktop/tests/windows_source_inspection.hpp', 'apps/desktop/tests/windows_source_inspection.cpp',
                 'apps/desktop/tests/windows_stamp_candidate_gate.hpp', 'cmake/stsync_windows_stamp_candidate.cmake'):
        stamp_inputs.append({'path': path, 'sha256': hashlib.sha256((repository / path).read_bytes()).hexdigest()})
output.mkdir(parents=True, exist_ok=True)
result = output / 'native_bootstrap_profiled.cpp'
result.write_text(text, encoding='utf-8', newline='\n')
header = Path(__file__).with_name('bootstrap_profile.hpp')
if header.resolve() != (output / header.name).resolve():
    (output / header.name).write_bytes(header.read_bytes())
(output / 'native_bootstrap_profile.patch').write_text(''.join(difflib.unified_diff(original.splitlines(True), text.splitlines(True), fromfile='a/apps/desktop/src/runtime/native_bootstrap.cpp', tofile='b/apps/desktop/src/runtime/native_bootstrap.cpp')), encoding='utf-8', newline='\n')
manifest = {'source': str(source), 'source_sha256': source_hash, 'policy_sha256': policy_hash, 'sort_policy_sha256': sort_policy_hash, 'profiled_sha256': hashlib.sha256(result.read_bytes()).hexdigest(), 'header_sha256': hashlib.sha256(header.read_bytes()).hexdigest(), 'timing': 'inclusive wall nanoseconds, not CPU time; operations are disjoint within each region; safe_path_details are nested and excluded from those totals', 'behavior': 'all original expressions, storage calls/checks and timeout values preserved', 'profile_schema': 4, 'windows_stamp_candidate': a.windows_stamp_candidate, 'stamp_inputs': stamp_inputs}
(output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
print(json.dumps(manifest, indent=2))
