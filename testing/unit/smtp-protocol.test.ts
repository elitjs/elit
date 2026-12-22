/// <reference path="../../packages/test/src/globals.d.ts" />

import net from 'node:net';
import tls from 'node:tls';

import { generate } from '../../packages/certificate/src';
import { createSmtpServer, startSmtpServer } from '../../packages/smtp-server/src';

async function waitForListening(handle: { server: { server: net.Server } }): Promise<void> {
    if (handle.server.server.listening) {
        return;
    }
    await new Promise<void>((resolve) => {
        handle.server.server.once('listening', resolve);
    });
}

interface TestClient {
    socket: net.Socket;
    read(): Promise<string>;
    send(line: string): void;
    write(raw: string): void;
    end(): void;
}

function connect(port: number): Promise<TestClient> {
    return new Promise((resolve, reject) => {
        const socket = net.createConnection({ port, host: '127.0.0.1' }, () =>
            resolve({
                socket,
                read: makeReader(socket),
                send: (line: string) => socket.write(`${line}\r\n`),
                write: (raw: string) => socket.write(raw),
                end: () => socket.end(),
            }),
        );
        socket.on('error', reject);
        socket.setNoDelay(true);
    });
}

function makeReader(socket: net.Socket): () => Promise<string> {
    let buffer = '';
    const queue: string[] = [];
    let wakeup: (() => void) | null = null;
    socket.setEncoding('utf8');
    socket.on('data', (chunk: string) => {
        buffer += chunk;
        let index: number;
        while ((index = buffer.indexOf('\r\n')) !== -1) {
            const line = buffer.slice(0, index);
            buffer = buffer.slice(index + 2);
            queue.push(line);
            if (wakeup) {
                const woken = wakeup;
                wakeup = null;
                woken();
            }
        }
    });
    return () => {
        if (queue.length > 0) {
            return Promise.resolve(queue.shift()!);
        }
        return new Promise((resolve) => {
            wakeup = () => resolve(queue.shift()!);
        });
    };
}

async function readEhloCapabilities(client: TestClient): Promise<string[]> {
    const lines: string[] = [];
    for (;;) {
        const line = await client.read();
        lines.push(line);
        if (!line.startsWith('250-')) {
            break;
        }
    }
    return lines;
}

describe('smtp protocol implementation', () => {
    it('walks through a full transaction with dot-unstuffing and pipelining', async () => {
        const messages: Array<{ raw: string; from?: string; to: string[] }> = [];
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            name: 'mail.elit.local',
            banner: 'Elit Webmail SMTP Sandbox',
            authOptional: true,
            disabledCommands: ['AUTH', 'STARTTLS'],
            onData(stream, session, callback) {
                const chunks: Buffer[] = [];
                stream.on('data', (chunk: Buffer) => chunks.push(chunk));
                stream.on('end', () => {
                    messages.push({
                        raw: Buffer.concat(chunks).toString('utf8'),
                        from: session.envelope.mailFrom ? session.envelope.mailFrom.address : undefined,
                        to: session.envelope.rcptTo.map((rcpt) => rcpt.address),
                    });
                    callback();
                });
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);

            expect(await client.read()).toBe('220 mail.elit.local ESMTP Elit Webmail SMTP Sandbox');

            client.send('EHLO client.local');
            const capabilities = await readEhloCapabilities(client);
            expect(capabilities[0]).toBe('250-mail.elit.local Nice to meet you, client.local');
            expect(capabilities.some((line) => line.endsWith('PIPELINING'))).toBe(true);
            expect(capabilities.some((line) => line.endsWith('ENHANCEDSTATUSCODES'))).toBe(true);
            expect(capabilities.some((line) => line.includes('AUTH'))).toBe(false);
            expect(capabilities.some((line) => line.includes('STARTTLS'))).toBe(false);

            client.send('MAIL FROM:<sender@example.org> BODY=8BITMIME');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            client.send('RCPT TO:<alex@elit.local>');
            expect(await client.read()).toBe('250 2.1.5 Accepted');
            client.send('DATA');
            expect(await client.read()).toBe('354 End data with <CR><LF>.<CR><LF>');

            client.write('Subject: hello\r\nFrom: sender@example.org\r\n\r\nline one\r\n..dotstuffed\r\n.\r\n');
            expect((await client.read()).startsWith('250 2.6.0')).toBe(true);
            expect(messages[0].raw).toBe(
                'Subject: hello\r\nFrom: sender@example.org\r\n\r\nline one\r\n.dotstuffed\r\n',
            );
            expect(messages[0].from).toBe('sender@example.org');
            expect(messages[0].to).toEqual(['alex@elit.local']);

            // Pipelined second transaction in a single burst.
            client.write('MAIL FROM:<p2@example.org>\r\nRCPT TO:<b@elit.local>\r\nDATA\r\n');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            expect(await client.read()).toBe('250 2.1.5 Accepted');
            expect(await client.read()).toBe('354 End data with <CR><LF>.<CR><LF>');
            client.write('pipelined body\r\n.\r\n');
            expect((await client.read()).startsWith('250 2.6.0')).toBe(true);
            expect(messages[1].from).toBe('p2@example.org');

            client.send('QUIT');
            expect(await client.read()).toBe('221 2.0.0 Bye');
            client.end();
        } finally {
            await smtp.close();
        }
    });

    it('rejects bad command sequences with the reference replies', async () => {
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            authOptional: true,
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();

            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('503 5.5.1 Error: send HELO/EHLO first');

            client.send('BOGUS');
            expect(await client.read()).toBe('500 5.5.2 Error: command not recognized');

            client.send('EHLO tester');
            await readEhloCapabilities(client);

            client.send('RCPT TO:<x@y.local>');
            expect(await client.read()).toBe('503 5.5.1 Error: need MAIL command');

            client.send('MAIL FROM:<not-an-address>');
            expect(await client.read()).toBe('501 5.1.3 Error: Bad sender address syntax');

            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            client.send('MAIL FROM:<again@b.c>');
            expect(await client.read()).toBe('503 5.5.1 Error: nested MAIL command');

            client.send('DATA');
            expect(await client.read()).toBe('503 5.5.1 Error: need RCPT command');

            client.send('RSET');
            expect(await client.read()).toBe('250 2.0.0 Flushed');
            client.send('NOOP');
            expect(await client.read()).toBe('250 2.0.0 OK');
            client.send('QUIT');
            expect(await client.read()).toBe('221 2.0.0 Bye');
            client.end();
        } finally {
            await smtp.close();
        }
    });

    it('supports AUTH PLAIN and LOGIN with auth required before MAIL', async () => {
        const authCalls: Array<{ method: string; username?: string; password?: string }> = [];
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            authMethods: ['PLAIN', 'LOGIN'],
            allowInsecureAuth: true,
            onAuth(auth, _session, callback) {
                authCalls.push({ method: auth.method, username: auth.username, password: auth.password });
                if (auth.username === 'user' && auth.password === 'pass') {
                    callback(null, { user: { id: 1 } });
                } else {
                    callback(null, { user: null });
                }
            },
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();

            client.send('EHLO tester');
            const capabilities = await readEhloCapabilities(client);
            expect(capabilities.some((line) => line.endsWith('AUTH PLAIN LOGIN'))).toBe(true);

            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('530 5.7.0 Error: authentication Required');

            const plainToken = Buffer.from('\x00user\x00pass', 'utf8').toString('base64');
            client.send(`AUTH PLAIN ${plainToken}`);
            expect(await client.read()).toBe('235 2.7.0 Authentication successful');

            client.send('AUTH PLAIN ' + plainToken);
            expect(await client.read()).toBe('503 5.5.1 Error: No identity changes permitted');

            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            client.end();
        } finally {
            await smtp.close();
        }
        expect(authCalls[0]).toEqual({ method: 'PLAIN', username: 'user', password: 'pass' });
    });

    it('fails LOGIN auth with 535 when credentials are wrong', async () => {
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            authMethods: ['LOGIN'],
            allowInsecureAuth: true,
            authOptional: true,
            onAuth(auth, _session, callback) {
                callback(null, { user: null });
            },
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();
            client.send('EHLO tester');
            await readEhloCapabilities(client);

            client.send('AUTH LOGIN');
            expect(await client.read()).toBe('334 VXNlcm5hbWU6');
            client.send(Buffer.from('user', 'utf8').toString('base64'));
            expect(await client.read()).toBe('334 UGFzc3dvcmQ6');
            client.send(Buffer.from('nope', 'utf8').toString('base64'));
            expect(await client.read()).toBe('535 5.7.8 Error: Authentication credentials invalid');

            client.send('AUTH LOGIN');
            await client.read();
            client.send('*');
            expect(await client.read()).toBe('501 5.5.4 Authentication aborted');
            client.end();
        } finally {
            await smtp.close();
        }
    });

    it('lets onRcptTo reject recipients with 550', async () => {
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            authOptional: true,
            onRcptTo(address, _session, callback) {
                if (!address.address.endsWith('@elit.local')) {
                    callback(new Error('Relay access denied'));
                    return;
                }
                callback();
            },
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();
            client.send('EHLO tester');
            await readEhloCapabilities(client);
            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            client.send('RCPT TO:<stranger@somewhere.else>');
            expect(await client.read()).toBe('550 5.1.1 Relay access denied');
            client.send('RCPT TO:<ok@elit.local>');
            expect(await client.read()).toBe('250 2.1.5 Accepted');
            client.end();
        } finally {
            await smtp.close();
        }
    });

    it('supports LMTP mode with per-recipient replies and LHLO', async () => {
        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            lmtp: true,
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            expect(await client.read()).toContain(' LMTP');

            client.send('EHLO x');
            expect(await client.read()).toBe('500 5.5.2 Error: EHLO not allowed in LMTP server');
            client.send('LHLO x');
            await readEhloCapabilities(client);

            client.send('MAIL FROM:<a@b.c>');
            expect(await client.read()).toBe('250 2.1.0 Accepted');
            client.send('RCPT TO:<one@x.local>');
            expect(await client.read()).toBe('250 2.1.5 Accepted');
            client.send('RCPT TO:<two@x.local>');
            expect(await client.read()).toBe('250 2.1.5 Accepted');
            client.send('DATA');
            expect(await client.read()).toBe('354 End data with <CR><LF>.<CR><LF>');
            client.write('hi\r\n.\r\n');
            const first = await client.read();
            const second = await client.read();
            expect(first.startsWith('250 ')).toBe(true);
            expect(second.startsWith('250 ')).toBe(true);
            client.end();
        } finally {
            await smtp.close();
        }
    });

    it('advertises and completes STARTTLS when certificate material is provided', async () => {
        const pems = generate([{ name: 'commonName', value: 'smtp.elit.local' }], {
            keySize: 2048,
            days: 30,
            algorithm: 'sha256',
        });

        const smtp = startSmtpServer({
            port: 0,
            host: '127.0.0.1',
            name: 'smtp.elit.local',
            key: pems.private,
            cert: pems.cert,
            onData(stream, _session, callback) {
                stream.resume();
                stream.on('end', () => callback());
            },
        });
        smtp.listen();

        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();

            client.send('EHLO tlsclient.local');
            const capabilities = await readEhloCapabilities(client);
            expect(capabilities.some((line) => line === '250 STARTTLS')).toBe(true);

            client.send('STARTTLS');
            expect(await client.read()).toBe('220 2.0.0 Ready to start TLS');

            // Trust the certificate the test generated itself — full validation
            // stays enabled (chain via `ca`, hostname checked against `servername`).
            const tlsSocket = tls.connect({
                socket: client.socket,
                ca: [pems.cert],
                servername: 'smtp.elit.local',
            });
            await new Promise<void>((resolve, reject) => {
                tlsSocket.once('secureConnect', resolve);
                tlsSocket.once('error', reject);
            });

            const tlsReader = makeReader(tlsSocket);
            tlsSocket.setEncoding('utf8');
            tlsSocket.write('EHLO tlsclient.local\r\n');
            const secureCapabilities: string[] = [];
            let line: string;
            do {
                line = await tlsReader();
                secureCapabilities.push(line);
            } while (line.startsWith('250-'));
            expect(secureCapabilities.some((entry) => entry.includes('STARTTLS'))).toBe(false);

            tlsSocket.write('NOOP\r\n');
            expect((await tlsReader()).startsWith('250')).toBe(true);
            tlsSocket.write('QUIT\r\n');
            expect((await tlsReader()).startsWith('221')).toBe(true);
            tlsSocket.end();
        } finally {
            await smtp.close();
        }
    });

    it('hides STARTTLS when no certificate material is configured', async () => {
        const smtp = createSmtpServer({
            port: 0,
            host: '127.0.0.1',
            authOptional: true,
        });
        expect(smtp.server.hasTlsMaterial()).toBe(false);

        smtp.listen();
        try {
            await waitForListening(smtp);
            const port = (smtp.address() as net.AddressInfo).port;
            const client = await connect(port);
            await client.read();
            client.send('EHLO tester');
            const capabilities = await readEhloCapabilities(client);
            expect(capabilities.some((line) => line.includes('STARTTLS'))).toBe(false);
            client.send('STARTTLS');
            expect(await client.read()).toBe('500 5.5.2 Error: command not recognized');
            client.end();
        } finally {
            await smtp.close();
        }
    });
});
