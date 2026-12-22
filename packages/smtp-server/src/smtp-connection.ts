/**
 * One SMTP client connection: sequential command pump, DATA dot-unstuffing,
 * AUTH (PLAIN/LOGIN/XOAUTH2), STARTTLS and BDAT chunking.
 *
 * Implemented from scratch on `node:net`/`node:tls` with reply formats that
 * match the `smtp-server` package this package replaces. Commands are
 * processed strictly one at a time: the next command is only dispatched after
 * the previous command's reply has been sent (including the asynchronous
 * `onMailFrom`/`onRcptTo`/`onData`/`onAuth` callbacks), which keeps pipelined
 * sessions ordered.
 */

import { randomBytes } from 'node:crypto';
import { domainToUnicode } from 'node:url';
import { TLSSocket, type TlsOptions } from 'node:tls';
import type { AddressInfo, Socket } from 'node:net';

import { SMTPServerDataStream } from './data-stream';
import type { SMTPServer } from './smtp-server';
import type {
    SMTPServerAddress,
    SMTPServerAuthentication,
    SMTPServerAuthenticationResponse,
} from './types';

const SOCKET_TIMEOUT = 60 * 1000;
const MAX_UNRECOGNIZED_COMMANDS = 10;
const MAX_UNAUTHENTICATED_COMMANDS = 10;
const MAX_COMMAND_LINE_BYTES = 8 * 1024;
const MAX_DATA_LINE_BYTES = 64 * 1024;

/** Control and invisible characters are never legitimate in addresses or usernames. */
const CONTROL_CHARS = /[\x00-\x1F\x7F-\x9F]/;

/** RFC 3463 default enhanced status codes by SMTP reply code. */
const ENHANCED_STATUS_CODES: Record<number, string> = {
    200: '2.0.0',
    211: '2.0.0',
    214: '2.0.0',
    220: '2.0.0',
    221: '2.0.0',
    235: '2.7.0',
    250: '2.0.0',
    251: '2.1.5',
    252: '2.1.5',
    334: '3.7.0',
    354: '2.0.0',
    420: '4.4.2',
    421: '4.4.2',
    450: '4.2.1',
    451: '4.3.0',
    452: '4.2.2',
    454: '4.7.0',
    500: '5.5.2',
    501: '5.5.4',
    502: '5.5.1',
    503: '5.5.1',
    504: '5.5.4',
    521: '5.3.2',
    523: '5.3.4',
    530: '5.7.0',
    535: '5.7.8',
    538: '5.7.0',
    550: '5.1.1',
    551: '5.1.6',
    552: '5.2.2',
    553: '5.1.3',
    554: '5.6.0',
    555: '5.5.4',
};

/** Context-specific enhanced status codes for common replies. */
const CONTEXTUAL_STATUS_CODES: Record<string, string> = {
    MAIL_FROM_OK: '2.1.0',
    RCPT_TO_OK: '2.1.5',
    DATA_OK: '2.6.0',
    MAILBOX_SYNTAX_ERROR: '5.1.3',
    SYSTEM_FULL: '4.3.1',
};

const CRLF = Buffer.from('\r\n', 'ascii');

/**
 * 'command'       — parse buffered bytes as command lines
 * 'data'          — parse buffered bytes as dot-stuffed message lines
 * 'data-reply'    — message terminated, waiting for the onData reply
 * 'bdat'          — consume an exact number of BDAT chunk bytes
 */
type ConnectionMode = 'command' | 'data' | 'data-reply' | 'bdat';

interface AuthChallengeState {
    method: 'PLAIN' | 'LOGIN' | 'XOAUTH2';
    /** What the next input line is expected to carry. */
    step: 'token' | 'username' | 'password' | 'xoauth2-error';
    username?: string;
    responseCode?: number;
}

export class SMTPConnection {
    readonly id: string;
    readonly server: SMTPServer;
    socket: Socket | TLSSocket;
    session: any;
    secure: boolean;
    name: string;
    clientHostname = '';
    hostNameAppearsAs = '';
    openingCommand = '';

    /** Buffer of not-yet-parsed input bytes. */
    private buffer: Buffer = Buffer.alloc(0);
    /** Partial line held while assembling DATA lines. */
    private lineBuffer: Buffer = Buffer.alloc(0);
    private mode: ConnectionMode = 'command';
    private dataStream: SMTPServerDataStream | null = null;
    private bdatRemaining = 0;
    private bdatLast = false;
    private bdatDone: (() => void) | null = null;
    private authChallenge: AuthChallengeState | null = null;
    private authDone: (() => void) | null = null;
    private unrecognizedCommands = 0;
    private unauthenticatedCommands = 0;
    private ready = false;
    private closed = false;
    private closing = false;
    private upgrading = false;
    /** Guards the sequential pump: only one pumpStep runs at a time. */
    private pumping = false;

    constructor(server: SMTPServer, socket: Socket | TLSSocket) {
        this.server = server;
        this.socket = socket;
        this.id = randomBytes(10).toString('hex');
        this.session = { id: this.id };
        this.secure = Boolean(socket instanceof TLSSocket) || Boolean(server.options.secured);
        this.name = server.name;
    }

    /** Set up socket handlers, apply limits, greet the client. */
    init(): void {
        this.clientHostname = this.socket.remoteAddress ? `[${this.socket.remoteAddress}]` : '';

        this.socket.on('data', (chunk: Buffer) => this.feed(chunk));
        this.socket.on('close', () => this.onSocketClose());
        this.socket.on('error', () => {
            // Client-side socket errors are normal connection endings; the
            // 'close' handler performs the cleanup.
        });
        this.socket.setTimeout(this.server.options.socketTimeout || SOCKET_TIMEOUT, () => {
            this.send(421, 'Timeout - closing connection');
        });

        if (this.server.options.maxClients && this.server.connections.size > this.server.options.maxClients) {
            this.send(421, `${this.name} Too many connected clients, try again in a moment`);
            return;
        }

        this.server.onConnect(this.session, (err?: Error | null) => {
            if (this.closed || this.closing) {
                return;
            }
            if (err) {
                this.send((err as any).responseCode || 554, err.message);
                this.close();
                return;
            }

            this.ready = true;
            this.resetSession();
            this.send(
                220,
                `${this.name} ${this.server.options.lmtp ? 'LMTP' : 'ESMTP'}${
                    this.server.options.banner ? ` ${this.server.options.banner}` : ''
                }`,
                false,
            );
        });
    }

    /**
     * Send a reply. `data` as an array produces a multi-line response; the
     * last line uses `code ` while earlier lines use `code-`.
     */
    send(code: number, data: string | string[] = '', context?: string | false): void {
        let payload: string;
        const enhancedCode = this.getEnhancedStatusCode(code, context);

        if (Array.isArray(data)) {
            payload = data
                .map((line, index) => {
                    const last = index === data.length - 1;
                    let prefix = `${code}${last ? ' ' : '-'}`;
                    if (enhancedCode) {
                        prefix += `${enhancedCode} `;
                    }
                    return prefix + line;
                })
                .join('\r\n');
        } else {
            let prefix = String(code);
            if (enhancedCode) {
                prefix += ` ${enhancedCode}`;
            }
            payload = data ? `${prefix} ${data}` : prefix;
        }

        if (code >= 400) {
            this.session.error = payload;
        }

        // A bare 334 challenge is followed by a space to mark the empty challenge.
        if (code === 334 && payload === '334') {
            payload += ' ';
        }

        const socket = this.socket;
        if (socket && !socket.destroyed && socket.writable) {
            socket.write(payload + '\r\n');
        }

        if (code === 421) {
            this.close();
        }
    }

    /** End the socket and deregister from the server. */
    close(): void {
        const socket = this.socket;
        if (socket && !socket.destroyed && socket.writable) {
            socket.end();
        }
        this.closing = true;
        this.server.connections.delete(this);
    }

    /** Destroy the socket immediately. */
    destroy(): void {
        this.socket?.destroy();
    }

    /** Feed raw bytes from the socket into the pump. */
    feed(chunk: Buffer): void {
        if (this.closed || this.closing) {
            return;
        }
        this.buffer = this.buffer.length === 0 ? chunk : Buffer.concat([this.buffer, chunk]);
        this.pump();
    }

    // ---------- sequential pump ----------

    private pump(): void {
        if (this.pumping) {
            return;
        }
        this.pumping = true;
        this.pumpStep();
    }

    /** Resume the pump once an asynchronous step (reply callback) completed. */
    private continuePump(): void {
        if (this.closed || this.closing) {
            this.pumping = false;
            return;
        }
        if (this.pumping) {
            return;
        }
        this.pumping = true;
        this.pumpStep();
    }

    private pumpStep(): void {
        if (this.closed || this.closing) {
            this.pumping = false;
            return;
        }

        switch (this.mode) {
            case 'command': {
                const eol = this.findEol();
                if (!eol) {
                    if (this.buffer.length > MAX_COMMAND_LINE_BYTES) {
                        this.send(500, 'Error: Maximum command line length exceeded');
                        this.close();
                    }
                    this.pumping = false;
                    return;
                }
                const line = this.buffer.subarray(0, eol.end).toString('utf8');
                this.buffer = this.buffer.subarray(eol.end + eol.length);
                // Release the pump lock before dispatching: the done() callback
                // (sync or async) resumes processing of the next command.
                this.pumping = false;
                try {
                    this.handleCommandLine(line, () => this.continuePump());
                } catch (error) {
                    // A throwing consumer callback must not take down the server.
                    this.send(451, `Error: ${(error as Error).message}`);
                    this.continuePump();
                }
                return;
            }
            case 'data': {
                const terminated = this.processDataLines();
                if (!terminated) {
                    this.pumping = false; // need more input
                    return;
                }
                // Message complete; the onData reply resumes the pump.
                this.mode = 'data-reply';
                this.pumping = false;
                return;
            }
            case 'bdat': {
                this.processBdatBytes();
                if (this.mode === 'bdat') {
                    this.pumping = false; // need more chunk bytes
                    return;
                }
                if (this.mode === 'command') {
                    // Chunk consumed; reply already sent.
                    this.pumping = false;
                    setImmediate(() => this.continuePump());
                    return;
                }
                // 'data-reply': BDAT LAST, the onData reply resumes the pump.
                this.pumping = false;
                return;
            }
            case 'data-reply':
                this.pumping = false;
                return;
        }
    }

    /** Find the next EOL in the buffer. Returns null when no complete line exists. */
    private findEol(): { end: number; length: number } | null {
        const index = this.buffer.indexOf(0x0a); // \n
        if (index === -1) {
            return null;
        }
        const crlf = index > 0 && this.buffer[index - 1] === 0x0d; // \r
        return { end: crlf ? index - 1 : index, length: crlf ? 2 : 1 };
    }

    /**
     * Consume as many DATA lines as available. Returns true when the "." 
     * terminator was seen (the stream has been ended).
     */
    private processDataLines(): boolean {
        for (;;) {
            const eol = this.findEol();
            if (!eol) {
                // Wait for more input; enforce the per-line limit.
                if (this.lineBuffer.length + this.buffer.length > MAX_DATA_LINE_BYTES) {
                    this.send(500, 'Error: Maximum line length exceeded');
                    this.close();
                }
                return false;
            }
            const line = this.lineBuffer.length
                ? Buffer.concat([this.lineBuffer, this.buffer.subarray(0, eol.end)])
                : Buffer.from(this.buffer.subarray(0, eol.end));
            this.lineBuffer = Buffer.alloc(0);
            this.buffer = this.buffer.subarray(eol.end + eol.length);

            if (line.length === 1 && line[0] === 0x2e) {
                this.finishData();
                return true;
            }
            if (line.length > 0 && line[0] === 0x2e) {
                // Dot-stuffing: ".." -> ".", ".x" -> "x"
                this.pushDataLine(line.subarray(1));
            } else {
                this.pushDataLine(line);
            }
        }
    }

    private pushDataLine(line: Buffer): void {
        const stream = this.dataStream;
        if (!stream) {
            return;
        }
        stream.write(line);
        stream.write(CRLF);
        const size = this.server.options.size;
        if (size && !stream.sizeExceeded && stream.byteLength > size) {
            stream.sizeExceeded = true;
        }
    }

    private finishData(): void {
        const stream = this.dataStream;
        if (stream) {
            const size = this.server.options.size;
            if (size && stream.byteLength > size) {
                stream.sizeExceeded = true;
            }
            stream.end();
        }
        this.dataStream = null;
    }

    private processBdatBytes(): void {
        while (this.bdatRemaining > 0 && this.buffer.length > 0) {
            const take = Math.min(this.bdatRemaining, this.buffer.length);
            const chunk = Buffer.from(this.buffer.subarray(0, take));
            this.buffer = this.buffer.subarray(take);
            this.bdatRemaining -= take;
            this.dataStream?.write(chunk);
        }
        if (this.bdatRemaining > 0) {
            return; // wait for more input
        }
        const last = this.bdatLast;
        this.bdatLast = false;
        if (last) {
            this.finishData();
            this.mode = 'data-reply';
            // The reply (and pump resume) happens in onDataDone.
        } else {
            this.mode = 'command';
            this.send(250, 'OK: chunk accepted', 'DATA_OK');
            const done = this.bdatDone;
            this.bdatDone = null;
            done?.();
        }
    }

    // ---------- command handling ----------

    /**
     * Handle one command line. `done` must be invoked exactly once, after the
     * reply for this command has been sent (possibly from an async consumer
     * callback). The next pipelined command is only dispatched after that.
     */
    private handleCommandLine(command: string, done: () => void): void {
        const commandName = (command || '').trim().split(/\s+/)[0]?.toUpperCase() ?? '';

        if (this.server.closeRequested) {
            this.send(421, 'Server shutting down');
            done();
            return;
        }

        if (!this.ready) {
            // Block senders that talk before the greeting.
            this.send(421, `${this.name} You talk too soon`);
            done();
            return;
        }

        // Block malicious web pages that try to make SMTP calls from an AJAX request.
        if (/^(OPTIONS|GET|HEAD|POST|PUT|DELETE|TRACE|CONNECT) \/.* HTTP\/\d\.\d$/i.test(command)) {
            this.send(421, 'HTTP requests not allowed');
            done();
            return;
        }

        if (this.upgrading) {
            // Ignore anything sent while the TLS handshake is in flight.
            done();
            return;
        }

        // Ongoing AUTH challenge: the line is the SASL response, not a command.
        if (this.authChallenge) {
            this.authDone = done;
            this.handleAuthResponse(command);
            return;
        }

        if (this.server.options.lmtp && (commandName === 'HELO' || commandName === 'EHLO')) {
            this.send(500, `Error: ${commandName} not allowed in LMTP server`);
            done();
            return;
        }

        const effectiveCommand = this.server.options.lmtp && commandName === 'LHLO' ? 'EHLO' : commandName;

        if (!this.isSupported(effectiveCommand)) {
            this.unrecognizedCommands += 1;
            if (this.unrecognizedCommands >= MAX_UNRECOGNIZED_COMMANDS) {
                this.send(421, 'Error: too many unrecognized commands');
                done();
                return;
            }
            this.send(500, 'Error: command not recognized');
            done();
            return;
        }

        // Throttle clients that keep sending commands without authenticating.
        if (
            !this.session.user &&
            this.isSupported('AUTH') &&
            !this.server.options.authOptional &&
            effectiveCommand !== 'AUTH'
        ) {
            this.unauthenticatedCommands += 1;
            if (this.unauthenticatedCommands >= MAX_UNAUTHENTICATED_COMMANDS) {
                this.send(421, 'Error: too many unauthenticated commands');
                done();
                return;
            }
        }

        if (!this.hostNameAppearsAs && ['MAIL', 'RCPT', 'DATA', 'AUTH'].includes(effectiveCommand)) {
            this.send(503, `Error: send ${this.server.options.lmtp ? 'LHLO' : 'HELO/EHLO'} first`);
            done();
            return;
        }

        if (
            !this.session.user &&
            this.isSupported('AUTH') &&
            ['MAIL', 'RCPT', 'DATA'].includes(effectiveCommand) &&
            !this.server.options.authOptional
        ) {
            this.send(530, 'Error: authentication Required');
            done();
            return;
        }

        switch (effectiveCommand) {
            case 'HELO':
                this.handleHelo(command, done);
                return;
            case 'EHLO':
                this.handleEhlo(command, done);
                return;
            case 'MAIL':
                this.handleMail(command, done);
                return;
            case 'RCPT':
                this.handleRcpt(command, done);
                return;
            case 'DATA':
                this.handleData(done);
                return;
            case 'BDAT':
                this.handleBdat(command, done);
                return;
            case 'RSET':
                this.resetSession();
                this.send(250, 'Flushed');
                done();
                return;
            case 'NOOP':
                this.send(250, 'OK');
                done();
                return;
            case 'QUIT':
                this.send(221, 'Bye');
                done();
                this.close();
                return;
            case 'VRFY':
                this.send(252, 'Try to send something. No promises though');
                done();
                return;
            case 'HELP':
                this.send(214, 'See https://tools.ietf.org/html/rfc5321 for details');
                done();
                return;
            case 'STARTTLS':
                this.handleStartTls(command, done);
                return;
            case 'AUTH':
                this.handleAuth(command, done);
                return;
            default:
                this.send(500, 'Error: command not recognized');
                done();
        }
    }

    private isSupported(command: string): boolean {
        const upper = command.toUpperCase();
        if (this.server.options.disabledCommands?.includes(upper)) {
            return false;
        }
        switch (upper) {
            case 'HELO':
            case 'EHLO':
            case 'MAIL':
            case 'RCPT':
            case 'DATA':
            case 'RSET':
            case 'NOOP':
            case 'QUIT':
            case 'VRFY':
            case 'HELP':
                return true;
            case 'STARTTLS':
                return !this.secure && this.server.hasTlsMaterial();
            case 'AUTH':
                return this.server.options.authMethods.length > 0 && typeof this.server.options.onAuth === 'function';
            case 'BDAT':
                return Boolean(this.server.options.chunking);
            default:
                return false;
        }
    }

    private getEnhancedStatusCode(code: number, context?: string | false): string {
        if (context === false || this.server.options.hideENHANCEDSTATUSCODES) {
            return '';
        }
        // RFC 2034: no enhanced codes on 3xx replies
        if (code >= 300 && code < 400) {
            return '';
        }
        if (context && ['HELO', 'EHLO', 'LHLO'].includes(context)) {
            return '';
        }
        if (context && CONTEXTUAL_STATUS_CODES[context]) {
            return CONTEXTUAL_STATUS_CODES[context];
        }
        if (ENHANCED_STATUS_CODES[code]) {
            return ENHANCED_STATUS_CODES[code];
        }
        if (code >= 200 && code < 300) return '2.0.0';
        if (code >= 400 && code < 500) return '4.0.0';
        if (code >= 500) return '5.0.0';
        return '';
    }

    // ---------- HELO / EHLO ----------

    private handleHelo(command: string, done: () => void): void {
        const parts = command.trim().split(/\s+/);
        if (parts.length !== 2) {
            this.send(501, 'Error: Syntax: HELO hostname');
            done();
            return;
        }
        this.hostNameAppearsAs = parts[1].toLowerCase();
        this.openingCommand = 'HELO';
        this.clientHostname = this.hostNameAppearsAs;
        this.resetSession();
        this.send(250, `${this.name} Nice to meet you, ${this.clientHostname}`, false);
        done();
    }

    private handleEhlo(command: string, done: () => void): void {
        const parts = command.trim().split(/\s+/);
        if (parts.length !== 2) {
            this.send(501, `Error: syntax: ${this.server.options.lmtp ? 'LHLO' : 'EHLO'} hostname`);
            done();
            return;
        }
        this.hostNameAppearsAs = parts[1].toLowerCase();
        this.openingCommand = 'EHLO';
        this.clientHostname = this.hostNameAppearsAs;

        const features = ['PIPELINING', '8BITMIME', 'SMTPUTF8', 'ENHANCEDSTATUSCODES', 'DSN'].filter(
            (feature) => !(this.server.options as any)[`hide${feature}`],
        );

        if (this.server.options.authMethods.length > 0 && this.isSupported('AUTH') && !this.session.user) {
            features.push(['AUTH'].concat(this.server.options.authMethods).join(' '));
        }

        if (!this.secure && this.isSupported('STARTTLS') && !this.server.options.hideSTARTTLS) {
            features.push('STARTTLS');
        }

        if (this.server.options.size) {
            features.push('SIZE' + (this.server.options.hideSize ? '' : ` ${this.server.options.size}`));
        }

        if (this.server.options.chunking) {
            features.push('CHUNKING');
        }

        this.resetSession();
        this.send(250, [`${this.name} Nice to meet you, ${this.clientHostname}`, ...features], false);
        done();
    }

    // ---------- MAIL / RCPT / DATA ----------

    private handleMail(command: string, done: () => void): void {
        const parsed = this.parseAddressCommand('mail from', command);
        if (!parsed) {
            this.send(501, 'Error: Bad sender address syntax', 'MAILBOX_SYNTAX_ERROR');
            done();
            return;
        }
        if (this.session.envelope.mailFrom) {
            this.send(503, 'Error: nested MAIL command');
            done();
            return;
        }
        if (
            !this.server.options.hideSize &&
            this.server.options.size &&
            parsed.args.SIZE &&
            Number(parsed.args.SIZE) > this.server.options.size
        ) {
            this.send(
                552,
                `Error: message size exceeds fixed maximum message size ${this.server.options.size}`,
                'SYSTEM_FULL',
            );
            done();
            return;
        }

        const body = parsed.args.BODY;
        if (body !== undefined) {
            const bodyType = String(body).toLowerCase();
            if (bodyType !== '7bit' && bodyType !== '8bitmime') {
                this.send(501, 'Invalid BODY parameter value. Must be 7BIT or 8BITMIME');
                done();
                return;
            }
        }

        this.server.onMailFrom(parsed, this.session, (err?: Error | null) => {
            if (this.closed || this.closing) {
                done();
                return;
            }
            if (err) {
                this.send((err as any).responseCode || 550, err.message);
                done();
                return;
            }
            this.session.envelope.mailFrom = parsed;
            if (body) {
                (this.session.envelope as any).bodyType = String(body).toLowerCase();
            }
            if (parsed.args.SMTPUTF8 === true) {
                (this.session.envelope as any).smtpUtf8 = true;
            }
            if (!this.server.options.hideDSN) {
                (this.session.envelope as any).dsn = {
                    ret: parsed.args.RET ? String(parsed.args.RET).toUpperCase() : null,
                    envid: parsed.args.ENVID ?? null,
                };
            }
            this.send(250, 'Accepted', 'MAIL_FROM_OK');
            done();
        });
    }

    private handleRcpt(command: string, done: () => void): void {
        const parsed = this.parseAddressCommand('rcpt to', command);
        if (!parsed || !parsed.address) {
            this.send(501, 'Error: Bad recipient address syntax', 'MAILBOX_SYNTAX_ERROR');
            done();
            return;
        }
        if (!this.session.envelope.mailFrom) {
            this.send(503, 'Error: need MAIL command');
            done();
            return;
        }

        if (!this.server.options.hideDSN && parsed.args.NOTIFY) {
            const notify = String(parsed.args.NOTIFY).toUpperCase();
            const values = notify.split(',');
            const valid = ['NEVER', 'SUCCESS', 'FAILURE', 'DELAY'];
            if (values.some((value) => !valid.includes(value))) {
                this.send(501, 'Error: NOTIFY parameter must be NEVER, SUCCESS, FAILURE, or DELAY');
                done();
                return;
            }
            if (values.includes('NEVER') && values.length > 1) {
                this.send(501, 'Error: NOTIFY=NEVER cannot be combined with other values');
                done();
                return;
            }
            (parsed as any).dsn = { notify: values, orcpt: parsed.args.ORCPT ?? null };
        }

        this.server.onRcptTo(parsed, this.session, (err?: Error | null) => {
            if (this.closed || this.closing) {
                done();
                return;
            }
            if (err) {
                this.send((err as any).responseCode || 550, err.message);
                done();
                return;
            }
            // Overwrite when the same recipient is repeated.
            const existing = this.session.envelope.rcptTo.findIndex(
                (entry: SMTPServerAddress) => entry.address.toLowerCase() === parsed.address.toLowerCase(),
            );
            if (existing >= 0) {
                this.session.envelope.rcptTo[existing] = parsed;
            } else {
                this.session.envelope.rcptTo.push(parsed);
            }
            this.send(250, 'Accepted', 'RCPT_TO_OK');
            done();
        });
    }

    private handleData(done: () => void): void {
        if (!this.session.envelope.rcptTo.length) {
            this.send(503, 'Error: need RCPT command');
            done();
            return;
        }

        const stream = new SMTPServerDataStream();
        this.dataStream = stream;
        this.mode = 'data';

        this.server.onData(stream, this.session, (err, message) => {
            // Wait for the application to consume the stream before replying,
            // exactly like the reference implementation.
            if (stream.readable) {
                stream.once('end', () => this.onDataDone(done, err, message));
                return;
            }
            this.onDataDone(done, err, message);
        });

        this.send(354, 'End data with <CR><LF>.<CR><LF>');
        done();
    }

    private handleBdat(command: string, done: () => void): void {
        if (!this.session.envelope.rcptTo.length) {
            this.send(503, 'Error: need RCPT command');
            done();
            return;
        }

        const parts = command.trim().split(/\s+/);
        const size = Number(parts[1]);
        const last = (parts[2] ?? '').toUpperCase() === 'LAST';
        if (!Number.isInteger(size) || size < 0 || parts.length > 3) {
            this.send(501, 'Error: syntax: BDAT size [LAST]');
            done();
            return;
        }

        if (!this.dataStream) {
            const stream = new SMTPServerDataStream();
            this.dataStream = stream;
            this.server.onData(stream, this.session, (err, message) => {
                if (stream.readable) {
                    stream.once('end', () => this.onDataDone(done, err, message));
                    return;
                }
                this.onDataDone(done, err, message);
            });
        }

        this.mode = 'bdat';
        this.bdatRemaining = size;
        this.bdatLast = last;
        this.bdatDone = done;
        this.processBdatBytes();
    }

    private onDataDone(done: () => void, err?: Error | null, message?: string | string[]): void {
        // Back to command mode: the next pipelined command can be dispatched.
        this.mode = 'command';
        if (!this.closed && !this.closing) {
            const recipients: SMTPServerAddress[] = this.session.envelope.rcptTo;
            if (err) {
                if (this.server.options.lmtp) {
                    for (let i = 0; i < recipients.length; i++) {
                        this.send((err as any).responseCode || 450, err.message);
                    }
                } else {
                    this.send((err as any).responseCode || 450, err.message);
                }
            } else if (this.server.options.lmtp) {
                for (let i = 0; i < recipients.length; i++) {
                    this.send(250, typeof message === 'string' ? message : 'OK: message accepted', 'DATA_OK');
                }
            } else {
                this.send(250, typeof message === 'string' ? message : 'OK: message queued', 'DATA_OK');
            }
            this.unrecognizedCommands = 0;
            this.resetSession();
        }

        const bdatDone = this.bdatDone;
        this.bdatDone = null;
        if (bdatDone && bdatDone !== done) {
            done();
            bdatDone();
        } else {
            done();
            if (bdatDone) bdatDone();
        }
    }

    // ---------- STARTTLS ----------

    private handleStartTls(command: string, done: () => void): void {
        if (command.trim().split(/\s+/).length > 1) {
            this.send(501, 'Error: syntax: STARTTLS');
            done();
            return;
        }
        if (this.secure) {
            this.send(503, 'Error: TLS already active');
            done();
            return;
        }
        const secureContext = this.server.secureContext.get('*');
        if (!secureContext) {
            this.send(454, 'TLS not available: no certificate configured');
            done();
            return;
        }

        this.send(220, 'Ready to start TLS');
        done();

        this.upgrading = true;
        const plainSocket = this.socket;
        plainSocket.removeAllListeners();
        plainSocket.on('error', () => {
            // Errors surface through the TLS socket while upgrading.
        });
        plainSocket.setTimeout(this.server.options.socketTimeout || SOCKET_TIMEOUT, () => {
            this.send(421, 'Timeout - closing connection');
        });

        const onTlsError = (err: Error): void => {
            if (this.closed || this.closing) {
                return;
            }
            this.upgrading = false;
            this.send((err as any).responseCode || 454, err.message || 'TLS handshake failed');
            this.close();
        };

        const secureSocket = new TLSSocket(plainSocket, {
            secureContext,
            isServer: true,
        });
        secureSocket.once('error', onTlsError);
        secureSocket.setTimeout(this.server.options.socketTimeout || SOCKET_TIMEOUT, () => {
            this.send(421, 'Timeout - closing connection');
        });
        secureSocket.once('secure', () => {
            if (this.closed || this.closing) {
                return;
            }
            this.upgrading = false;
            this.secure = true;
            this.socket = secureSocket;
            this.session.secure = true;
            (this.session as any).tlsOptions = {
                name: secureSocket.getCipher()?.name,
                protocol: secureSocket.getProtocol(),
            } as unknown as TlsOptions;

            // The client must start a new session over TLS.
            this.hostNameAppearsAs = '';
            this.resetSession();

            this.server.onSecure(secureSocket, this.session, (err?: Error | null) => {
                if (err) {
                    onTlsError(err);
                    return;
                }
                secureSocket.on('data', (chunk: Buffer) => this.feed(chunk));
                secureSocket.on('close', () => this.onSocketClose());
            });
        });
    }

    // ---------- AUTH ----------

    private handleAuth(command: string, done: () => void): void {
        const args = command.trim().split(/\s+/);
        args.shift(); // AUTH
        const method = (args.shift() ?? '').toUpperCase();

        if (
            !this.secure &&
            this.isSupported('STARTTLS') &&
            !this.server.options.hideSTARTTLS &&
            !this.server.options.allowInsecureAuth
        ) {
            this.send(538, 'Error: Must issue a STARTTLS command first');
            done();
            return;
        }

        if (this.session.user) {
            this.send(503, 'Error: No identity changes permitted');
            done();
            return;
        }

        if (!this.server.options.authMethods.includes(method)) {
            this.send(504, 'Error: Unrecognized authentication type');
            done();
            return;
        }

        switch (method) {
            case 'PLAIN':
                if (args.length > 1) {
                    this.send(501, 'Error: syntax: AUTH PLAIN token');
                    done();
                    return;
                }
                if (args.length === 0) {
                    this.authChallenge = { method, step: 'token' };
                    this.authDone = done;
                    this.send(334);
                    return;
                }
                this.authPlainToken(args[0], false, done);
                return;
            case 'LOGIN':
                if (args.length > 1) {
                    this.send(501, 'Error: syntax: AUTH LOGIN');
                    done();
                    return;
                }
                if (args.length === 0) {
                    this.authChallenge = { method, step: 'username' };
                    this.authDone = done;
                    this.send(334, 'VXNlcm5hbWU6');
                    return;
                }
                this.authLoginUsername(args[0], false, done);
                return;
            case 'XOAUTH2':
                if (args.length > 1) {
                    this.send(501, 'Error: syntax: AUTH XOAUTH2 token');
                    done();
                    return;
                }
                if (args.length === 0) {
                    this.authChallenge = { method, step: 'token' };
                    this.authDone = done;
                    this.send(334);
                    return;
                }
                this.authXoauth2Token(args[0], false, done);
                return;
            default:
                this.send(504, 'Error: Unrecognized authentication type');
                done();
        }
    }

    private handleAuthResponse(line: string): void {
        const state = this.authChallenge!;
        switch (state.step) {
            case 'token':
                if (state.method === 'PLAIN') this.authPlainToken(line, true, this.authDone!);
                else this.authXoauth2Token(line, true, this.authDone!);
                return;
            case 'username':
                this.authLoginUsername(line, true, this.authDone!);
                return;
            case 'password':
                this.authLoginPassword(line, this.authDone!);
                return;
            case 'xoauth2-error':
                // The client acknowledges the failure challenge with an empty line.
                this.authChallenge = null;
                this.send(state.responseCode || 535, 'Error: Username and Password not accepted');
                this.authDone?.();
                this.authDone = null;
                return;
        }
    }

    private finishAuth(
        method: 'PLAIN' | 'LOGIN' | 'XOAUTH2',
        username: string,
        auth: SMTPServerAuthentication,
    ): void {
        const done = this.authDone;
        this.authDone = null;
        this.server.onAuth(
            auth,
            this.session,
            (err: Error | null | undefined, response?: SMTPServerAuthenticationResponse) => {
                if (this.closed || this.closing) {
                    done?.();
                    return;
                }
                this.authChallenge = null;
                if (err) {
                    this.send((err as any).responseCode || 535, err.message);
                    done?.();
                    return;
                }
                if (!response?.user) {
                    // XOAUTH2 signals failures through a base64 challenge first.
                    if (method === 'XOAUTH2') {
                        const responseCode = (response as any)?.responseCode;
                        this.authChallenge = { method, step: 'xoauth2-error', responseCode };
                        this.send(
                            responseCode || 334,
                            Buffer.from(JSON.stringify(response?.data ?? {})).toString('base64'),
                        );
                        // done() fires when the client acknowledges the challenge.
                        this.authDone = done ?? null;
                        return;
                    }
                    this.send(
                        (response as any)?.responseCode || 535,
                        (response as any)?.message || 'Error: Authentication credentials invalid',
                    );
                    done?.();
                    return;
                }

                this.session.user = response.user;
                this.session.authentication = { method, username };
                this.session.transmissionType = this.transmissionType();
                this.send(235, 'Authentication successful');
                done?.();
            },
        );
    }

    private authPlainToken(token: string, canAbort: boolean, done: () => void): void {
        token = token.trim();
        if (canAbort && token === '*') {
            this.authChallenge = null;
            this.send(501, 'Authentication aborted');
            done();
            return;
        }

        const data = Buffer.from(token, 'base64').toString().split('\x00');
        if (data.length !== 3) {
            this.authChallenge = null;
            this.send(500, 'Error: invalid userdata');
            done();
            return;
        }

        const authzid = data[0] || '';
        const authcid = data[1] || '';
        const username = authcid || authzid;
        const password = data[2] || '';

        if (CONTROL_CHARS.test(username) || CONTROL_CHARS.test(authzid)) {
            this.authChallenge = null;
            this.send(500, 'Error: invalid userdata');
            done();
            return;
        }

        this.authDone = done;
        this.finishAuth('PLAIN', username, {
            method: 'PLAIN',
            username,
            password,
            validatePassword: () => false,
        });
    }

    private authLoginUsername(token: string, canAbort: boolean, done: () => void): void {
        token = token.trim();
        if (canAbort && token === '*') {
            this.authChallenge = null;
            this.send(501, 'Authentication aborted');
            done();
            return;
        }

        const username = Buffer.from(token, 'base64').toString();
        if (!username) {
            this.authChallenge = null;
            this.send(500, 'Error: missing username');
            done();
            return;
        }
        if (CONTROL_CHARS.test(username)) {
            this.authChallenge = null;
            this.send(500, 'Error: invalid userdata');
            done();
            return;
        }

        this.authChallenge = { method: 'LOGIN', step: 'password', username };
        this.authDone = done;
        this.send(334, 'UGFzc3dvcmQ6');
    }

    private authLoginPassword(token: string, done: () => void): void {
        token = token.trim();
        const username = this.authChallenge?.username ?? '';
        if (token === '*') {
            this.authChallenge = null;
            this.send(501, 'Authentication aborted');
            done();
            return;
        }

        const password = Buffer.from(token, 'base64').toString();
        this.authDone = done;
        this.finishAuth('LOGIN', username, {
            method: 'LOGIN',
            username,
            password,
            validatePassword: () => false,
        });
    }

    private authXoauth2Token(token: string, canAbort: boolean, done: () => void): void {
        token = token.trim();
        if (canAbort && token === '*') {
            this.authChallenge = null;
            this.send(501, 'Authentication aborted');
            done();
            return;
        }

        let username = '';
        let accessToken = '';
        Buffer.from(token, 'base64')
            .toString()
            .split('\x01')
            .forEach((part) => {
                const [key, ...rest] = part.split('=');
                const value = rest.join('=').trim();
                if (key.toLowerCase() === 'user') {
                    username = value;
                } else if (key.toLowerCase() === 'auth') {
                    const pieces = value.split(/\s+/);
                    if (pieces.shift()?.toLowerCase() === 'bearer') {
                        accessToken = pieces.join(' ');
                    }
                }
            });

        if (!username || !accessToken || CONTROL_CHARS.test(username)) {
            this.authChallenge = null;
            this.send(500, 'Error: invalid userdata');
            done();
            return;
        }

        this.authDone = done;
        this.finishAuth('XOAUTH2', username, {
            method: 'XOAUTH2',
            username,
            accessToken,
            validatePassword: () => false,
        });
    }

    // ---------- shared helpers ----------

    /**
     * Parse `MAIL FROM:<addr> ARGS` / `RCPT TO:<addr> ARGS`. Returns null when
     * the command or address syntax is invalid.
     */
    private parseAddressCommand(name: 'mail from' | 'rcpt to', command: string): SMTPServerAddress | null {
        const colonParts = command.split(':');
        const verb = colonParts.shift()!.trim().toUpperCase();
        if (verb !== name.toUpperCase()) {
            return null;
        }

        const rest = colonParts.join(':').trim().split(/\s+/);
        let address = rest.shift() ?? '';
        let args: Record<string, string | boolean> | null = null;
        let invalid = false;

        if (!/^<[^<>]*>$/.test(address)) {
            invalid = true;
        } else {
            address = address.slice(1, -1);
        }

        for (const part of rest) {
            const [keyRaw, ...valueParts] = part.split('=');
            const key = keyRaw.toUpperCase();
            if (!key.trim()) {
                continue;
            }
            let value: string | boolean = valueParts.join('=') || true;
            if (typeof value === 'string') {
                // xtext decoding; reject control chars smuggled through it.
                value = value.replace(/\+([0-9A-F]{2})/g, (_match, hex: string) =>
                    String.fromCharCode(Number.parseInt(hex, 16)),
                );
                if (/[\x00-\x1F\x7F]/.test(value)) {
                    invalid = true;
                    continue;
                }
            }
            args = args ?? {};
            args[key] = value;
        }

        if (address && CONTROL_CHARS.test(address)) {
            invalid = true;
        } else if (address) {
            const atParts = address.split('@');
            if (atParts.length !== 2 || !atParts[0] || !atParts[1]) {
                invalid = true;
            } else {
                const [localPart, domain] = atParts;
                if (localPart.length + 1 + domain.length > 253) {
                    invalid = true;
                } else {
                    if (localPart.startsWith('.') || localPart.endsWith('.') || localPart.includes('..')) {
                        invalid = true;
                    }
                    const isIpLiteral = domain.startsWith('[') && domain.endsWith(']');
                    if (isIpLiteral) {
                        const ipContent = domain.slice(1, -1);
                        if (ipContent.toUpperCase().startsWith('IPV6:')) {
                            if (!/^([0-9a-fA-F:]+)$/.test(ipContent.slice(5))) {
                                invalid = true;
                            }
                        } else if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(ipContent)) {
                            invalid = true;
                        }
                    } else if (
                        domain.startsWith('.') ||
                        domain.endsWith('.') ||
                        domain.includes('..') ||
                        domain.includes('.-') ||
                        domain.includes('-.') ||
                        !/^[a-zA-Z0-9\u0080-\uFFFF.-]+$/.test(domain)
                    ) {
                        invalid = true;
                    } else {
                        // Convert punycode domains to Unicode when possible.
                        try {
                            const unicode = domainToUnicode(domain);
                            if (unicode) {
                                address = `${localPart}@${unicode}`;
                            }
                        } catch {
                            // keep the original domain
                        }
                    }
                }
            }
        }

        return invalid ? null : { address, args: args ?? {} };
    }

    /** Reset the transaction state (EHLO/HELO/RSET and after each message). */
    private resetSession(): void {
        const socketAddress = this.socket.address();
        const local = typeof socketAddress === 'object' ? (socketAddress as AddressInfo) : null;
        const secureSocket = this.socket as TLSSocket;

        this.session.localAddress = local?.address ?? '';
        this.session.localPort = local?.port ?? 0;
        this.session.remoteAddress = this.socket.remoteAddress ?? '';
        this.session.remotePort = this.socket.remotePort ?? 0;
        this.session.clientHostname = this.clientHostname;
        this.session.openingCommand = this.openingCommand;
        this.session.hostNameAppearsAs = this.hostNameAppearsAs;
        this.session.secure = this.secure;
        this.session.transmissionType = this.transmissionType();
        this.session.tlsOptions = this.secure
            ? (({
                  name: secureSocket.getCipher()?.name,
                  protocol: secureSocket.getProtocol(),
              } as unknown) as TlsOptions)
            : ((this.server.options as unknown) as TlsOptions);

        this.session.envelope = {
            mailFrom: false,
            rcptTo: [],
        };
        if (!this.server.options.hideDSN) {
            (this.session.envelope as any).dsn = { ret: null, envid: null };
        }
        (this.session as any).transaction = ((this.session as any).transaction ?? 0) + 1;
    }

    private transmissionType(): string {
        let type = this.server.options.lmtp ? 'LMTP' : 'SMTP';
        if (this.openingCommand === 'EHLO') {
            type = `E${type}`;
        }
        if (this.secure) {
            type += 'S';
        }
        if (this.session.user) {
            type += 'A';
        }
        return type;
    }

    private onSocketClose(): void {
        this.server.connections.delete(this);

        if (this.closed) {
            return;
        }
        this.closed = true;
        this.closing = false;

        const stream = this.dataStream;
        if (stream) {
            this.dataStream = null;
            stream.end();
        }

        setImmediate(() => {
            this.server.onClose(this.session, () => {
                // no reply to send on a closed socket
            });
        });
    }
}
