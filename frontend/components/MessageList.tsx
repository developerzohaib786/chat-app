"use client";

import { useEffect, useRef } from "react";
import type { Message } from "@/lib/api";

const time = (iso?: string) =>
  iso ? new Date(iso).toLocaleString([], { dateStyle: "short", timeStyle: "short" }) : "";

// message URLs come from other users: never turn javascript: and friends into links
const safe = (url?: string) => (url && /^https?:\/\//i.test(url) ? url : undefined);

export function MessageBubble({ message, mine }: { message: Message; mine: boolean }) {
  const image = safe(message.imageUrl);
  const video = safe(message.videoUrl);
  const file = safe(message.rawFileUrl);
  return (
    <div className={mine ? "bubble mine" : "bubble"}>
      <div className="meta">
        <strong>{mine ? "You" : message.userName}</strong>
        <span>{time(message.createdAt)}</span>
      </div>
      {message.replyToText && <blockquote>{message.replyToText}</blockquote>}
      {message.text && <p>{message.text}</p>}
      {image && <img src={image} alt="attachment" />}
      {video && <video src={video} controls />}
      {file && (
        <a href={file} target="_blank" rel="noreferrer">
          Open attached file
        </a>
      )}
    </div>
  );
}

export function MessageList({
  messages,
  userId,
  onReply,
}: {
  messages: Message[];
  userId: string;
  onReply: (m: Message) => void;
}) {
  const box = useRef<HTMLDivElement>(null);
  const atBottom = useRef(true);

  // follow new messages unless the reader has scrolled up
  useEffect(() => {
    if (atBottom.current && box.current) box.current.scrollTop = box.current.scrollHeight;
  }, [messages]);

  return (
    <div
      className="messages"
      ref={box}
      onScroll={(e) => {
        const el = e.currentTarget;
        atBottom.current = el.scrollHeight - el.scrollTop - el.clientHeight < 80;
      }}
    >
      {messages.length === 0 && <p className="empty">No messages yet. Say hello.</p>}
      {messages.map((m) => (
        <div key={m.key} className={m.userId === userId ? "row mine" : "row"}>
          <MessageBubble message={m} mine={m.userId === userId} />
          <button className="link" onClick={() => onReply(m)}>
            Reply
          </button>
        </div>
      ))}
    </div>
  );
}
