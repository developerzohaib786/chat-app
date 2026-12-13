"use client";

import Link from "next/link";
import { useEffect, useRef, useState, type FormEvent } from "react";
import { API_URL, ROOMS, fetchStats, type InstanceStats } from "@/lib/api";
import type { Job, Report } from "./load.worker";

const WORKERS = 4;
const SOCKETS_PER_WORKER = 3; // spread over the backend replicas by the load balancer
const COUNTERS = ["received", "published", "queued", "saved", "blocked", "failed"] as const;
type Counter = (typeof COUNTERS)[number];

const LABEL: Record<Counter, string> = {
  received: "Accepted by servers",
  published: "Published to Redis",
  queued: "Queued in Kafka",
  saved: "Saved to PostgreSQL",
  blocked: "Blocked as spam",
  failed: "Failed",
};

type Run = { total: number; startedAt: number; base: InstanceStats[]; seconds: Partial<Record<Counter, number>> };

const fmt = (n: number) => Math.round(n).toLocaleString("en-US");

/** Growth of a counter since the test started, summed over all instances. */
function since(now: InstanceStats[], base: InstanceStats[], get: (s: InstanceStats) => number) {
  return now.reduce((sum, s) => {
    const before = base.find((b) => b.id === s.id);
    return sum + get(s) - (before ? get(before) : 0);
  }, 0);
}

export default function LoadTest() {
  const [text, setText] = useState("Hello from the load test");
  const [total, setTotal] = useState(1_000_000);
  const [stats, setStats] = useState<InstanceStats[]>([]);
  const [run, setRun] = useState<Run | null>(null);
  const [sent, setSent] = useState(0);
  const [sending, setSending] = useState(false);
  const [error, setError] = useState("");
  const workers = useRef<Worker[]>([]);
  const runRef = useRef<Run | null>(null);

  useEffect(() => {
    let alive = true;
    let timer: ReturnType<typeof setTimeout>;
    async function poll() {
      try {
        const now = await fetchStats();
        if (!alive) return;
        setStats(now);
        const current = runRef.current;
        if (current) {
          const elapsed = (Date.now() - current.startedAt) / 1000;
          const failed = since(now, current.base, (s) => s.failed);
          const seconds = { ...current.seconds };
          for (const c of ["received", "published", "queued", "saved"] as const)
            if (seconds[c] === undefined && since(now, current.base, (s) => s[c]) + failed >= current.total)
              seconds[c] = elapsed;
          runRef.current = { ...current, seconds };
          setRun(runRef.current);
        }
      } catch (e) {
        if (alive) setError(`No statistics from ${API_URL}: ${(e as Error).message}`);
      }
      if (alive) timer = setTimeout(poll, 1000);
    }
    poll();
    return () => {
      alive = false;
      clearTimeout(timer);
      workers.current.forEach((w) => w.terminate());
    };
  }, []);

  async function start(e: FormEvent) {
    e.preventDefault();
    setError("");
    setSent(0);
    setSending(true);
    let base: InstanceStats[];
    try {
      base = await fetchStats();
    } catch (err) {
      setError(`Cannot reach ${API_URL}: ${(err as Error).message}`);
      setSending(false);
      return;
    }
    runRef.current = { total, startedAt: Date.now(), base, seconds: {} };
    setRun(runRef.current);

    const progress = new Array<number>(WORKERS).fill(0);
    let running = WORKERS;
    const share = Math.ceil(total / WORKERS);
    workers.current.forEach((w) => w.terminate());
    workers.current = progress.map((_, i) => {
      const worker = new Worker(new URL("./load.worker.ts", import.meta.url));
      worker.onmessage = ({ data }: MessageEvent<Report>) => {
        progress[i] = data.sent;
        setSent(progress.reduce((a, b) => a + b, 0));
        if (data.error) setError(data.error);
        if (data.done && --running === 0) setSending(false);
      };
      worker.postMessage({
        url: API_URL,
        text: text.trim(),
        rooms: ROOMS,
        first: i * share,
        count: Math.max(0, Math.min(share, total - i * share)),
        sockets: SOCKETS_PER_WORKER,
      } satisfies Job);
      return worker;
    });
  }

  const base = run?.base ?? stats;
  const count = (c: Counter) => (run ? since(stats, base, (s) => s[c]) : 0);
  const rate = (c: Counter) => {
    const secs = run?.seconds[c];
    return secs ? `${fmt(run.total / secs)}/s, done in ${secs.toFixed(1)} s` : "";
  };

  return (
    <main className="loadtest">
      <header>
        <h1>Load test</h1>
        <Link href="/">Back to chat</Link>
      </header>

      <form onSubmit={start}>
        <input aria-label="Message" placeholder="Message to send" value={text} maxLength={500} onChange={(e) => setText(e.target.value)} />
        <input aria-label="Number of requests" type="number" min={1000} max={1000000} step={1000} value={total} onChange={(e) => setTotal(Number(e.target.value))} />
        <button disabled={sending || !text.trim() || total < 1}>
          {sending ? "Sending…" : `Test ${fmt(total)} message requests`}
        </button>
      </form>
      {error && <div className="notice error">{error}</div>}

      <div className="cards">
        <div className="card">
          <span>Sent by this browser</span>
          <b>{fmt(sent)}</b>
        </div>
        {COUNTERS.map((c) => (
          <div className="card" key={c}>
            <span>{LABEL[c]}</span>
            <b>{fmt(count(c))}</b>
            <span>{rate(c)}</span>
          </div>
        ))}
      </div>

      <div className="scroll">
        <table>
          <thead>
            <tr>
              <th>Backend instance ({stats.length})</th>
              <th>Accepted</th>
              <th>Saved</th>
              <th>Waiting in ring</th>
            </tr>
          </thead>
          <tbody>
            {[...stats]
              .sort((a, b) => a.id.localeCompare(b.id))
              .map((s) => (
                <tr key={s.id}>
                  <td>{s.id}</td>
                  <td>{fmt(run ? since([s], base, (x) => x.received) : 0)}</td>
                  <td>{fmt(run ? since([s], base, (x) => x.saved) : 0)}</td>
                  <td>{fmt(s.backlog)}</td>
                </tr>
              ))}
          </tbody>
        </table>
      </div>

      <p className="hint">Messages accepted per room during this test</p>
      <div className="tiles">
        {ROOMS.map((room, i) => {
          const n = run ? since(stats, base, (s) => s.rooms[i] ?? 0) : 0;
          return (
            <div key={room} className={n > 0 ? "tile hit" : "tile"}>
              <span>#{room}</span>
              <b>{fmt(n)}</b>
            </div>
          );
        })}
      </div>
    </main>
  );
}
