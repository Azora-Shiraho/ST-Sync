// Explicit offline-only transport selection. Never mutate process IPC fields.
import { connectWindowsPrivateParent } from './windows-private-channel.mjs';
export async function selectPrivateParentChannel(runtime = process) {
    const env = runtime.env;
    if (env.STSYNC_OFFLINE_PRIVATE_PARENT !== '1') return null;
    if (env.STSYNC_OFFLINE_SCOPED_COMMAND !== '1' || env.STSYNC_OFFLINE_SCOPED_DRAIN !== '1' ||
        env.STSYNC_OFFLINE_CONTROL_TRANSPORT === '1') throw Error('isolated-command-profile-required');
    if (env.STSYNC_PRIVATE_WINDOWS_PIPE !== undefined) {
        // Ambiguous inherited IPC plus explicit pipe must never silently downgrade.
        if (runtime !== process || runtime.connected || runtime.channel || typeof runtime.send === 'function')
            throw Error('ambiguous-private-parent-channel');
        return await connectWindowsPrivateParent(env.STSYNC_PRIVATE_WINDOWS_PIPE);
    }
    if (!runtime.connected || !runtime.channel || typeof runtime.send !== 'function')
        throw Error('private-parent-ipc-required');
    return runtime;
}
