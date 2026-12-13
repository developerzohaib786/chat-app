"use client";

import { useRef, useState, type FormEvent } from "react";
import { uploadFile, type Attachment, type Message } from "@/lib/api";

export function Composer({
  disabled,
  replyTo,
  onCancelReply,
  onSend,
}: {
  disabled: boolean;
  replyTo?: Message;
  onCancelReply: () => void;
  onSend: (text: string, attachment?: Attachment) => void;
}) {
  const [text, setText] = useState("");
  const [uploading, setUploading] = useState(false);
  const [error, setError] = useState("");
  const picker = useRef<HTMLInputElement>(null);

  function submit(e: FormEvent) {
    e.preventDefault();
    if (disabled || !text.trim()) return;
    onSend(text.trim());
    setText("");
  }

  async function attach(file: File) {
    setUploading(true);
    setError("");
    try {
      const attachment = await uploadFile(file);
      // the backend saves only messages that have text, so fall back to the file name
      onSend(text.trim() || file.name, attachment);
      setText("");
    } catch (e) {
      setError(`Upload failed: ${(e as Error).message}`);
    } finally {
      setUploading(false);
      if (picker.current) picker.current.value = "";
    }
  }

  return (
    <div className="composer">
      {replyTo && (
        <div className="replying">
          <span>
            Replying to {replyTo.userName}: {replyTo.text.slice(0, 80)}
          </span>
          <button className="link" onClick={onCancelReply}>
            Cancel
          </button>
        </div>
      )}
      {error && <div className="notice error">{error}</div>}
      <form onSubmit={submit}>
        <input
          type="file"
          ref={picker}
          hidden
          onChange={(e) => e.target.files?.[0] && attach(e.target.files[0])}
        />
        <button type="button" className="secondary" disabled={disabled || uploading} onClick={() => picker.current?.click()}>
          {uploading ? "Uploading…" : "Attach"}
        </button>
        <input
          aria-label="Message"
          placeholder={disabled ? "You cannot send messages right now" : "Type a message"}
          value={text}
          maxLength={4000}
          disabled={disabled}
          onChange={(e) => setText(e.target.value)}
        />
        <button disabled={disabled || !text.trim()}>Send</button>
      </form>
    </div>
  );
}
