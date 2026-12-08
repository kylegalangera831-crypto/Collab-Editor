const { WebSocketServer } = require("ws");

const PORT = process.env.PORT || 8080;
const wss = new WebSocketServer({ port: PORT });
const rooms = new Map();

function makeCode() {
  return Math.random().toString(36).substring(2, 8).toUpperCase();
}

function broadcast(room, sender, data) {
  const payload = JSON.stringify(data);
  for (const client of room.clients) {
    if (client !== sender && client.readyState === 1) {
      client.send(payload);
    }
  }
}

wss.on("connection", (ws) => {
  const id = Math.random().toString(36).substring(2, 10);
  let currentRoom = null;

  ws.on("message", (raw) => {
    let msg;
    try {
      msg = JSON.parse(raw.toString());
    } catch {
      return;
    }

    if (msg.type === "create") {
      const code = makeCode();
      const room = { code, clients: new Set([ws]), objects: new Map() };
      rooms.set(code, room);
      currentRoom = room;
      ws.send(JSON.stringify({ type: "joined", id, room: code, isHost: true }));
    } else if (msg.type === "join") {
      const code = String(msg.room || "").toUpperCase();
      const room = rooms.get(code);
      if (!room) return;
      room.clients.add(ws);
      currentRoom = room;
      ws.send(JSON.stringify({ type: "joined", id, room: code, isHost: false }));
      broadcast(room, ws, { type: "peer_join", id, name: msg.name || "Builder" });
      for (const [uuid, data] of room.objects.entries()) {
        ws.send(JSON.stringify({ type: "obj_add", uuid, data }));
      }
    } else if (currentRoom) {
      msg.id = id;
      if (msg.type === "obj_add" || msg.type === "obj_mod") {
        currentRoom.objects.set(msg.uuid, msg.data);
      } else if (msg.type === "obj_del") {
        currentRoom.objects.delete(msg.uuid);
      }
      broadcast(currentRoom, ws, msg);
    }
  });

  ws.on("close", () => {
    if (!currentRoom) return;
    currentRoom.clients.delete(ws);
    broadcast(currentRoom, ws, { type: "peer_leave", id });
    if (currentRoom.clients.size === 0) {
      rooms.delete(currentRoom.code);
    }
  });
});

console.log(`Live Editor Collab server running on port ${PORT}`);
