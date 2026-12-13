/* Sends chat messages as fast as the server takes them, off the UI thread.
 * One worker drives several WebSockets, speaking Engine.IO by hand to keep the
 * per-message cost low. */

export type Job = {
  url: string;
  text: string;
  rooms: string[];
  first: number; // number of this worker's first message
  count: number;
  sockets: number;
};
export type Report = { sent: number; done: boolean; error?: string };

const HIGH_WATER = 1_000_000; // bytes waiting in the browser's send buffer
const CHUNK = 500;

self.onmessage = ({ data: job }: MessageEvent<Job>) => {
  const url = job.url.replace(/^http/, "ws") + "/socket.io/?EIO=4&transport=websocket";
  let sent = 0;
  let next = 0;
  let finished = false;
  const sockets: WebSocket[] = [];

  const report = (done: boolean, error?: string) => postMessage({ sent, done, error } satisfies Report);

  function stop(error?: string) {
    if (finished) return;
    finished = true;
    report(true, error);
    sockets.forEach((ws) => ws.close());
  }

  function pump(ws: WebSocket) {
    if (finished) return;
    for (let i = 0; i < CHUNK && next < job.count && ws.bufferedAmount < HIGH_WATER; i++, next++) {
      const n = job.first + next;
      ws.send(
        "42" +
          JSON.stringify([
            "event:message",
            // numbered, so the spam filter does not see one repeated message
            { message: `${job.text} #${n}`, room: job.rooms[n % job.rooms.length], userId: "loadtest", userName: "Load test" },
          ]),
      );
      sent++;
    }
    if (next < job.count) setTimeout(() => pump(ws), 4);
  }

  for (let i = 0; i < job.sockets; i++) {
    const ws = new WebSocket(url);
    sockets.push(ws);
    ws.onmessage = ({ data }) => {
      if (data[0] === "0") ws.send("40");
      else if (data === "2") ws.send("3");
      else if (data.startsWith("40")) pump(ws);
    };
    ws.onclose = () => stop("The server closed a connection during the test");
  }

  const timer = setInterval(() => {
    if (finished) return clearInterval(timer);
    // closing only after the buffers are empty, so nothing is cut off
    if (next >= job.count && sockets.every((ws) => ws.bufferedAmount === 0)) stop();
    else report(false);
  }, 250);
};
