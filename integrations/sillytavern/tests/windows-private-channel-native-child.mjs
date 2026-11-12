import { connectWindowsPrivateParent } from '../src/windows-private-channel.mjs';
const oldSend = process.send, oldChannel = process.channel;
const channel = await connectWindowsPrivateParent(process.argv[2]);
const timer = setTimeout(() => { channel.close(); process.exit(2); }, 8000);
channel.on('disconnect', () => {
    clearTimeout(timer);
    process.exit(process.send === oldSend && process.channel === oldChannel ? 0 : 3);
});
channel.on('message', message => {
    if (message.kind !== 'native-node-roundtrip' || message.job !== 'interop') { channel.close(); return; }
    channel.send({kind:'node-native-roundtrip',current:false,productionEligible:false});
});
channel.start();
