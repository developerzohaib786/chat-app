"use client";

import Link from "next/link";
import { useEffect, useState, type FormEvent } from "react";
import { ChatRoom } from "@/components/ChatRoom";
import { ROOMS, type User } from "@/lib/api";

export default function Home() {
  const [user, setUser] = useState<User | null>(null);
  const [name, setName] = useState("");
  const [room, setRoom] = useState(ROOMS[0]);

  // per tab, so two tabs can act as two different users
  useEffect(() => {
    const saved = sessionStorage.getItem("chat-user");
    if (saved) setUser(JSON.parse(saved));
  }, []);

  function join(e: FormEvent) {
    e.preventDefault();
    if (!name.trim()) return;
    const next = { id: `u-${Math.random().toString(36).slice(2, 10)}`, name: name.trim() };
    sessionStorage.setItem("chat-user", JSON.stringify(next));
    setUser(next);
  }

  if (!user)
    return (
      <main className="login">
        <form onSubmit={join}>
          <h1>Join the chat</h1>
          <input autoFocus aria-label="Your name" placeholder="Your name" maxLength={30} value={name} onChange={(e) => setName(e.target.value)} />
          <button disabled={!name.trim()}>Join</button>
        </form>
      </main>
    );

  return (
    <main className="app">
      <nav>
        <h2>Rooms</h2>
        {ROOMS.map((r) => (
          <button key={r} className={r === room ? "room active" : "room"} onClick={() => setRoom(r)}>
            #{r}
          </button>
        ))}
        <Link className="testlink" href="/test">
          Load test
        </Link>
        <div className="me">
          Signed in as <strong>{user.name}</strong>
        </div>
      </nav>
      {/* key: switching rooms starts from a clean state */}
      <ChatRoom key={room} user={user} room={room} />
    </main>
  );
}
