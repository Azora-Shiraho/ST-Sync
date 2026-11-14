import { EventEmitter } from 'node:events';
import net from 'node:net';
import { TextDecoder } from 'node:util';

const LIMIT = 64 * 1024;
const ownedChannels = new WeakSet();
export const isOwnedWindowsPrivateChannel = channel => ownedChannels.has(channel);
// This adapter is a transport, never source authority. It does not modify
// process.channel/process.send or emulate Node's undocumented IPC framing.
export function createPrivateLineChannel(socket) {
    const events = new EventEmitter();
    const decoder = new TextDecoder('utf-8', { fatal: true });
    let connected = true, started = false, pending = Buffer.alloc(0);
    socket.pause();
    const close = () => {
        if (!connected) return;
        connected = false; pending = Buffer.alloc(0); socket.destroy();
        events.emit('disconnect');
    };
    socket.on('error', close);
    socket.on('end', close);
    socket.on('close', close);
    socket.on('data', bytes => {
        if (!connected || !started || !Buffer.isBuffer(bytes)) { close(); return; }
        // Bound each retained frame, allowing several complete frames per read.
        let offset = 0;
        while (offset < bytes.length && connected) {
            const end = bytes.indexOf(10, offset);
            const fragment = bytes.subarray(offset, end === -1 ? bytes.length : end);
            if (pending.length + fragment.length > LIMIT) { close(); return; }
            pending = Buffer.concat([pending, fragment]);
            if (end === -1) return;
            try {
                if (!pending.length || pending.includes(0) || pending.includes(13)) throw Error('invalid-private-frame');
                const message = JSON.parse(decoder.decode(pending));
                if (message === null || Array.isArray(message) || typeof message !== 'object') throw Error('private-object-required');
                pending = Buffer.alloc(0);
                events.emit('message', message);
            } catch { close(); return; }
            offset = end + 1;
        }
    });
    const channel = Object.freeze({
        transport: 'owned-windows-pipe-v1',
        get connected() { return connected; },
        on(event, callback) { events.on(event, callback); return this; },
        // Install the command host's message/disconnect handlers before start.
        start() { if (!connected || started || !events.listenerCount('message') || !events.listenerCount('disconnect')) throw Error('private-channel-handlers-required'); started = true; socket.resume(); },
        send(message, callback) {
            if (!connected || !started) { callback?.(Error('private-channel-closed')); return false; }
            try {
                if (message === null || Array.isArray(message) || typeof message !== 'object') throw Error('private-object-required');
                const text = JSON.stringify(message);
                const frame = Buffer.from(text + '\n', 'utf8');
                if (!text || frame.length > LIMIT + 1 || socket.writableLength + frame.length > LIMIT + 1) throw Error('private-send-limit');
                socket.write(frame, error => { if (error) close(); callback?.(error); });
                // false from write means bounded queued backpressure, not failure.
                // The queue budget above also applies to every subsequent send.
                return connected;
            } catch (error) { close(); callback?.(error); return false; }
        },
        close,
    });
    ownedChannels.add(channel);
    return channel;
}

export async function connectWindowsPrivateParent(address, timeoutMs = 5000) {
    if (process.platform !== 'win32' || typeof address !== 'string' ||
        !/^\\\\\.\\pipe\\STSync-private-[0-9a-f]{64}$/.test(address) ||
        !Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > 30000) {
        throw Error('private-windows-pipe-required');
    }
    // There is exactly one connection attempt. The native server verifies this
    // process against its retained CreateProcess handle before consuming frames.
    const socket = net.createConnection(address);
    await new Promise((resolve, reject) => {
        const timer = setTimeout(() => { socket.destroy(); reject(Error('private-pipe-connect-timeout')); }, timeoutMs);
        const failed = error => { clearTimeout(timer); socket.destroy(); reject(error); };
        socket.once('error', failed);
        socket.once('connect', () => { clearTimeout(timer); socket.removeListener('error', failed); resolve(); });
    });
    return createPrivateLineChannel(socket);
}
