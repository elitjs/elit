/// <reference path="../../packages/test/src/globals.d.ts" />

import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import { join } from 'node:path';

import { createDevServer } from '../../packages/server/src';

const WS_PATH = '/__elit_ws';
const SETTLE_MS = 300;
const TEST_TIMEOUT = 15000;

interface WsClient {
    socket: net.Socket;
    received: string[];
    destroy: () => void;
    waitForText: (fragment: string, timeoutMs?: number) => Promise<void>;
}

function waitForListening(server: any): Promise<void> {
    if (server.listening) {
        return Promise.resolve();
    }
    return new Promise<void>((resolve) => {
        server.once('listening', resolve);
    });
}

function getPort(server: any): number {
    const address = server.address();
    return typeof address === 'object' && address ? address.port : 0;
}

// Raw WebSocket client over TCP: performs the handshake, collects payloads as
// plain text (the dev server sends unmasked text frames), and can send
// unmasked text/binary frames back (parseFrame accepts unmasked frames).
function connectWsClient(port: number, path = WS_PATH): Promise<WsClient> {
    return new Promise((resolve, reject) => {
        const socket = net.connect(port, '127.0.0.1');
        const received: string[] = [];
        let upgraded = false;
        let settled = false;

        const client: WsClient = {
            socket,
            received,
            destroy: () => socket.destroy(),
            waitForText: (fragment: string, timeoutMs = 8000) =>
                new Promise<void>((resolveWait, rejectWait) => {
                    const found = received.some((text) => text.includes(fragment));
                    if (found) {
                        resolveWait();
                        return;
                    }
                    const timer = setTimeout(() => {
                        socket.off('data', onData);
                        rejectWait(new Error(`timeout waiting for "${fragment}"; received: ${JSON.stringify(received)}`));
                    }, timeoutMs);
                    const onData = (chunk: Buffer) => {
                        if (chunk.toString('utf8').includes(fragment)) {
                            clearTimeout(timer);
                            socket.off('data', onData);
                            resolveWait();
                        }
                    };
                    socket.on('data', onData);
                }),
        };

        const fail = (error: Error) => {
            if (!settled) {
                settled = true;
                reject(error);
            }
        };

        socket.on('error', fail);
        socket.on('data', (chunk: Buffer) => {
            if (!upgraded) {
                if (!chunk.toString('utf8').includes('101 Switching Protocols')) return;
                upgraded = true;
                if (!settled) {
                    settled = true;
                    resolve(client);
                }
                return;
            }
            received.push(chunk.toString('utf8'));
        });

        const key = Buffer.from('dGhlIHNhbXBsZSBub25jZQ==').toString('base64');
        socket.write(
            `GET ${path} HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`,
        );
    });
}

async function waitMs(ms: number): Promise<void> {
    await new Promise<void>((resolve) => setTimeout(resolve, ms));
}

describe('dev server HMR resilience', () => {
    it('survives malformed WebSocket frames on the internal HMR socket', async () => {
        const tempDirectory = fs.mkdtempSync(join(os.tmpdir(), 'elit-hmr-frame-'));
        fs.writeFileSync(join(tempDirectory, 'index.html'), '<!doctype html><html><body></body></html>');

        const devServer = createDevServer({
            port: 0,
            host: '127.0.0.1',
            logging: false,
            open: false,
            root: tempDirectory,
            ssr: () => '<!doctype html><html><body></body></html>',
            mode: 'dev',
        });

        try {
            await waitForListening(devServer.server as any);
            const port = getPort(devServer.server as any);

            const client = await connectWsClient(port);
            // A frame header announcing a 64-bit payload length but carrying no
            // body made parseFrame throw, and the emitted 'error' had no
            // listener — the uncaught exception killed the dev server process.
            client.socket.write(Buffer.from([0x82, 0xff, 0x00, 0x00]));
            client.socket.write(Buffer.from([0x82, 0xff, 0x00, 0x00, 0x00]));
            await waitMs(SETTLE_MS);

            const response = await fetch(`http://127.0.0.1:${port}/`);
            expect(response.status).toBe(200);

            // The broken client must be detached from the broadcast set.
            client.destroy();
            await waitMs(SETTLE_MS);
            const after = await fetch(`http://127.0.0.1:${port}/`);
            expect(after.status).toBe(200);
        } finally {
            await devServer.close();
            fs.rmSync(tempDirectory, { recursive: true, force: true });
        }
    }, TEST_TIMEOUT);

    it('detaches clients after a hard connection reset (RST)', async () => {
        const tempDirectory = fs.mkdtempSync(join(os.tmpdir(), 'elit-hmr-reset-'));
        fs.writeFileSync(join(tempDirectory, 'index.html'), '<!doctype html><html><body></body></html>');

        const devServer = createDevServer({
            port: 0,
            host: '127.0.0.1',
            logging: false,
            open: false,
            root: tempDirectory,
            ssr: () => '<!doctype html><html><body></body></html>',
            mode: 'dev',
        });

        // Pre-create a shared state so the test can assert subscription counts.
        devServer.state.create('counter', { initial: 0 });

        try {
            await waitForListening(devServer.server as any);
            const port = getPort(devServer.server as any);

            const client = await connectWsClient(port);
            sendUnmaskedFrame(client.socket, JSON.stringify({ type: 'state:subscribe', key: 'counter' }));
            await client.waitForText('"type":"state:init"');
            expect(devServer.state.get('counter')?.subscriberCount).toBe(1);

            // Hard reset: an RST never produces a graceful 'end', so the ws
            // server must destroy the socket and emit 'close' itself.
            client.socket.resetAndDestroy();
            await waitMs(SETTLE_MS * 2);

            expect(devServer.state.get('counter')?.subscriberCount).toBe(0);

            const response = await fetch(`http://127.0.0.1:${port}/`);
            expect(response.status).toBe(200);
            client.destroy();
        } finally {
            await devServer.close();
            fs.rmSync(tempDirectory, { recursive: true, force: true });
        }
    }, TEST_TIMEOUT);

    it('accepts a valid state:subscribe frame without crashing', async () => {
        const tempDirectory = fs.mkdtempSync(join(os.tmpdir(), 'elit-hmr-state-'));
        fs.writeFileSync(join(tempDirectory, 'index.html'), '<!doctype html><html><body></body></html>');

        const devServer = createDevServer({
            port: 0,
            host: '127.0.0.1',
            logging: false,
            open: false,
            root: tempDirectory,
            ssr: () => '<!doctype html><html><body></body></html>',
            mode: 'dev',
        });

        try {
            await waitForListening(devServer.server as any);
            const port = getPort(devServer.server as any);

            const client = await connectWsClient(port);
            sendUnmaskedFrame(client.socket, JSON.stringify({ type: 'state:subscribe', key: 'counter' }));
            // A frame header split across TCP chunks made parseFrame throw and
            // the emitted 'error' had no listener — one unhandled 'error'
            // event killed the whole dev server process.
            client.socket.write(Buffer.from([0x81, 0x7e, 0x00]));
            await waitMs(SETTLE_MS);

            const response = await fetch(`http://127.0.0.1:${port}/`);
            expect(response.status).toBe(200);
            client.destroy();
        } finally {
            await devServer.close();
            fs.rmSync(tempDirectory, { recursive: true, force: true });
        }
    }, TEST_TIMEOUT);
});

function sendUnmaskedFrame(socket: net.Socket, payload: string): void {
    const payloadBytes = Buffer.from(payload, 'utf8');
    const header = Buffer.from([0x81, payloadBytes.length]);
    socket.write(Buffer.concat([header, payloadBytes]));
}
