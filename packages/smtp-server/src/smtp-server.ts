/**
 * The SMTP server class: accepts TCP (or TLS) connections, wraps each socket
 * in an SMTPConnection and exposes the same surface as the `smtp-server`
 * package this package replaces (`listen`, `close`, `server`, `connections`,
 * `secureContext`, `updateSecureContext`, `on` for `error`/`close`).
 */

import { EventEmitter } from 'node:events';
import { readFileSync } from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import tls, { TLSSocket, type SecureContext } from 'node:tls';

import { SMTPConnection } from './smtp-connection';
import type { SMTPServerLogger, SMTPServerOptions, SMTPServerSession } from './types';

const CLOSE_TIMEOUT = 30 * 1000;

const noopLogger: SMTPServerLogger = {
    debug() {},
    info() {},
    warn() {},
    error() {},
};

/** Convert `string` TLS file paths (lib convention) into Buffers. */
function loadTlsValue(value: string | Buffer | undefined): Buffer | string | undefined {
    if (typeof value === 'string' && !value.includes('-----BEGIN')) {
        try {
            return readFileSync(value);
        } catch {
            return value;
        }
    }
    return value;
}

export class SMTPServer extends EventEmitter {
    options: SMTPServerOptions & {
        // normalized defaults applied by the constructor
        name: string;
        authMethods: string[];
        disabledCommands: string[];
        hideENHANCEDSTATUSCODES?: boolean;
        hideDSN?: boolean;
    };
    logger: SMTPServerLogger;
    secureContext!: Map<string, SecureContext>;
    connections: Set<SMTPConnection>;
    server: net.Server;
    /** True between close() and full shutdown; commands get `421 Server shutting down`. */
    closeRequested = false;

    private closeTimeoutTimer: NodeJS.Timeout | null = null;

    constructor(options: SMTPServerOptions = {}) {
        super();

        for (const handler of ['onConnect', 'onSecure', 'onMailFrom', 'onRcptTo', 'onData', 'onAuth', 'onClose'] as const) {
            const value = (options as any)[handler];
            if (value !== undefined && typeof value !== 'function') {
                throw new TypeError(`Option ${handler} must be a function`);
            }
        }

        this.options = {
            ...options,
            name: options.name || os.hostname(),
            authMethods: options.authMethods ?? ['PLAIN', 'LOGIN'],
            disabledCommands: options.disabledCommands ?? [],
        } as typeof this.options;

        this.logger = options.logger === true ? console : options.logger || noopLogger;
        this.connections = new Set();
        this.updateSecureContext({});

        const connectionHandler = (socket: net.Socket) => {
            const connection = new SMTPConnection(this, socket);
            this.connections.add(connection);
            connection.init();
        };

        if (options.secure) {
            this.server = tls.createServer(this.options as tls.TlsOptions, connectionHandler);
        } else {
            this.server = net.createServer(connectionHandler);
        }

        // Surface server-level errors (bind failures etc.) on this instance,
        // mirroring the reference implementation's event surface.
        this.server.on('error', (error) => {
            this.emit('error', error);
        });
        this.server.on('close', () => {
            this.emit('close');
        });
    }

    get listening(): boolean {
        return this.server.listening;
    }

    /** Server hostname used in greetings and EHLO (options.name or os.hostname()). */
    get name(): string {
        return this.options.name;
    }

    /** True when key+cert material is configured so STARTTLS can be offered. */
    hasTlsMaterial(): boolean {
        return Boolean(this.options.key && this.options.cert) && this.secureContext.has('*');
    }

    /** Start listening on the selected port and interface. */
    listen(...args: any[]): net.Server {
        return (this.server.listen as any)(...args);
    }

    /**
     * Stop accepting new connections; destroy remaining client connections
     * after `options.closeTimeout` (default 30s).
     */
    close(callback?: (err?: Error) => void): void {
        this.closeRequested = true;
        const timeout = this.options.closeTimeout || CLOSE_TIMEOUT;

        this.server.close(() => {
            if (this.closeTimeoutTimer) {
                clearTimeout(this.closeTimeoutTimer);
                this.closeTimeoutTimer = null;
            }
            if (typeof callback === 'function') {
                callback();
            }
        });

        this.closeTimeoutTimer = setTimeout(() => {
            this.closeTimeoutTimer = null;
            this.connections.forEach((connection) => {
                connection.send(421, 'Server shutting down');
                connection.destroy();
            });
            if (typeof callback === 'function') {
                const realCallback = callback;
                callback = undefined;
                realCallback();
            }
        }, timeout);
        this.closeTimeoutTimer.unref();
    }

    /**
     * Rebuild the TLS secure context from the current options (or new ones),
     * e.g. after replacing certificates at runtime.
     */
    updateSecureContext(newOptions: Record<string, unknown>): void {
        for (const [key, value] of Object.entries(newOptions ?? {})) {
            (this.options as any)[key] = value;
        }

        const tlsOptions: tls.TlsOptions = {
            ...(this.options as tls.TlsOptions),
        };
        // lib convention: string values for key/cert/ca are file paths.
        for (const key of ['key', 'cert'] as const) {
            (tlsOptions as any)[key] = loadTlsValue((tlsOptions as any)[key]);
        }
        if (tlsOptions.ca) {
            const caList = Array.isArray(tlsOptions.ca) ? tlsOptions.ca : [tlsOptions.ca];
            (tlsOptions as any).ca = caList.map(loadTlsValue);
        }

        this.secureContext = new Map();
        this.secureContext.set('*', tls.createSecureContext(tlsOptions));

        if (this.options.secure) {
            (this.server as tls.Server).setSecureContext(tlsOptions);
        }
    }

    // Handler wrappers: options handlers are consulted first; the instance
    // methods exist so subclasses can override them like in the reference lib.

    onConnect(session: SMTPServerSession, callback: (err?: Error | null) => void): void {
        if (this.options.onConnect) {
            this.options.onConnect(session, callback);
            return;
        }
        setImmediate(callback);
    }

    onSecure(socket: import('node:net').Socket | TLSSocket, session: SMTPServerSession, callback: (err?: Error | null) => void): void {
        if (this.options.onSecure) {
            this.options.onSecure(socket, session, callback);
            return;
        }
        setImmediate(callback);
    }

    onMailFrom(address: any, session: SMTPServerSession, callback: (err?: Error | null) => void): void {
        if (this.options.onMailFrom) {
            this.options.onMailFrom(address, session, callback);
            return;
        }
        setImmediate(callback);
    }

    onRcptTo(address: any, session: SMTPServerSession, callback: (err?: Error | null) => void): void {
        if (this.options.onRcptTo) {
            this.options.onRcptTo(address, session, callback);
            return;
        }
        setImmediate(callback);
    }

    onData(stream: any, session: SMTPServerSession, callback: (err?: Error | null, message?: string) => void): void {
        if (this.options.onData) {
            this.options.onData(stream, session, callback);
            return;
        }
        // Default: drain and accept the message.
        stream.on('data', () => {});
        stream.on('end', () => callback());
    }

    onAuth(
        auth: any,
        session: SMTPServerSession,
        callback: (err: Error | null | undefined, response?: any) => void,
    ): void {
        if (this.options.onAuth) {
            this.options.onAuth(auth, session, callback);
            return;
        }
        callback(new Error('Authentication not implemented'));
    }

    onClose(session: SMTPServerSession, callback: (err?: Error | null) => void): void {
        if (this.options.onClose) {
            this.options.onClose(session, callback);
            return;
        }
        setImmediate(callback);
    }
}
