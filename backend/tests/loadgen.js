// Sends many chat messages as fast as the server accepts them (Node 22+).
//   node tests/loadgen.js [host:port] [messages] [connections] [rooms]
// Raw sockets and pre-built frames, so the generator is not the bottleneck.
const net = require('net');
const crypto = require('crypto');

const [target = 'localhost:3001', total = 1e6, conns = 12, rooms = 100] = process.argv.slice(2);
const [host, port] = target.split(':');
const TOTAL = Number(total), CONNS = Number(conns), ROOMS = Number(rooms);
const CHUNK = 500;

// masked text frame with an all-zero key, which leaves the payload unchanged
function frame(text) {
  const body = Buffer.from(text);
  const head = body.length < 126
    ? Buffer.from([0x81, 0x80 | body.length, 0, 0, 0, 0])
    : Buffer.from([0x81, 0x80 | 126, body.length >> 8, body.length & 255, 0, 0, 0, 0]);
  return Buffer.concat([head, body]);
}

const message = n => frame('42' + JSON.stringify(['event:message', {
  message: `load test #${n}`, room: `room${(n % ROOMS) + 1}`, userId: 'loadtest', userName: 'Load test',
}]));

const stats = async () => (await (await fetch(`http://${target}/api/stats`)).json()).instances;
const sum = (list, key) => list.reduce((a, i) => a + i[key], 0);

function connection(first, count) {
  return new Promise((resolve, reject) => {
    const s = net.connect(Number(port), host);
    let upgraded = false, sent = 0;
    s.on('error', reject);
    s.on('data', d => {
      // answer Engine.IO pings (frame: 0x81, length 1, "2")
      if (upgraded) return void (d.includes(Buffer.from([0x81, 1, 0x32])) && s.write(frame('3')));
      if (!d.toString().startsWith('HTTP/1.1 101')) return reject(new Error('no upgrade'));
      upgraded = true;
      s.write(frame('40'));
      pump();
    });
    s.on('connect', () => s.write(
      `GET /socket.io/?EIO=4&transport=websocket HTTP/1.1\r\nHost: ${target}\r\n` +
      'Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n' +
      `Sec-WebSocket-Key: ${crypto.randomBytes(16).toString('base64')}\r\n\r\n`));
    function pump() {
      while (sent < count) {
        const frames = [];
        for (let i = 0; i < CHUNK && sent < count; i++, sent++) frames.push(message(first + sent));
        if (!s.write(Buffer.concat(frames))) return s.once('drain', pump);
      }
      resolve(s); // left open until the server has read everything
    }
  });
}

(async () => {
  const before = await stats();
  const base = key => sum(before, key);
  const t0 = Date.now();
  const share = Math.ceil(TOTAL / CONNS);
  const sockets = Promise.all(Array.from({ length: CONNS }, (_, i) =>
    connection(i * share, Math.max(0, Math.min(share, TOTAL - i * share)))));
  sockets.catch(e => { console.error(e.message); process.exit(1); });

  const reached = {};
  let last = '', changed = Date.now();
  while (!reached.saved) {
    await new Promise(r => setTimeout(r, 500));
    const now = await stats();
    const count = key => sum(now, key) - base(key);
    const secs = (Date.now() - t0) / 1000;
    for (const key of ['received', 'published', 'queued', 'saved'])
      if (!reached[key] && count(key) + count('failed') >= TOTAL) reached[key] = secs;
    const line = `${now.length} instance(s)  received ${count('received')}  redis ${count('published')}` +
      `  kafka ${count('queued')}  saved ${count('saved')}  failed ${count('failed')}`;
    if (line !== last) {
      console.log(`${secs.toFixed(1).padStart(6)}s  ${line}`);
      changed = Date.now();
    }
    last = line;
    if (Date.now() - changed > 30000) {
      console.log(`STALLED: ${TOTAL - count('received')} message(s) never arrived`);
      process.exitCode = 1;
      break;
    }
  }
  console.log('\nstage       seconds   messages/second');
  for (const [key, secs] of Object.entries(reached))
    console.log(`${key.padEnd(10)} ${secs.toFixed(1).padStart(8)}   ${Math.round(TOTAL / secs).toLocaleString('en-US')}`);
  (await sockets).forEach(s => s.destroy());
})();
