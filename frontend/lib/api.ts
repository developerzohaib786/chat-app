export const API_URL = process.env.NEXT_PUBLIC_API_URL || "http://localhost:3001";
// same default as the backend: room1..room100
export const ROOMS = process.env.NEXT_PUBLIC_ROOMS
  ? process.env.NEXT_PUBLIC_ROOMS.split(",").map((r) => r.trim()).filter(Boolean)
  : Array.from({ length: 100 }, (_, i) => `room${i + 1}`);

export type User = { id: string; name: string };

export type Attachment = { imageUrl?: string; videoUrl?: string; rawFileUrl?: string };

/** One shape for both saved messages (REST) and live ones (Socket.IO). */
export type Message = Attachment & {
  key: string;
  id?: string; // only saved messages have an id
  text: string;
  userId: string;
  userName: string;
  createdAt?: string;
  replyToText?: string;
};

type Raw = Record<string, string | null | undefined>;

let liveCounter = 0;

export function toMessage(raw: Raw): Message {
  return {
    key: raw.id ?? `live-${++liveCounter}`,
    id: raw.id ?? undefined,
    text: raw.text ?? raw.message ?? "",
    userId: raw.userId ?? "anonymous",
    userName: raw.userName ?? "Anonymous",
    // the database stores UTC; live messages are stamped on arrival
    createdAt: raw.createdAt ?? new Date().toISOString(),
    replyToText: raw.replyToText ?? undefined,
    imageUrl: raw.imageUrl ?? undefined,
    videoUrl: raw.videoUrl ?? undefined,
    rawFileUrl: raw.rawFileUrl ?? undefined,
  };
}

async function request(path: string, init?: RequestInit) {
  const res = await fetch(API_URL + path, init);
  const body = await res.json().catch(() => null);
  if (!res.ok || !body) throw new Error(body?.message ?? body?.error ?? `Request failed (${res.status})`);
  return body;
}

const roomPath = (room: string) => `/api/messages/room/${encodeURIComponent(room)}`;

export async function fetchHistory(room: string, signal?: AbortSignal): Promise<Message[]> {
  const body = await request(roomPath(room), { signal });
  return (body.messages as Raw[]).map(toMessage);
}

/** Served by the inverted index; returns the newest 50 matches. */
export async function searchMessages(room: string, query: string, signal?: AbortSignal) {
  const body = await request(`${roomPath(room)}/search?q=${encodeURIComponent(query)}`, { signal });
  return { total: body.count as number, messages: (body.messages as Raw[]).map(toMessage) };
}

/** Counters of one backend instance since it started. */
export type InstanceStats = {
  id: string;
  received: number;
  blocked: number;
  published: number;
  queued: number;
  saved: number;
  failed: number;
  backlog: number;
  rooms: number[];
};

export async function fetchStats(): Promise<InstanceStats[]> {
  return (await request("/api/stats", { cache: "no-store" })).instances;
}

export async function uploadFile(file: File): Promise<Attachment> {
  const form = new FormData();
  form.append("file", file);
  const body = await request("/api/cloudinary/upload", { method: "POST", body: form });
  if (file.type.startsWith("image/")) return { imageUrl: body.url };
  if (file.type.startsWith("video/")) return { videoUrl: body.url };
  return { rawFileUrl: body.url };
}
