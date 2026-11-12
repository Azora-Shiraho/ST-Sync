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
        assert.equal(process.send,oldSend);assert.equal(process.channel,oldChannel);
    } finally { channel.close();peer.destroy();await new Promise(r=>server.close(r));await fs.rm(directory,{recursive:true}); }
});
