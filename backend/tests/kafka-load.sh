#!/bin/sh
# Writes messages straight into Kafka and times how long they take to reach
# PostgreSQL. Run from the folder with the compose file:
#   sh backend/tests/kafka-load.sh [messages]
set -eu
export MSYS_NO_PATHCONV=1  # Git Bash on Windows: leave container paths alone
TOTAL=${1:-1000000}

saved() {
    docker compose exec -T db psql -U postgres -d chat -Atc \
        "SELECT count(*) FROM \"Message\" WHERE \"userId\" = 'loadtest'" </dev/null
}

before=$(saved)
start=$(date +%s)
echo "sending $TOTAL messages to Kafka..."
awk -v n="$TOTAL" 'BEGIN {
    for (i = 0; i < n; i++) {
        room = "room" (i % 100 + 1)
        printf "%s|{\"message\":\"kafka test #%d\",\"room\":\"%s\",\"userId\":\"loadtest\",\"userName\":\"Kafka test\"}\n", room, i, room
    }
}' | docker compose exec -T kafka /opt/kafka/bin/kafka-console-producer.sh \
        --bootstrap-server localhost:9092 --topic MESSAGES \
        --property parse.key=true --property 'key.separator=|'
echo "all sent after $(($(date +%s) - start)) s, waiting for the database..."

done_count=0
idle=0
while [ "$done_count" -lt "$TOTAL" ]; do
    sleep 2
    now=$(($(saved) - before))
    if [ "$now" -eq "$done_count" ]; then idle=$((idle + 2)); else idle=0; fi
    done_count=$now
    echo "  saved $done_count / $TOTAL"
    if [ "$idle" -ge 60 ]; then echo "STOPPED: nothing new saved for 60 s"; exit 1; fi
done
echo "saved all $TOTAL messages in $(($(date +%s) - start)) s"
