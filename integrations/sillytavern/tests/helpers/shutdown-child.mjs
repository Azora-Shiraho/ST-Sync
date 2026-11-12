// Real signal/exit fixture; business chat module and filesystem are real.
// Full server startup, other drain domains, and network transport are not run.
import vm from 'node:vm';
import fs from 'node:fs';
import path from 'node:path';
import { chatBackupFixture, deferred } from './chat-backup-fixture.mjs';
const chats = await chatBackupFixture({ after() {} });
await chats.save('initial');
const gate = deferred(); chats.integrityHook(() => gate.promise);
const save = chats.save('signal-save-complete');
process.on('message', value => { if (value === 'release') gate.resolve(); });
const source = fs.readFileSync(path.join(process.env.STSYNC_PATCHED_TREE, 'src/server-main.js'), 'utf8');
const start = source.indexOf('    let isExiting = false;');
const end = source.indexOf('    // Add private request filter.', start);
const context = vm.createContext({
    stsyncScopedServerDrain: { stopAndDrain() { chats.control.stop(); process.send({stopped:true}); return chats.control.drain(); } },
    statsOnExit() { throw new Error('Unexpected closed stats writer'); },
    cleanupPlugins: null, diskCache: { dispose() {} }, setWindowTitle() {}, consoleTitle: 'fixture', console, process,
});
vm.runInContext(source.slice(start, end), context);
void save.catch(error => { console.error(error); process.exitCode = 1; });
process.send({ ready: true, root: chats.root, file: chats.filePath });
