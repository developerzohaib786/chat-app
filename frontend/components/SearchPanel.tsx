"use client";

import { useEffect, useState } from "react";
import { searchMessages, type Message } from "@/lib/api";
import { MessageBubble } from "./MessageList";

type Result = { total: number; messages: Message[] };

export function SearchPanel({ room, userId, onClose }: { room: string; userId: string; onClose: () => void }) {
  const [query, setQuery] = useState("");
  const [result, setResult] = useState<Result | null>(null);
  const [error, setError] = useState("");

  useEffect(() => {
    setResult(null);
    setError("");
    if (!query.trim()) return;
    const abort = new AbortController();
    const timer = setTimeout(() => {
      searchMessages(room, query, abort.signal)
        .then(setResult)
        .catch((e) => !abort.signal.aborted && setError(e.message));
    }, 300); // wait until typing pauses
    return () => {
      clearTimeout(timer);
      abort.abort();
    };
  }, [room, query]);

  return (
    <aside className="search">
      <header>
        <h2>Search #{room}</h2>
        <button className="link" onClick={onClose}>
          Close
        </button>
      </header>
      <input autoFocus aria-label="Search words" placeholder="Words to find" value={query} onChange={(e) => setQuery(e.target.value)} />
      {error && <div className="notice error">{error}</div>}
      {result && (
        <p className="count">
          {result.total} match{result.total === 1 ? "" : "es"}
          {result.total > result.messages.length && `, showing the newest ${result.messages.length}`}
        </p>
      )}
      <div className="results">
        {result?.messages.map((m) => <MessageBubble key={m.key} message={m} mine={m.userId === userId} />)}
      </div>
    </aside>
  );
}
