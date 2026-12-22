/**
 * Public types for @elitjs/smtp-server.
 *
 * These mirror the type surface of the `smtp-server` package this package
 * previously wrapped, so consumers can switch without changes. The server
 * itself is implemented from scratch in `smtp-server.ts` / `smtp-connection.ts`
 * on top of `node:net` and `node:tls` only.
 */

import type { PassThrough } from 'node:stream';
import type { TLSSocket, TlsOptions } from 'node:tls';
import type { AddressInfo, Server as NetServer } from 'node:net';
import type { Socket } from 'node:net';

import type { SMTPServer } from './smtp-server';

export interface SMTPServerAddress {
    /** The address provided with the MAIL FROM or RCPT TO command (empty for `<>`). */
    address: string;
    /** Additional ESMTP arguments (all key names are uppercase). */
    args: Record<string, string | boolean>;
}

export interface SMTPServerAuthentication {
    /** The authentication method used: 'PLAIN', 'LOGIN' or 'XOAUTH2'. */
    method: 'PLAIN' | 'LOGIN' | 'XOAUTH2';
    /** The username of the user. */
    username?: string;
    /** The password if LOGIN or PLAIN was used. */
    password?: string;
    /** The OAuth2 bearer access token if 'XOAUTH2' was used. */
    accessToken?: string;
    /**
     * Validates a CRAM-MD5 challenge response. This server does not offer
     * CRAM-MD5 (no challenge is ever sent), so the callback always fails.
     */
    validatePassword(password: string): boolean;
}

export interface SMTPServerAuthenticationResponse {
    /**
     * Any value - if set (even falsy-but-defined like `false` is not; it must
     * be a truthy value) the user is considered logged in and the value is
     * exposed as `session.user`. If empty, authentication is considered failed.
     */
    user?: unknown;
    /**
     * XOAUTH2 failure payload; serialized to JSON and base64-encoded as the
     * 334 challenge automatically.
     */
    data?: object;
}

export interface SMTPServerDataStream extends PassThrough {
    /** Number of bytes written into the DATA stream (after dot-unstuffing). */
    byteLength: number;
    /** True when the message was oversized (see the `size` option). */
    sizeExceeded: boolean;
}

export interface SMTPServerEnvelope {
    /** The envelope sender address object, or `false` until MAIL FROM is accepted. */
    mailFrom: SMTPServerAddress | false;
    /** The envelope recipient address objects. */
    rcptTo: SMTPServerAddress[];
}

export interface SMTPServerSession {
    /** Random string identifier generated when the client connected. */
    id: string;
    /** Local IP address of the connected client. */
    localAddress: string;
    /** Local port number. */
    localPort: number;
    /** Remote IP address. */
    remoteAddress: string;
    /** Remote port number. */
    remotePort: number;
    /** Hostname presented by the client (no reverse lookup is performed). */
    clientHostname: string;
    /** The opening SMTP command (HELO/EHLO). */
    openingCommand: string;
    /** Hostname the client provided with HELO/EHLO. */
    hostNameAppearsAs: string;
    /** Envelope object. */
    envelope: SMTPServerEnvelope;
    /** True when the connection uses TLS. */
    secure: boolean;
    /** 'SMTP', 'ESMTP', 'ESMTPS' or 'ESMTPSA' depending on the negotiation. */
    transmissionType: string;
    /** TLS options applied to this connection (when TLS is in use). */
    tlsOptions: TlsOptions;
    /** Set by the onAuth callback response, when provided. */
    user?: unknown;
    /** Authentication info after a successful AUTH command. */
    authentication?: { method: string; username: string } | false;
}

/** Minimal console-compatible logger accepted by the `logger` option. */
export interface SMTPServerLogger {
    debug(...args: unknown[]): void;
    info(...args: unknown[]): void;
    warn(...args: unknown[]): void;
    error(...args: unknown[]): void;
}

export interface SMTPServerOptions extends TlsOptions {
    /** Accept TLS connections immediately (implicit TLS, e.g. port 465). */
    secure?: boolean;
    /** Indicate a TLS server where TLS is handled upstream (e.g. a proxy). */
    secured?: boolean;
    /** Hostname used in the banner (defaults to os.hostname()). */
    name?: string;
    /** Greeting text appended to the default `ESMTP` 220 response. */
    banner?: string;
    /** Maximum allowed message size in bytes (advertises SIZE, RFC 1870). */
    size?: number;
    /** Hide the SIZE limit from clients but still track `stream.sizeExceeded`. */
    hideSize?: boolean;
    /** Allowed AUTH mechanisms, defaults to `['PLAIN', 'LOGIN']`. */
    authMethods?: string[];
    /** Allow authentication, but do not require it. */
    authOptional?: boolean;
    /** Commands to disable, e.g. `['AUTH', 'STARTTLS']`. */
    disabledCommands?: string[];
    /** Support STARTTLS but do not advertise it. */
    hideSTARTTLS?: boolean;
    /** Do not advertise PIPELINING (still accepted). */
    hidePIPELINING?: boolean;
    /** Do not advertise 8BITMIME (still accepted). */
    hide8BITMIME?: boolean;
    /** Do not advertise SMTPUTF8 (still accepted). */
    hideSMTPUTF8?: boolean;
    /** Do not advertise AUTH even when available. */
    hideAUTH?: boolean;
    /** Do not advertise ENHANCEDSTATUSCODES (RFC 2034) nor send enhanced codes. */
    hideENHANCEDSTATUSCODES?: boolean;
    /** Do not advertise DSN (RFC 3461) nor parse NOTIFY/ORCPT/RET/ENVID parameters. */
    hideDSN?: boolean;
    /** Advertise CHUNKING and accept the BDAT command (RFC 3030). */
    chunking?: boolean;
    /** Allow AUTH on clear-text connections (otherwise TLS is required). */
    allowInsecureAuth?: boolean;
    /** How many milliseconds of inactivity before disconnecting (default 60000). */
    socketTimeout?: number;
    /** How long to wait before destroying pending connections after close() (default 30000). */
    closeTimeout?: number;
    /** Maximum concurrently connected clients (default unlimited). */
    maxClients?: number;
    /** Use LMTP protocol semantics (per-recipient DATA replies) instead of SMTP. */
    lmtp?: boolean;
    /** Console-like logger; `true` logs to console, `false`/undefined disables logging. */
    logger?: SMTPServerLogger | boolean;
    /** Called when a client connects; return an error via the callback to reject. */
    onConnect?(session: SMTPServerSession, callback: (err?: Error | null) => void): void;
    /** Called after the TLS handshake when STARTTLS (or secure) succeeds. */
    onSecure?(socket: Socket | TLSSocket, session: SMTPServerSession, callback: (err?: Error | null) => void): void;
    /** Validates MAIL FROM; a callback error rejects with 550. */
    onMailFrom?(address: SMTPServerAddress, session: SMTPServerSession, callback: (err?: Error | null) => void): void;
    /** Validates RCPT TO; a callback error rejects with 550. */
    onRcptTo?(address: SMTPServerAddress, session: SMTPServerSession, callback: (err?: Error | null) => void): void;
    /** Handles the message stream; a callback error rejects with 451. */
    onData?(stream: SMTPServerDataStream, session: SMTPServerSession, callback: (err?: Error | null, message?: string) => void): void;
    /** Handles AUTH; respond with `{ user }` on success or an error on failure. */
    onAuth?(auth: SMTPServerAuthentication, session: SMTPServerSession, callback: (err: Error | null | undefined, response?: SMTPServerAuthenticationResponse) => void): void;
    /** Informs that a client connection closed. */
    onClose?(session: SMTPServerSession, callback: (err?: Error | null) => void): void;
}

export interface ElitSMTPServerConfig extends SMTPServerOptions {
    /** TCP port to listen on (default 2525; `0` picks a free port). */
    port?: number;
    /** Interface to bind (default `127.0.0.1`). */
    host?: string;
    /** Display label used by the Elit dev server logs. */
    label?: string;
}

export type ElitSMTPServerInput = ElitSMTPServerConfig | ElitSMTPServerConfig[] | undefined;

export interface ResolvedElitSMTPServerConfig extends SMTPServerOptions {
    port: number;
    host: string;
    label?: string;
}

export interface ElitSMTPServerHandle {
    server: SMTPServer;
    config: ResolvedElitSMTPServerConfig;
    listen(callback?: () => void): NetServer;
    address(): AddressInfo | string | null;
    close(): Promise<void>;
}
