// Ponte na nuvem entre o app Remote Control (celular) e o PC.
//
// O PC e o celular abrem uma conexão WebSocket para cá (saindo da rede deles, então não precisa de IP fixo
// nem de porta aberta no roteador). A ponte só repassa bytes: quem confere a assinatura de cada pedido
// continua sendo o PC, com a chave de pareamento, que nunca passa por aqui.
//
// Conexões:
//   /agent   o PC. Cabeçalho X-Agent-Secret: 64 letras hex, derivadas da chave de pareamento
//            (HMAC-SHA256(chave, "relay-agent")). O endereço do PC aqui é sha256(segredo), em hex, 32 letras.
//            Quem não tem a chave não consegue se passar pelo PC.
//   /client  o celular. Cabeçalho X-Route-Id: o endereço do PC (32 letras hex), que o app calcula com a chave.
//   Se a variável RELAY_TOKEN existir, os dois também precisam mandar X-Relay-Token com o mesmo valor.
//
// Mensagens de texto (JSON):
//   PC -> ponte:      {"t":"info", "lan":[IPs], "port":8765, "name":"PC", "version":"1.2.3"}
//   ponte -> celular: {"t":"agent", "online":true|false, "info":{...}, "same_network":true|false}
//   qualquer um:      {"t":"ping"}  ->  {"t":"pong"}
//
// Mensagens binárias: [op:1][canal:4, big-endian][dados]. Cada canal é uma conexão TCP dentro do túnel.
//   1 abrir   (celular -> PC)  dados: [porta:1]  0 = API, 1 = streaming da tela
//   2 dados   (os dois sentidos)
//   3 fechar  (os dois sentidos)
// O celular escolhe os números dos canais dele; a ponte troca por números únicos do lado do PC.

'use strict';

const http = require('http');
const crypto = require('crypto');
const { WebSocketServer, WebSocket } = require('ws');

const PORT = process.env.PORT ? Number(process.env.PORT) : 8080;
const TOKEN = process.env.RELAY_TOKEN || '';

const OP_OPEN = 1;
const OP_DATA = 2;
const OP_CLOSE = 3;

const MAX_CLIENTS_PER_AGENT = 16;
const MAX_CHANNELS_PER_CLIENT = 64;
const HIGH_WATER = 4 * 1024 * 1024; // acima disso, segura quem está mandando

/** Endereço do PC -> { ws, info, ip, clients:Set, channels:Map(agentCh -> {client, ch}), nextCh } */
const agents = new Map();

function log(...args) {
  console.log(new Date().toISOString(), ...args);
}

function short(id) {
  return id.slice(0, 6);
}

function clientIp(req) {
  const real = req.headers['x-real-ip'];
  if (typeof real === 'string' && real) return real.trim();
  const xff = req.headers['x-forwarded-for'];
  if (typeof xff === 'string' && xff) return xff.split(',')[0].trim();
  return req.socket.remoteAddress || '';
}

function sameToken(given) {
  if (!TOKEN) return true;
  const a = Buffer.from(String(given || ''));
  const b = Buffer.from(TOKEN);
  return a.length === b.length && crypto.timingSafeEqual(a, b);
}

function frame(op, ch, payload) {
  const b = Buffer.allocUnsafe(5 + (payload ? payload.length : 0));
  b[0] = op;
  b.writeUInt32BE(ch >>> 0, 1);
  if (payload) payload.copy(b, 5);
  return b;
}

function sendJson(ws, obj) {
  if (ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify(obj));
}

/** Manda para dst; se dst está engasgado, para de ler src até dst esvaziar. */
function forward(src, dst, data) {
  if (dst.readyState !== WebSocket.OPEN) return;
  dst.send(data);
  if (dst.bufferedAmount > HIGH_WATER && !src.held) {
    src.held = true;
    src.pause();
    const release = () => {
      if (!src.held) return;
      src.held = false;
      src.resume();
    };
    dst._socket.once('drain', release);
    dst.once('close', release);
  }
}

function agentStatus(agent, client) {
  return {
    t: 'agent',
    online: !!agent,
    info: agent ? agent.info : null,
    same_network: !!agent && !!client.ip && agent.ip === client.ip,
  };
}

// ---- PC ----

function onAgent(ws, req, secret) {
  const id = crypto.createHash('sha256').update(secret).digest('hex').slice(0, 32);
  const old = agents.get(id);
  if (old) {
    log('pc', short(id), 'reconectou; fechando a conexão antiga');
    old.ws.close(4000, 'replaced');
    dropAgent(old, false);
  }
  const agent = { id, ws, info: {}, ip: clientIp(req), clients: old ? old.clients : new Set(), channels: new Map(), nextCh: 1 };
  agents.set(id, agent);
  log('pc', short(id), 'online', `(${agents.size} PCs)`);
  for (const c of agent.clients) {
    c.agent = agent;
    sendJson(c.ws, agentStatus(agent, c));
  }

  ws.on('message', (data, isBinary) => {
    if (!isBinary) {
      let m;
      try {
        m = JSON.parse(data.toString('utf8'));
      } catch {
        return;
      }
      if (m.t === 'ping') sendJson(ws, { t: 'pong' });
      else if (m.t === 'info') {
        agent.info = {
          lan: Array.isArray(m.lan) ? m.lan.filter((x) => typeof x === 'string').slice(0, 16) : [],
          port: Number(m.port) || 8765,
          name: String(m.name || '').slice(0, 64),
          version: String(m.version || '').slice(0, 32),
        };
        for (const c of agent.clients) sendJson(c.ws, agentStatus(agent, c));
      }
      return;
    }
    if (data.length < 5) return;
    const op = data[0];
    const ach = data.readUInt32BE(1);
    const route = agent.channels.get(ach);
    if (!route) {
      if (op !== OP_CLOSE) ws.send(frame(OP_CLOSE, ach));
      return;
    }
    if (op === OP_DATA) {
      forward(ws, route.client.ws, frame(OP_DATA, route.ch, data.subarray(5)));
    } else if (op === OP_CLOSE) {
      agent.channels.delete(ach);
      route.client.channels.delete(route.ch);
      forward(ws, route.client.ws, frame(OP_CLOSE, route.ch));
    }
  });

  ws.on('close', () => {
    if (agents.get(id) === agent) {
      agents.delete(id);
      dropAgent(agent, true);
      log('pc', short(id), 'offline', `(${agents.size} PCs)`);
    }
  });
}

/**
 * O PC caiu: fecha os canais dos celulares e avisa que está offline.
 * Com toWaiting, os celulares ficam esperando o PC voltar.
 */
function dropAgent(agent, toWaiting) {
  for (const [, route] of agent.channels) {
    route.client.channels.delete(route.ch);
    if (route.client.ws.readyState === WebSocket.OPEN) route.client.ws.send(frame(OP_CLOSE, route.ch));
  }
  agent.channels.clear();
  for (const c of agent.clients) {
    if (c.agent === agent) {
      c.agent = null;
      sendJson(c.ws, agentStatus(null, c));
    }
    if (toWaiting && c.ws.readyState === WebSocket.OPEN) {
      if (!waiting.has(agent.id)) waiting.set(agent.id, new Set());
      waiting.get(agent.id).add(c);
    }
  }
  if (toWaiting) agent.clients.clear();
}

// ---- celular ----

/** Endereço do PC -> celulares esperando o PC aparecer. */
const waiting = new Map();

function onClient(ws, req, id) {
  const client = { ws, id, ip: clientIp(req), agent: null, channels: new Map() };
  let agent = agents.get(id);
  if (agent && agent.clients.size >= MAX_CLIENTS_PER_AGENT) {
    ws.close(4029, 'too many clients');
    return;
  }
  if (agent) {
    agent.clients.add(client);
    client.agent = agent;
  } else {
    // Fica esperando: quando o PC conectar, ele recebe a lista de celulares.
    if (!waiting.has(id)) waiting.set(id, new Set());
    waiting.get(id).add(client);
  }
  sendJson(ws, agentStatus(client.agent, client));

  ws.on('message', (data, isBinary) => {
    if (!isBinary) {
      let m;
      try {
        m = JSON.parse(data.toString('utf8'));
      } catch {
        return;
      }
      if (m.t === 'ping') sendJson(ws, { t: 'pong' });
      return;
    }
    if (data.length < 5) return;
    const op = data[0];
    const ch = data.readUInt32BE(1);
    const a = client.agent;
    if (op === OP_OPEN) {
      if (!a || client.channels.has(ch) || client.channels.size >= MAX_CHANNELS_PER_CLIENT) {
        ws.send(frame(OP_CLOSE, ch));
        return;
      }
      let ach = a.nextCh;
      while (a.channels.has(ach)) ach = (ach + 1) >>> 0 || 1;
      a.nextCh = (ach + 1) >>> 0 || 1;
      a.channels.set(ach, { client, ch });
      client.channels.set(ch, ach);
      forward(ws, a.ws, frame(OP_OPEN, ach, data.subarray(5, 6)));
      return;
    }
    const ach = client.channels.get(ch);
    if (ach === undefined || !a) {
      if (op !== OP_CLOSE) ws.send(frame(OP_CLOSE, ch));
      return;
    }
    if (op === OP_DATA) {
      forward(ws, a.ws, frame(OP_DATA, ach, data.subarray(5)));
    } else if (op === OP_CLOSE) {
      client.channels.delete(ch);
      a.channels.delete(ach);
      forward(ws, a.ws, frame(OP_CLOSE, ach));
    }
  });

  ws.on('close', () => {
    const a = client.agent;
    if (a) {
      for (const [, ach] of client.channels) {
        a.channels.delete(ach);
        if (a.ws.readyState === WebSocket.OPEN) a.ws.send(frame(OP_CLOSE, ach));
      }
      a.clients.delete(client);
    }
    client.channels.clear();
    const w = waiting.get(id);
    if (w) {
      w.delete(client);
      if (!w.size) waiting.delete(id);
    }
  });
}

// Quando um PC conecta, pega os celulares que estavam esperando por ele.
function adoptWaiting(agent) {
  const w = waiting.get(agent.id);
  if (!w) return;
  waiting.delete(agent.id);
  for (const c of w) {
    if (c.ws.readyState !== WebSocket.OPEN) continue;
    agent.clients.add(c);
    c.agent = agent;
    sendJson(c.ws, agentStatus(agent, c));
  }
}

// ---- servidor ----

const server = http.createServer((req, res) => {
  if (req.url === '/' || req.url === '/health') {
    res.writeHead(200, { 'content-type': 'application/json' });
    res.end(JSON.stringify({ ok: true, service: 'remote-control-relay' }));
    return;
  }
  res.writeHead(404, { 'content-type': 'application/json' });
  res.end(JSON.stringify({ ok: false }));
});

const wss = new WebSocketServer({ noServer: true, maxPayload: 2 * 1024 * 1024, perMessageDeflate: false });

server.on('upgrade', (req, socket, head) => {
  const path = (req.url || '').split('?')[0];
  const reject = (code, text) => {
    socket.write(`HTTP/1.1 ${code} ${text}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
    socket.destroy();
  };
  if (!sameToken(req.headers['x-relay-token'])) return reject(401, 'Unauthorized');
  if (path === '/agent') {
    const secret = String(req.headers['x-agent-secret'] || '');
    if (!/^[0-9a-f]{64}$/.test(secret)) return reject(400, 'Bad Request');
    wss.handleUpgrade(req, socket, head, (ws) => {
      onAgent(ws, req, secret);
      adoptWaiting(agents.get(crypto.createHash('sha256').update(secret).digest('hex').slice(0, 32)));
      alive(ws);
    });
  } else if (path === '/client') {
    const id = String(req.headers['x-route-id'] || '');
    if (!/^[0-9a-f]{32}$/.test(id)) return reject(400, 'Bad Request');
    wss.handleUpgrade(req, socket, head, (ws) => {
      onClient(ws, req, id);
      alive(ws);
    });
  } else {
    reject(404, 'Not Found');
  }
});

// Derruba conexões mortas (celular que perdeu o sinal, PC que dormiu).
function alive(ws) {
  ws.isAlive = true;
  ws.on('pong', () => (ws.isAlive = true));
  ws.on('message', () => (ws.isAlive = true));
  ws.on('error', () => {});
}

const heartbeat = setInterval(() => {
  for (const ws of wss.clients) {
    if (!ws.isAlive) {
      ws.terminate();
      continue;
    }
    ws.isAlive = false;
    try {
      ws.ping();
    } catch {
      // fechando
    }
  }
}, 30000);

server.listen(PORT, () => log(`ponte ouvindo na porta ${PORT}${TOKEN ? ' (com token)' : ''}`));

function shutdown() {
  clearInterval(heartbeat);
  for (const ws of wss.clients) ws.close(1001, 'restarting');
  server.close(() => process.exit(0));
  setTimeout(() => process.exit(0), 3000).unref();
}
process.on('SIGTERM', shutdown);
process.on('SIGINT', shutdown);

module.exports = { server };
