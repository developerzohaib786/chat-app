"use client";

import { useCallback, useEffect, useRef, useState } from "react";
import { io, type Socket } from "socket.io-client";
import { API_URL, PAGE, fetchHistory, toMessage, type Attachment, type Message, type User } from "./api";

export type Timeout = { reason: string; until: number };

const SHOWN = 500; // a busy room must not grow the page without limit

export function useChat(user: User, room: string) {
  const socketRef = useRef<Socket | null>(null);
  const [connected, setConnected] = useState(false);
  const [messages, setMessages] = useState<Message[]>([]);
  const [error, setError] = useState("");
  const [hasOlder, setHasOlder] = useState(false);
  const [loadingOlder, setLoadingOlder] = useState(false);
  const abortRef = useRef<AbortController | null>(null);
  const [timeout, setSpamTimeout] = useState<Timeout | null>(null);
  const [secondsLeft, setSecondsLeft] = useState(0);

  useEffect(() => {
    // the C server speaks WebSocket only, no long polling
    const socket = io(API_URL, { transports: ["websocket"] });
    socketRef.current = socket;
    const abort = new AbortController();
    abortRef.current = abort;
    setMessages([]);
    setHasOlder(false);
    setLoadingOlder(false);
    setError("");

    socket.on("connect", () => {
      setConnected(true);
      socket.emit("join:room", { room });
    });
    socket.on("disconnect", () => setConnected(false));
    socket.on("connect_error", () => setError(`Cannot reach the server at ${API_URL}`));

    socket.on("room:joined", () => {
      setError("");
      fetchHistory(room, abort.signal)
        .then((history) => {
          setHasOlder(history.length === PAGE);
          const saved = new Set(history.map((m) => `${m.userId}\n${m.text}`));
          // keep what arrived live while the history was loading
          setMessages((live) => [...history, ...live.filter((m) => !saved.has(`${m.userId}\n${m.text}`))]);
        })
        .catch((e) => !abort.signal.aborted && setError(`History unavailable: ${e.message}`));
    });
    socket.on("room:error", (e: { message: string }) => setError(e.message));

    socket.on("message", (payload: string) => {
      const raw = JSON.parse(payload);
      if (raw.room === room) setMessages((all) => [...all, toMessage(raw)].slice(-Math.max(SHOWN, all.length)));
    });

    socket.on("spam:timeout", (t: { reason: string; seconds: number }) => {
      setSecondsLeft(t.seconds);
      // "timed out" only repeats an earlier verdict, so keep the original reason
      setSpamTimeout((old) => ({
        reason: t.reason === "timed out" && old ? old.reason : t.reason,
        until: Date.now() + t.seconds * 1000,
      }));
    });

    return () => {
      abort.abort();
      socket.disconnect();
    };
  }, [room]);

  useEffect(() => {
    if (!timeout) return;
    const tick = () => {
      const left = Math.ceil((timeout.until - Date.now()) / 1000);
      setSecondsLeft(Math.max(0, left));
      if (left <= 0) setSpamTimeout(null);
    };
    tick();
    const timer = setInterval(tick, 500);
    return () => clearInterval(timer);
  }, [timeout]);

  const send = useCallback(
    (message: string, attachment: Attachment = {}, replyTo?: Message) => {
      // no optimistic echo: a message appears only once the server accepts it
      socketRef.current?.emit("event:message", {
        message,
        room,
        userId: user.id,
        userName: user.name,
        ...attachment,
        ...(replyTo && { replyToId: replyTo.id, replyToText: replyTo.text.slice(0, 120) }),
      });
    },
    [room, user],
  );

  // live messages have no id yet, so page back from the oldest saved one
  const oldest = messages.find((m) => m.id)?.id;

  const loadOlder = useCallback(async () => {
    const signal = abortRef.current?.signal; // aborted when the room changes
    if (!oldest || !signal) return;
    setLoadingOlder(true);
    try {
      const older = await fetchHistory(room, signal, oldest);
      if (signal.aborted) return;
      setMessages((all) => [...older, ...all]);
      setHasOlder(older.length === PAGE);
      setError("");
    } catch (e) {
      if (!signal.aborted) setError(`Could not load older messages: ${(e as Error).message}`);
    }
    if (!signal.aborted) setLoadingOlder(false);
  }, [room, oldest]);

  return {
    connected, messages, error, send, timeout, secondsLeft,
    hasOlder: hasOlder && !!oldest, loadingOlder, loadOlder,
  };
}
