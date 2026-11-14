import test from 'node:test';
import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import { createPrivateLineChannel, connectWindowsPrivateParent } from '../src/windows-private-channel.mjs';
function fixture() {
    const socket = new EventEmitter(); const sent = [], messages = [];
    let disconnected = 0;
    Object.assign(socket, { writableLength: 0, pause(){}, resume(){}, destroy(){}, write(bytes, cb){sent.push(bytes);cb?.();return true;} });
    const channel = createPrivateLineChannel(socket);
    channel.on('message', m => messages.push(m)).on('disconnect', () => disconnected++);
    channel.start();
    return { socket, channel, sent, messages, get disconnected(){return disconnected;} };
}
test('fragmented UTF-8 and multiple frames decode once each', () => {
    const f = fixture(), data = Buffer.from('{"text":"穗"}\n{"job":"one"}\n');
    for (const byte of data) f.socket.emit('data', Buffer.from([byte]));
    assert.deepEqual(f.messages,[{text:'穗'},{job:'one'}]); assert.equal(f.channel.connected,true);
});
test('framing failures close permanently', () => {
    for (const bytes of [Buffer.from('\n'),Buffer.from('{}\r\n'),Buffer.from('{}\0\n'),Buffer.from('null\n'),Buffer.from('[]\n'),Buffer.from('{bad}\n'),Buffer.from([0xff,10]),Buffer.alloc(65537,65)]) {
        const f=fixture();f.socket.emit('data',bytes);f.socket.emit('data',Buffer.from('{}\n'));
        assert.equal(f.channel.connected,false);assert.equal(f.disconnected,1);assert.deepEqual(f.messages,[]);
    }
});
test('disconnect and socket errors invalidate exactly once', () => {
    const f=fixture();f.socket.emit('error',Error('lost'));f.socket.emit('end');f.socket.emit('close');
    assert.equal(f.disconnected,1);assert.equal(f.channel.send({}),false);
});
test('outbound framing and queue budget', () => {
    const f=fixture();assert.equal(f.channel.send({job:'x'}),true);assert.equal(f.sent[0].toString(),'{"job":"x"}\n');
    f.socket.writableLength=65536;assert.equal(f.channel.send({job:'y'}),false);assert.equal(f.disconnected,1);
});
test('listeners must exist before any reads resume', () => {
    const socket=new EventEmitter();Object.assign(socket,{pause(){},destroy(){},resume(){throw Error('unexpected');}});
    const channel=createPrivateLineChannel(socket);assert.throws(()=>channel.start(),/handlers-required/);channel.close();
});
test('non-Windows or arbitrary network endpoint cannot be selected', async () => {
    await assert.rejects(connectWindowsPrivateParent('127.0.0.1:1234'),/pipe-required/);
});

test('accepted backpressure remains bounded and asynchronous errors close', () => {
    const f=fixture();let complete;
    f.socket.write=(bytes,callback)=>{f.socket.writableLength+=bytes.length;complete=callback;return false;};
    assert.equal(f.channel.send({data:'x'.repeat(22000)}),true);
    assert.equal(f.channel.connected,true);
    assert.equal(f.channel.send({data:'x'.repeat(44000)}),false);
    assert.equal(f.disconnected,1);
    const other=fixture();let fail;
    other.socket.write=(_,callback)=>{fail=callback;return false;};
    assert.equal(other.channel.send({job:'queued'}),true);
    fail(Error('write-failed'));assert.equal(other.channel.connected,false);
    assert.equal(other.disconnected,1);assert.equal(other.channel.send({}),false);
});
