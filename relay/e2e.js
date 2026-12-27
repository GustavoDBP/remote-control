// Teste de ponta a ponta pela ponte, fazendo o papel do celular.
//   node e2e.js <url da ponte> <chave de pareamento> [segundos de vídeo]
// Confere: PC online na ponte, /api/ping, /api/status assinado e alguns segundos do streaming da tela.
'use strict';

const crypto = require('crypto');
const { WebSocket } = require('ws');

const [url, rawKey, secondsArg] = process.argv.slice(2);
if (!url || !rawKey) {
  console.error('uso: node e2e.js <url da ponte> <chave> [segundos]');
  process.exit(2);
}
const seconds = Number(secondsArg) || 4;
const key = rawKey.replace(/[-\s]/g, '').toUpperCase();
const secret = crypto.createHmac('sha256', key).update('relay-agent').digest('hex');
const routeId = crypto.createHash('sha256').update(secret).digest('hex').slice(0, 32);

const OP_OPEN = 1, OP_DATA = 2, OP_CLOSE = 3;
const frame = (op, ch, payload) => {
  const b = Buffer.alloc(5 + (payload ? payload.length : 0));
  b[0] = op;
  b.writeUInt32BE(ch, 1);
  if (payload) payload.copy(b, 5);
  return b;
};

function sign(method, path, body) {
  const ts = String(Math.floor(Date.now() / 1000));
  const nonce = crypto.randomBytes(16).toString('hex');
  const canonical = [method, path, ts, nonce, crypto.createHash('sha256').update(body).digest('hex')].join('\n');
  const sig = crypto.createHmac('sha256', key).update(canonical).digest('hex');
  return { ts, nonce, sig };
}

const ws = new WebSocket(url.replace(/\/+$/, '') + '/client', { headers: { 'X-Route-Id': routeId } });
const chans = new Map();
let nextCh = 1;
let onStatus = null;

ws.on('message', (data, isBinary) => {
  if (!isBinary) {
    const m = JSON.parse(data.toString());
    if (m.t === 'agent' && onStatus) onStatus(m);
    return;
  }
  const op = data[0], ch = data.readUInt32BE(1);
  const c = chans.get(ch);
  if (!c) return;
  if (op === OP_DATA) c.onData(Buffer.from(data.subarray(5)));
  if (op === OP_CLOSE) c.onClose();
});

function open(port, onData, onClose) {
  const ch = nextCh++;
  chans.set(ch, { onData, onClose });
  ws.send(frame(OP_OPEN, ch, Buffer.from([port])));
  return {
    write: (b) => ws.send(frame(OP_DATA, ch, b)),
    close: () => ws.send(frame(OP_CLOSE, ch)),
  };
}

function http(method, path, signed) {
  return new Promise((resolve, reject) => {
    const parts = [];
    const timer = setTimeout(() => reject(new Error(`${path}: sem resposta`)), 15000);
    const c = open(0, (d) => parts.push(d), () => {
      clearTimeout(timer);
      const text = Buffer.concat(parts).toString('utf8');
      const status = Number(text.split(' ')[1]);
      resolve({ status, body: text.slice(text.indexOf('\r\n\r\n') + 4) });
    });
    let head = `${method} ${path} HTTP/1.1\r\nHost: pc\r\nConnection: close\r\n`;
    if (signed) {
      const s = sign(method, path, '');
      head += `X-RC-Time: ${s.ts}\r\nX-RC-Nonce: ${s.nonce}\r\nX-RC-Signature: ${s.sig}\r\n`;
    }
    c.write(Buffer.from(head + '\r\n'));
  });
}

function streamTest() {
  return new Promise((resolve) => {
    let buf = Buffer.alloc(0);
    const r = { info: null, frames: 0, keyframes: 0, bytes: 0, error: null, firstFrameMs: 0, cursors: [], moved: null };
    const t0 = Date.now();
    let c = null;
    const done = () => {
      if (c) c.close();
      resolve(r);
    };
    c = open(1, (d) => {
      buf = Buffer.concat([buf, d]);
      while (buf.length >= 5) {
        const len = buf.readUInt32BE(1);
        if (buf.length < 5 + len) break;
        const type = buf[0];
        const body = buf.subarray(5, 5 + len);
        buf = buf.subarray(5 + len);
        if (type === 1) {
          r.frames++;
          if (!r.firstFrameMs) r.firstFrameMs = Date.now() - t0;
          if (body[0] & 1) r.keyframes++;
          r.bytes += len;
          const ack = Buffer.alloc(7);
          ack[0] = 9;
          ack.writeUInt16BE(4, 1);
          ack.writeUInt32BE(r.frames, 3);
          c.write(ack);
        } else if (type === 2) {
          r.info = JSON.parse(body.toString());
          // Mexe o mouse do PC como o celular faria; o PC devolve onde o cursor ficou (mensagem 5).
          setTimeout(() => {
            r.moved = { x: 20000, y: 30000 };
            const m = Buffer.alloc(7);
            m[0] = 1;
            m.writeUInt16BE(4, 1);
            m.writeUInt16BE(r.moved.x, 3);
            m.writeUInt16BE(r.moved.y, 5);
            c.write(m);
          }, 500);
          // Clica ali (aperta e solta de uma vez, como o celular manda).
          setTimeout(() => {
            for (const down of [1, 0]) {
              const b = Buffer.from([3, 0, 2, 0, down]);
              c.write(b);
            }
            r.clicked = true;
          }, 1200);
        } else if (type === 5) {
          r.cursors.push({ x: body.readUInt16BE(0), y: body.readUInt16BE(2) });
        } else if (type === 3) {
          r.error = JSON.parse(body.toString()).message;
        }
      }
    }, done);
    const s = sign('STREAM', '/stream', '');
    c.write(Buffer.from(JSON.stringify({ ...s, max: 1280, fps: 20, kbps: 3000, ack: 1 }) + '\n'));
    setTimeout(done, seconds * 1000);
  });
}

async function main() {
  const status = await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('o PC não apareceu na ponte')), 30000);
    onStatus = (m) => {
      console.log('ponte:', JSON.stringify(m));
      if (m.online && m.info && m.info.version) {
        clearTimeout(timer);
        resolve(m);
      }
    };
  });
  console.log(`PC online: ${status.info.name} ${status.info.version}, IPs ${status.info.lan.join(', ')}`);

  let t = Date.now();
  const ping = await http('GET', '/api/ping', false);
  console.log(`/api/ping: ${ping.status} em ${Date.now() - t} ms -> ${ping.body}`);
  if (ping.status !== 200) throw new Error('ping falhou');

  t = Date.now();
  const st = await http('GET', '/api/status', true);
  const sj = JSON.parse(st.body);
  console.log(`/api/status assinado: ${st.status} em ${Date.now() - t} ms -> hostname ${sj.hostname}, CPU ${sj.cpu_percent}, GPUs ${JSON.stringify(sj.gpus)}`);
  if (st.status !== 200) throw new Error('status falhou: ' + st.body);

  const bad = await http('GET', '/api/status', false);
  console.log(`/api/status sem assinatura: ${bad.status} (esperado 401)`);
  if (bad.status !== 401) throw new Error('pedido sem assinatura foi aceito');

  const v = await streamTest();
  console.log(
    `streaming: ${v.frames} quadros (${v.keyframes} chave), ${(v.bytes / 1024).toFixed(0)} KB em ${seconds} s, ` +
      `primeiro quadro em ${v.firstFrameMs} ms, info ${JSON.stringify(v.info)}${v.error ? ', erro: ' + v.error : ''}`,
  );
  if (!v.frames) throw new Error('nenhum quadro de vídeo');
  const last = v.cursors[v.cursors.length - 1];
  const hit = last && v.moved && Math.abs(last.x - v.moved.x) < 400 && Math.abs(last.y - v.moved.y) < 400;
  console.log(`mouse: pedido ${JSON.stringify(v.moved)}, cursor no PC ${JSON.stringify(v.cursors.slice(-3))} -> ${hit ? 'chegou' : 'NÃO chegou'}`);
  console.log('OK');
  ws.close();
  process.exit(0);
}

ws.on('open', () => main().catch((e) => {
  console.error('FALHOU:', e.message);
  process.exit(1);
}));
ws.on('error', (e) => {
  console.error('FALHOU: ponte:', e.message);
  process.exit(1);
});
