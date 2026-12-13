"use client";

import { useState } from "react";
import type { Message, User } from "@/lib/api";
import { useChat } from "@/lib/useChat";
import { Composer } from "./Composer";
import { MessageList } from "./MessageList";
import { SearchPanel } from "./SearchPanel";

export function ChatRoom({ user, room }: { user: User; room: string }) {
  const { connected, messages, error, send, timeout, secondsLeft, hasOlder, loadingOlder, loadOlder } =
    useChat(user, room);
  const [replyTo, setReplyTo] = useState<Message>();
  const [searching, setSearching] = useState(false);

  return (
    <>
      <section className="chat">
        <header>
          <h1>#{room}</h1>
          <span className={connected ? "status on" : "status"}>{connected ? "Connected" : "Connecting…"}</span>
          <button className="secondary" onClick={() => setSearching(!searching)}>
            Search
          </button>
        </header>
        {error && <div className="notice error">{error}</div>}
        <MessageList
          key={room}
          messages={messages}
          userId={user.id}
          onReply={setReplyTo}
          hasOlder={hasOlder}
          loadingOlder={loadingOlder}
          onLoadOlder={loadOlder}
        />
        {timeout && (
          <div className="notice timeout" role="alert">
            Spam detected ({timeout.reason}). You can send again in {secondsLeft} s.
          </div>
        )}
        <Composer
          disabled={!connected || !!timeout}
          replyTo={replyTo}
          onCancelReply={() => setReplyTo(undefined)}
          onSend={(text, attachment) => {
            send(text, attachment, replyTo);
            setReplyTo(undefined);
          }}
        />
      </section>
      {searching && <SearchPanel room={room} userId={user.id} onClose={() => setSearching(false)} />}
    </>
  );
}
