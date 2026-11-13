import argparse,json,pathlib,subprocess,shlex
p=argparse.ArgumentParser();p.add_argument('--cxx',default='g++');p.add_argument('--output',required=True);a=p.parse_args()
repo=pathlib.Path(__file__).resolve().parents[2];r=repo/'apps/desktop';o=pathlib.Path(a.output).resolve();o.mkdir(parents=True,exist_ok=False)
msvc=pathlib.Path(a.cxx).name.lower() in ('cl','cl.exe')
incs=[r/'src',r/'src/runtime',repo/'tests/unit',repo/'core/include']
base=([a.cxx,'/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8','/DSTSYNC_OWNED_VSS_HELPER_BUILD=1']+['/I'+str(x) for x in incs]) if msvc else ([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-pedantic','-DSTSYNC_OWNED_VSS_HELPER_BUILD=1']+['-I'+str(x) for x in incs])
def run(name,args,fail=False):
 s=subprocess.run(args,cwd=o,text=True,capture_output=True,timeout=180)
 (o/(name+'.log')).write_text(shlex.join(args)+'\n'+s.stdout+s.stderr,encoding='utf-8')
 if (s.returncode!=0)!=fail:raise RuntimeError(name+' unexpected result')
 return s.stdout
common=['src/runtime/helper_recovery_custody.cpp','src/runtime/native_owned_journal.cpp','src/runtime/native_recovery_admission.cpp','src/runtime/owned_selected_capture.cpp','src/runtime/owned_snapshot_driver.cpp','src/runtime/owned_vss_capture.cpp','src/engine/vss_async_completion.cpp','src/engine/vss_snapshot_inspection.cpp','src/runtime/pinned_source_origin.cpp','src/runtime/native_private_leaf.cpp','src/runtime/native_private_leaf_native.cpp','src/runtime/native_copy_parent.cpp','../../core/src/sha256.cpp']
flags=base+(['/DSTSYNC_OWNED_COPY_TEST_BUILD=1'] if msvc else ['-DSTSYNC_OWNED_COPY_TEST_BUILD=1'])
exe=o/('private-copy-tests.exe' if msvc else 'private-copy-tests')
link=(['/Fe:'+str(exe),'/link','VssApi.lib','Ole32.lib','Advapi32.lib'] if msvc else ['-o',str(exe)])
run('build',flags+[str(r/x) for x in common+['tests/snapshot_directory_entries_tests.cpp','tests/native_owned_journal_tests.cpp','tests/native_recovery_admission_tests.cpp','tests/selected_capture_tests.cpp','tests/pinned_source_copy_tests.cpp','../../tests/unit/test_main.cpp']]+link)
result=run('tests',[str(exe)]);expected=53 if msvc else 54
if f'{expected} case(s) executed' not in result:raise RuntimeError('case count changed')
probe=o/'public-header.cpp';probe.write_text('#include "pinned_source_origin.hpp"\n#include "native_copy_parent.hpp"\n#include "native_private_leaf.hpp"\n#if defined(_WINDOWS_) || defined(_WINSOCKAPI_)\n#error Public header imported Windows headers\n#endif\nint main(){}\n')
run('public-header',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)])
probe.write_text('#include "native_private_leaf.hpp"\nauto injection=&stsync::desktop::snapshot::NativePrivateLeaf::create_for_test;\n')
run('no-public-injection',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
# Production-only link; does not run any native operation.
probe.write_text('#include "pinned_source_origin.hpp"\n#include <type_traits>\nstatic_assert(!std::is_default_constructible_v<stsync::desktop::snapshot::BorrowedOwnedSnapshot>);\nint main(){}\n')
prod=o/('source-mapper-production.exe' if msvc else 'source-mapper-production')
run('production-build',base+[str(r/x) for x in common]+[str(probe)]+(['/Fe:'+str(prod),'/link','VssApi.lib','Ole32.lib','Advapi32.lib'] if msvc else ['-o',str(prod)]))
probe.write_text('#include \"native_owned_journal.hpp\"\nauto forbidden=&stsync::desktop::snapshot::NativeOwnedJournal::begin;\n')
run('no-public-journal-ids',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
probe.write_text('#include \"native_recovery_admission.hpp\"\nauto forbidden=&stsync::desktop::snapshot::NativeRecoveryAdmission::finish_capture;\n')
run('no-public-drain-assertion',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
report={'cases':expected,'windows_sdk_compiled':msvc,'actual_native_composition_executed':False,'actual_native_journal_executed':False,'legacy_codec_disk_roundtrip':True,'journal_ids_private':True,'actual_vss_executed':False,'source_authority':False,'real_held_object_bound':False,'production_variant_linked':True}
(o/'result.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))
