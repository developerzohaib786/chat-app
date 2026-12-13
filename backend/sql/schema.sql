-- Final state of the Prisma migrations in the Node service. Idempotent, so it is
-- safe to run against a database the Node service already created.

CREATE TABLE IF NOT EXISTS "Room" (
    "id"        TEXT NOT NULL,
    "name"      TEXT NOT NULL,
    "createdAt" TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP,
    CONSTRAINT "Room_pkey" PRIMARY KEY ("id")
);

CREATE TABLE IF NOT EXISTS "Message" (
    "id"          TEXT NOT NULL,
    "text"        TEXT NOT NULL,
    "roomId"      TEXT NOT NULL,
    "createdAt"   TIMESTAMP(3) NOT NULL DEFAULT CURRENT_TIMESTAMP,
    "userName"    TEXT NOT NULL DEFAULT 'Anonymous',
    "userImage"   TEXT NOT NULL DEFAULT 'https://avatar.iran.liara.run/public/1',
    "userId"      TEXT NOT NULL DEFAULT 'anonymous',
    "imageUrl"    TEXT,
    "rawFileUrl"  TEXT,
    "replyToId"   TEXT,
    "replyToText" TEXT,
    "videoUrl"    TEXT,
    CONSTRAINT "Message_pkey" PRIMARY KEY ("id"),
    CONSTRAINT "Message_roomId_fkey" FOREIGN KEY ("roomId")
        REFERENCES "Room"("id") ON DELETE RESTRICT ON UPDATE CASCADE
);

-- Not in the Node schema, but every history query filters on roomId.
CREATE INDEX IF NOT EXISTS "Message_roomId_createdAt_idx" ON "Message" ("roomId", "createdAt");
