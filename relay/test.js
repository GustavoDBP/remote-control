// Teste da ponte: um PC de mentira (com um servidor HTTP local) e um celular de mentira.
// Roda com: npm test
'use strict';

const assert = require('assert');
const crypto = require('crypto');
const http = require('http');
const net = require('net');
const { WebSocket } = require('ws');

process.env.PORT = '0';
const { server } = require('./server');

const OP_OPEN = 1, OP_DATA = 2, OP_CLOSE = 3;

function frame(op, ch, payload) {
  const b = Buffer.alloc(5 + (payload ? payload.length : 0));
  b[0] = op;
  b.writeUInt32BE(ch, 1);
  if (payload) payload.copy(b, 5);
  return b;
}

function waitFor(fn, ms = 3000) {
  return new Promise((resolve, reject) => {
    const t0 = Date.now();
    const tick = () => {
      const v = fn();
      if (v) return resolve(v);
      if (Date.now() - t0 > ms) return reject(new Error('tempo esgotado'));
      setTimeout(tick, 10);
    };
    tick();
  });
}

async function main() {
  await new Promise((r) => server.listening ? r() : server.once('listening', r));
  const port = server.address().port;
  const url = `ws://127.0.0.1:${port}`;

  // Servidor HTTP que faz o papel da API do PC.
  const api = http.createServer((req, res) => {
    let body = '';
    req.on('data', (d) => (body += d));
    req.on('end', () => {
      res.setHeader('content-type', 'application/json');
      res.end(JSON.stringify({ path: req.url, body, big: 'x'.repeat(300000) }));
    });
  });
  await new Promise((r) => api.listen(0, '127.0.0.1', r));
  const apiPort = api.address().port;

  const key = 'ABCDEFGHJKLMNPQRSTUVWXYZ';
  const secret = crypto.createHmac('sha256', key).update('relay-agent').digest('hex');
  const routeId = crypto.createHash('sha256').update(secret).digest('hex').slice(0, 32);

  // Celular conecta antes do PC: deve receber online=false e depois online=true.
  const client = new WebSocket(url + '/client', { headers: { 'X-Route-Id': routeId } });
  const statuses = [];
  const chans = new Map(); // canal -> {data:Buffer[], closed}
  client.on('message', (data, isBinary) => {
    if (!isBinary) return statuses.push(JSON.parse(data.toString()));
    const op = data[0], ch = data.readUInt32BE(1);
    const c = chans.get(ch);
    if (!c) return;
    if (op === OP_DATA) c.data.push(Buffer.from(data.subarray(5)));
    if (op === OP_CLOSE) c.closed = true;
  });
  await waitFor(() => statuses.length >= 1);
  assert.strictEqual(statuses[0].online, false);

  // PC de mentira: abre TCP local para cada canal.
  function startAgent() {
    const agent = new WebSocket(url + '/agent', { headers: { 'X-Agent-Secret': secret } });
    const socks = new Map();
    agent.on('open', () => agent.send(JSON.stringify({ t: 'info', lan: ['192.168.0.10'], port: 8765, name: 'PC', version: '1.2.3' })));
    agent.on('message', (data, isBinary) => {
      if (!isBinary) return;
      const op = data[0], ch = data.readUInt32BE(1);
      if (op === OP_OPEN) {
        const s = net.connect(apiPort, '127.0.0.1');
        socks.set(ch, s);
        s.on('data', (d) => agent.send(frame(OP_DATA, ch, d)));
        s.on('close', () => {
          if (socks.delete(ch) && agent.readyState === 1) agent.send(frame(OP_CLOSE, ch));
        });
        s.on('error', () => {});
      } else if (op === OP_DATA) {
        socks.get(ch)?.write(data.subarray(5));
      } else if (op === OP_CLOSE) {
        const s = socks.get(ch);
        socks.delete(ch);
        s?.end();
      }
    });
    return agent;
  }
  let agent = startAgent();
  await waitFor(() => statuses.some((s) => s.online && s.info && s.info.lan && s.info.lan[0] === '192.168.0.10'));

  async function request(ch, path) {
    chans.set(ch, { data: [], closed: false });
    client.send(frame(OP_OPEN, ch, Buffer.from([0])));
    client.send(frame(OP_DATA, ch, Buffer.from(`POST ${path} HTTP/1.1\r\nHost: pc\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi`)));
    await waitFor(() => chans.get(ch).closed, 5000);
    const text = Buffer.concat(chans.get(ch).data).toString();
    const body = JSON.parse(text.slice(text.indexOf('\r\n\r\n') + 4));
    return body;
  }

  // Vários pedidos ao mesmo tempo, pelo mesmo túnel.
  const results = await Promise.all([1, 2, 3, 4, 5].map((i) => request(i, `/api/test${i}`)));
  results.forEach((r, i) => {
    assert.strictEqual(r.path, `/api/test${i + 1}`);
    assert.strictEqual(r.body, 'hi');
    assert.strictEqual(r.big.length, 300000);
  });
  console.log('ok: 5 pedidos em paralelo pelo túnel');

  // Token errado e cabeçalho inválido são recusados.
  await new Promise((resolve) => {
    const bad = new WebSocket(url + '/client', { headers: { 'X-Route-Id': 'xyz' } });
    bad.on('unexpected-response', (_req, res) => {
      assert.strictEqual(res.statusCode, 400);
      resolve();
    });
    bad.on('error', () => {});
  });
  console.log('ok: endereço inválido recusado');

  // PC cai: celular recebe online=false; PC volta: online=true de novo e o túnel funciona.
  const before = statuses.length;
  agent.close();
  await waitFor(() => statuses.slice(before).some((s) => s.online === false));
  agent = startAgent();
  await waitFor(() => statuses.slice(before).some((s) => s.online === true && s.info && s.info.name === 'PC'));
  const r = await request(10, '/api/again');
  assert.strictEqual(r.path, '/api/again');
  console.log('ok: PC caiu e voltou, celular continuou conectado');

  // Abrir canal com PC offline: a ponte fecha na hora.
  agent.close();
  await waitFor(() => statuses[statuses.length - 1].online === false);
  chans.set(20, { data: [], closed: false });
  client.send(frame(OP_OPEN, 20, Buffer.from([0])));
  await waitFor(() => chans.get(20).closed);
  console.log('ok: PC offline fecha o canal na hora');

  client.close();
  api.close();
  server.close();
  console.log('tudo certo');
  process.exit(0);
}

main().catch((e) => {
  console.error('FALHOU:', e);
  process.exit(1);
});
