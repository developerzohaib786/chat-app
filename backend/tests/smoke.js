// End-to-end smoke test against a running server (Node 22+, no packages).
//   node tests/smoke.js [host:port] [clients] [--db]
// --db also checks that messages reached PostgreSQL through Kafka.
const net = require('net');

const [host = 'localhost:3001', clientsArg = '500'] = process.argv.slice(2).filter(a => a !== '--db');
const CLIENTS = Number(clientsArg);
const WITH_DB = process.argv.includes('--db');
const BURST = 200;
const BIG = 20;
const run = `run${Date.now()}`;

const fail = msg => { console.error('FAIL:', msg); process.exit(1); };
setTimeout(() => fail('timed out'), 90000).unref();

function client() {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`ws://${host}/socket.io/?EIO=4&transport=websocket`);
    const c = { ws, got: [], waiting: null };
    ws.onerror = () => reject(new Error('websocket error'));
    ws.onmessage = ({ data }) => {
      if (data[0] === '0') ws.send('40');
      else if (data[0] === '2') ws.send('3');
      else if (data.startsWith('40')) ws.send('42["join:room",{"room":"room1"}]');
      else if (data.startsWith('42')) {
        const [event, arg] = JSON.parse(data.slice(2));
        if (event === 'room:joined') resolve(c);
        if (event === 'message') {
          const m = JSON.parse(arg);
          if (m.userId !== run) return;
          c.got.push(m.message);
          c.waiting?.();
        }
      }
    };
  });
}

const received = (c, n) => new Promise(done => {
  const check = () => { if (c.got.length >= n) { c.waiting = null; done(); } };
  c.waiting = check;
  check();
});

const send = (c, message) => c.ws.send('42' + JSON.stringify(
  ['event:message', { message, room: 'room1', userId: run, userName: 'smoke' }]));

// Several requests in one TCP segment: with edge-triggered epoll they produce a
// single event, so all of them must be served from that one wake-up.
function pipelined(count) {
  const [h, p] = host.split(':');
  return new Promise(done => {
    let buf = '';
    const s = net.connect(Number(p), h, () => {
      s.write('GET / HTTP/1.1\r\nHost: x\r\n\r\n'.repeat(count));
    });
    s.on('data', d => {
      buf += d;
      if (buf.split('HTTP/1.1 200').length - 1 === count) { s.destroy(); done(); }
    });
  });
}

(async () => {
  await pipelined(20);
  console.log('ok  20 pipelined HTTP requests');

  const clients = await Promise.all(Array.from({ length: CLIENTS }, client));
  console.log(`ok  ${CLIENTS} WebSocket clients connected and joined`);

  const sender = clients[0];
  const t0 = Date.now();
  for (let i = 0; i < BURST; i++) send(sender, `m${i}`);
  await Promise.all(clients.map(c => received(c, BURST)));
  for (const c of clients)
    if (c.got.some((m, i) => m !== `m${i}`)) fail('messages lost or reordered');
  console.log(`ok  ${BURST} messages x ${CLIENTS} clients delivered in order in ${Date.now() - t0} ms`);

  // ~10 MB in one go: far more than one read budget, so the pending list is used
  clients.slice(1).forEach(c => c.ws.close());
  const big = i => `${i} ` + 'x'.repeat(500000); // distinct, so not "repeated message" spam
  for (let i = 0; i < BIG; i++) send(sender, big(i));
  await received(sender, BURST + BIG);
  if (sender.got.slice(BURST).some((m, i) => m !== big(i))) fail('large message corrupted');
  console.log(`ok  ${BIG} x 500 KB messages intact`);

  if (WITH_DB) {
    let count = 0;
    while (count < Math.min(BURST + BIG, 200)) { // history returns the newest 200
      await new Promise(r => setTimeout(r, 1000));
      const res = await fetch(`http://${host}/api/messages/room/room1`);
      const body = await res.json();
      count = (body.messages || []).filter(m => m.userId === run).length;
    }
    console.log(`ok  ${count} messages persisted: ring -> Kafka -> PostgreSQL -> REST`);

    const search = async q => (await fetch(
      `http://${host}/api/messages/room/room1/search?q=${encodeURIComponent(q)}`)).json();
    let r = await search('m7');
    if (!r.messages?.some(m => m.userId === run && m.text === 'm7')) fail('search m7: ' + JSON.stringify(r).slice(0, 200));
    send(sender, `Pineapple on PIZZA ${run}`);
    do {
      await new Promise(done => setTimeout(done, 500));
      r = await search(`pizza pineapple ${run}`);
    } while (r.count === 0);
    if (r.count !== 1) fail('search count ' + r.count);
    console.log('ok  inverted index search finds old and newly saved messages');
  }

  // spam: a blocked phrase earns a timeout and is not delivered
  const spammer = await client();
  const notices = [];
  spammer.ws.addEventListener('message', ({ data }) => {
    if (data.startsWith('42["spam:timeout"')) notices.push(JSON.parse(data.slice(2))[1]);
  });
  const before = sender.got.length;
  const sendAs = message => spammer.ws.send('42' + JSON.stringify(
    ['event:message', { message, room: 'room1', userId: run, userName: 'spammer' }]));
  sendAs('Get FREE...money today');
  await new Promise(done => setTimeout(done, 700)); // notices are limited to 2 a second
  sendAs('an innocent follow-up');
  await new Promise(done => setTimeout(done, 1500));
  if (notices.map(n => n.reason).join() !== 'blocked phrase,timed out') fail('notices ' + JSON.stringify(notices));
  if (sender.got.length !== before) fail('spam was delivered');
  console.log(`ok  spam blocked, ${notices[0].seconds} s timeout applied`);
  spammer.ws.close();
  sender.ws.close();
  console.log('PASS');
})().catch(e => fail(e.stack));
