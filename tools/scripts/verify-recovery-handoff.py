import argparse,json,pathlib,subprocess,shlex
p=argparse.ArgumentParser();p.add_argument('--cxx',default='g++');p.add_argument('--output',required=True);a=p.parse_args()
r=pathlib.Path(__file__).resolve().parents[2];d=r/'apps/desktop';o=pathlib.Path(a.output).resolve();o.mkdir(parents=True,exist_ok=False)
msvc=pathlib.Path(a.cxx).name.lower() in ('cl','cl.exe')
base=([a.cxx,'/nologo','/std:c++20','/EHsc','/W4','/WX','/utf-8']+['/I'+str(x) for x in (d/'src',r/'tests/unit')]) if msvc else ([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-pedantic']+['-I'+str(x) for x in (d/'src',r/'tests/unit')])
def run(name,args,fail=False):
 s=subprocess.run(args,cwd=o,text=True,capture_output=True,timeout=180);(o/(name+'.log')).write_text(shlex.join(args)+'\n'+s.stdout+s.stderr)
 if (s.returncode!=0)!=fail:raise RuntimeError(name+' unexpected result')
 return s.stdout
def build(name,files):
 exe=o/(name+('.exe' if msvc else ''));run(name+'-build',base+[str(d/x) for x in files]+(['/Fe:'+str(exe),'/link','Advapi32.lib','Bcrypt.lib'] if msvc else ['-o',str(exe)]));return exe
common=['src/runtime/helper_capture_channel.cpp','src/runtime/helper_recovery_custody.cpp']
policy=build('custody-policy',common+['tests/helper_capture_channel_policy_tests.cpp','tests/recovery_custody_policy_tests.cpp','../../tests/unit/test_main.cpp'])
result=run('custody-policy',[str(policy)])
expected=26 if msvc else 27
if f'{expected} case(s) executed' not in result:raise RuntimeError('unexpected policy count')
life=build('owned-lifecycle',common+['src/runtime/owned_helper_process.cpp','src/runtime/helper_lifecycle_custody.cpp','src/runtime/windows_private_pipe.cpp','tests/owned_helper_process_tests.cpp']);run('owned-lifecycle',[str(life)])
probe=o/'forbidden.cpp';probe.write_text('#include "runtime/helper_recovery_custody.hpp"\nauto forbidden=&stsync::desktop::ReceivedRecoveryCustody::accept;\n');run('no-public-handle-adoption',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
probe.write_text('#include "runtime/helper_capture_channel.hpp"\nauto forbidden=&stsync::desktop::HelperCaptureChannel::serve_recovery_custody;\n');run('no-public-raw-handle-sender',base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
for header,member in [('helper_recovery_custody','ReceivedRecoveryCustody::take_for_admission'),('helper_lifecycle_custody','HelperLifecycleCustody::exited'),('helper_lifecycle_custody','HelperLifecycleCustody::observe_process')]:
 probe.write_text('#include "runtime/'+header+'.hpp"\nauto forbidden=&stsync::desktop::'+member+';\n')
 run('private-'+member.split('::')[-1],base+(['/Zs'] if msvc else ['-fsyntax-only'])+[str(probe)],True)
report={'policy_cases' :expected,'windows_sdk_compiled':msvc,'actual_handle_duplication':False,'actual_child_process':False,'actual_vss':False,'source_authority':False,'public_raw_handle_adoption':False}
(o/'result.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))
