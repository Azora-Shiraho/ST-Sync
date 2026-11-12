#!/usr/bin/env python3
"""Compile the actual native channel core and test against real Node JSON IPC.
Does not simulate process.channel. This is not Android/libnode runtime evidence.
Requires a trusted Node 24.22.1 binary and C++20 compiler already installed.
"""
import argparse, pathlib, subprocess, tempfile
p=argparse.ArgumentParser();p.add_argument('--node',required=True);p.add_argument('--cxx',default='c++');p.add_argument('--source',type=pathlib.Path);a=p.parse_args()
node=str(pathlib.Path(a.node).resolve());assert subprocess.check_output([node,'--version'],text=True).strip()=='v24.22.1'
source=(a.source or pathlib.Path(__file__).resolve().parents[2]/'apps/android/app/src/main/cpp/node_host.cpp').resolve()
harness=r'''
#define STSYNC_CHANNEL_PORTABLE_TEST
#include "SOURCE"
#include <sys/wait.h>
#include <cassert>
#include <thread>
#include <iostream>
static pid_t spawn(const char* node, const char* js) {
 // Reset only to simulate a new service process for each independent test.
 privateState.store(1);
 int fd=createPrivateChannel(); assert(fd>=0); pid_t pid=fork();assert(pid>=0);
 if(pid==0){close(parentFd);parentFd=-1;fcntl(fd,F_SETFD,0);std::string n=std::to_string(fd);setenv("NODE_CHANNEL_FD",n.c_str(),1);setenv("NODE_CHANNEL_SERIALIZATION_MODE","json",1);execl(node,node,"-e",js,nullptr);_exit(99);}
 close(fd);return pid;
}
static void waitChild(pid_t pid,int code){int status;assert(waitpid(pid,&status,0)==pid);assert(WIFEXITED(status)&&WEXITSTATUS(status)==code);}
int main(int argc,char**argv){assert(argc==2);std::string out;
 auto pid=spawn(argv[1],R"JS(
if (!process.connected || !process.channel || typeof process.send !== 'function' || process.env.NODE_CHANNEL_FD) process.exit(5);
process.send({kind:'ready',user:'中文😀'});
process.on('message',m=>process.send({kind:'echo',message:m}));
process.on('disconnect',()=>process.exit(0));
)JS");
 assert(!sendReadyPrivateFrame("{}",100));
 assert(readPrivateFrame(out,3000)==1&&out.find("中文😀")!=std::string::npos);
 assert(privateState.load()==1);assert(markPrivateChannelReady());assert(privateState.load()==2);
 assert(readPrivateFrame(out,20)==0);
 assert(!sendReadyPrivateFrame("x\ny",100));assert(!sendReadyPrivateFrame(std::string(4097,'x'),100));
 assert(sendReadyPrivateFrame("{\"hello\":\"中文😀\"}",1000));assert(readPrivateFrame(out,3000)==1&&out.find("中文😀")!=std::string::npos);
 // Concurrent writers cannot interleave protocol lines.
 std::thread a([]{for(int i=0;i<10;i++)assert(sendReadyPrivateFrame("{\"writer\":1}",1000));});
 std::thread b([]{for(int i=0;i<10;i++)assert(sendReadyPrivateFrame("{\"writer\":2}",1000));});a.join();b.join();
 for(int i=0;i<20;i++)assert(readPrivateFrame(out,3000)==1&&out.find("echo")!=std::string::npos);
 // Closing does not wait for the bounded reader's read lock.
 int readResult=0;std::thread reader([&]{std::string s;readResult=readPrivateFrame(s,30000);});
 std::this_thread::sleep_for(std::chrono::milliseconds(20));closePrivateChannel();reader.join();assert(readResult==-1);waitChild(pid,0);
 assert(privateState.load()==3);assert(!markPrivateChannelReady());assert(createPrivateChannel()==-1);
 assert(!sendReadyPrivateFrame("{}",100));
 pid=spawn(argv[1],"process.on('disconnect',()=>process.exit(0));process.send({data:'x'.repeat(5000)});");
 assert(readPrivateFrame(out,3000)==-1);waitChild(pid,0);
 pid=spawn(argv[1],"process.disconnect();");assert(readPrivateFrame(out,3000)==-1);waitChild(pid,0);
 std::cout<<"PASS real Node IPC bootstrap, UTF-8, echo, timeout, frame limits, concurrent send, close-unblocks-read, genuine disconnect, oversized receive\n";
}
'''.replace('SOURCE',str(source))
with tempfile.TemporaryDirectory(prefix='stsync-native-ipc-') as tmp:
 t=pathlib.Path(tmp);(t/'test.cpp').write_text(harness)
 subprocess.run([a.cxx,'-std=c++20','-Wall','-Wextra','-Werror','-Wno-unused-variable','-pthread',str(t/'test.cpp'),'-o',str(t/'test')],check=True)
 subprocess.run([str(t/'test'),node],check=True,timeout=30)
