# @elitjs/smtp-server

SMTP server for Elit. Extracted from [elit](https://github.com/elitjs/elit) as a standalone package, and implemented **from scratch** on `node:net`/`node:tls` — the third-party `smtp-server` package is no longer a dependency (zero runtime dependencies).

The public API is a drop-in replacement for the `smtp-server` package this package previously wrapped: the `SMTPServer` class, its option/handler surface and the exported types keep the same names and semantics.

## Install

```bash
npm install @elitjs/smtp-server
```

## Usage

```js
import { startSmtpServer } from '@elitjs/smtp-server';

const smtp = startSmtpServer({
    port: 2525,
    host: '127.0.0.1',
    name: 'mail.elit.local',
    banner: 'dev mail sink',
    authOptional: true,
    disabledCommands: ['AUTH', 'STARTTLS'],
    onData(stream, session, callback) {
        stream.on('data', () => {});
        stream.on('end', () => {
            console.log('message for', session.envelope.rcptTo.map((r) => r.address));
            callback();
        });
    },
});
// smtp.close() later
```

## API

### `createSmtpServer(config)` / `startSmtpServer(config)`

Elit helpers around the `SMTPServer` class. `createSmtpServer` returns a handle:

- `server` — the `SMTPServer` instance (an `EventEmitter`; `server.server` is the underlying `net.Server`)
- `config` — the resolved config (defaults: port `2525`, host `127.0.0.1`)
- `listen(callback?)` / `address()` / `close(): Promise<void>`

`startSmtpServer` calls `listen()` immediately. `normalizeSmtpServerConfigs(input)` / `resolveSmtpServerConfig(config)` handle `ElitSMTPServerConfig | ElitSMTPServerConfig[]` input.

### `SMTPServer`

`new SMTPServer(options)`; `listen(...)`, `close(callback?)`, plus the `onConnect`, `onMailFrom`, `onRcptTo`, `onData`, `onAuth`, `onClose` and `onSecure` handlers, all matching the reference option/handler shapes (`session.envelope.mailFrom` / `session.envelope.rcptTo`, callback errors reject with `550`/`450`, etc.).

Supported protocol surface: `HELO`, `EHLO`, `MAIL FROM` (SIZE/ BODY=8BITMIME/ SMTPUTF8 arguments), `RCPT TO`, `DATA` with dot-stuffing, `BDAT` (with `chunking`), `RSET`, `NOOP`, `QUIT`, `VRFY`, `HELP`, `STARTTLS` (when `key`/`cert` are configured), `AUTH PLAIN`/`LOGIN`/`XOAUTH2` (via `authMethods`, default `['PLAIN', 'LOGIN']`; AUTH requires TLS unless `allowInsecureAuth`), implicit TLS (`secure: true`) and LMTP semantics (`lmtp: true`). Enhanced status codes (RFC 2034), PIPELINING, 8BITMIME, SMTPUTF8, SIZE and DSN are advertised; each has a `hide*` option.

## Differences from the previous `smtp-server` dependency

- **Zero runtime dependencies** — implemented on Node built-ins (`node:net`, `node:tls`, `node:crypto`).
- No reverse DNS lookup: `session.clientHostname` is the `[ip]` or the HELO/EHLO argument (`disableReverseLookup` behavior).
- `AUTH` is advertised only when an `onAuth` handler is configured (previously it was always advertised and failed with a default handler).
- `STARTTLS` responds `500` when no certificate material is configured (the command is not supported rather than failing the handshake).
- Not implemented: `XCLIENT`, `XFORWARD`, PROXY protocol, CRAM-MD5, SNI (`sniOptions`/`SNICallback`), `logger` accepts a console-like object or `true`. These options are accepted in the type but have no effect.

## License

MIT
