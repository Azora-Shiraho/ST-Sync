import test from 'node:test';
import assert from 'node:assert/strict';
import { createPrivateLineChannel } from '../src/windows-private-channel.mjs';
test('real local stream roundtrip without forging Node process IPC', async () => {
    const net = await import('node:net');
    const fs = await import('node:fs/promises');
    const os = await import('node:os');
    const path = await import('node:path');
    const { once } = await import('node:events');
    const directory = await fs.mkdtemp(path.join(os.tmpdir(),'stsync-line-'));
    const endpoint = process.platform === 'win32' ? `\\\\.\\pipe\\stsync-line-test-${process.pid}-${Date.now()}` : path.join(directory,'pipe');
    const oldSend=process.send, oldChannel=process.channel;
    const server=net.createServer();
    try { server.listen(endpoint);await once(server,'listening'); }
    catch (error) { await fs.rm(directory,{recursive:true}); throw error; }
    const accepting=once(server,'connection');const client=net.createConnection(endpoint);
    await once(client,'connect');const [peer]=await accepting;
    const channel=createPrivateLineChannel(client);
    try {
        let resolve;const message=new Promise(r=>{resolve=r;});
        channel.on('message',resolve).on('disconnect',()=>{});channel.start();
        peer.write(Buffer.from('{"job":"real-stream"}\n'));
        assert.deepEqual(await message,{job:'real-stream'});
        const response=once(peer,'data');assert.equal(channel.send({current:false}),true);
        assert.equal((await response)[0].toString(),'{"current":false}\n');
        const large={kind:'private-browser-state-chunk-v1',job:'bounded-state',offset:0,totalBytes:16384,sha256:'a'.repeat(64),dataBase64:Buffer.alloc(16384,65).toString('base64'),productionEligible:false};
        const expected=JSON.stringify(large)+'\n';
        const received=new Promise(resolve=>{let data='';const accept=bytes=>{data+=bytes.toString();if(data.endsWith('\n')){peer.off('data',accept);resolve(data);}};peer.on('data',accept);});
        assert.ok(Buffer.byteLength(expected)>16384);
        assert.equal(channel.send(large),true);
        assert.equal(await received,expected);assert.equal(channel.connected,true);
        assert.equal(process.send,oldSend);assert.equal(process.channel,oldChannel);
    } finally { channel.close();peer.destroy();await new Promise(r=>server.close(r));await fs.rm(directory,{recursive:true}); }
});
