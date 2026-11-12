#!/usr/bin/env python3
"""Real Node IPC + live HTTP listener termination. Not Android/JNI evidence."""
import argparse,json,os,pathlib,signal,socket,subprocess,time
p=argparse.ArgumentParser();p.add_argument('--node',required=True);a=p.parse_args()
assert subprocess.check_output([a.node,'--version'],text=True).strip()=='v24.22.1'
for ignore in [False,True]:
 parent,child=socket.socketpair();env=os.environ.copy();env['NODE_CHANNEL_FD']=str(child.fileno());env['NODE_CHANNEL_SERIALIZATION_MODE']='json'
 js="""if(!process.channel||!process.connected||typeof process.send!=='function')process.exit(5);
const server=require('node:http').createServer((req,res)=>res.end('diagnostic'));
process.on('disconnect',()=>{});
IGNORE
server.listen(0,'127.0.0.1',()=>process.send({port:server.address().port}));
""".replace('IGNORE',"process.on('SIGTERM',()=>{});" if ignore else '')
 proc=subprocess.Popen([a.node,'-e',js],env=env,pass_fds=(child.fileno(),),stdout=subprocess.DEVNULL,stderr=subprocess.PIPE);child.close()
 try:
  parent.settimeout(3);data=b''
  while b'\n' not in data:data+=parent.recv(1024)
  port=json.loads(data.split(b'\n')[0])['port']
  with socket.create_connection(('127.0.0.1',port),timeout=1) as conn:
   conn.sendall(b'GET / HTTP/1.0\r\n\r\n');assert b'200' in conn.recv(4096)
  parent.shutdown(socket.SHUT_RDWR);parent.close();time.sleep(.15)
  assert proc.poll() is None,'Test must retain live HTTP after genuine IPC disconnect'
  proc.send_signal(signal.SIGTERM)
  if ignore:
   try:proc.wait(timeout=.2);raise AssertionError('ignored SIGTERM must remain alive')
   except subprocess.TimeoutExpired:proc.kill()
  proc.wait(timeout=2)
  assert proc.returncode==(-signal.SIGKILL if ignore else -signal.SIGTERM)
  try:socket.create_connection(('127.0.0.1',port),timeout=.2).close();raise AssertionError('HTTP retained')
  except ConnectionRefusedError:pass
  print('PASS actual IPC disconnect leaves HTTP live; bounded '+('SIGTERM -> SIGKILL' if ignore else 'SIGTERM')+' ends process/listener')
 finally:
  parent.close()
  if proc.poll() is None:proc.kill();proc.wait()
