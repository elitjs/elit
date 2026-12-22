import type { Server } from 'http';
import type { Child } from '@elitjs/core';
import type { ElitSMTPServerConfig, ElitSMTPServerHandle } from '@elitjs/smtp-server';
import type { WebSocketServer } from '@elitjs/ws';

export interface ResolveConfig {
    alias?: Record<string, string>;
}

export type Router = import('./router').ServerRouter;
export type StateManager = import('./state').StateManager;
export type WebSocketConnection = import('@elitjs/ws').WebSocket;
export type WebSocketRequest = import('@elitjs/http').IncomingMessage;

export interface WebSocketEndpointContext {
    ws: WebSocketConnection;
    req: WebSocketRequest;
    path: string;
    query: Record<string, string>;
    headers: Record<string, string | string[] | undefined>;
}

export type WebSocketEndpointHandler = (ctx: WebSocketEndpointContext) => void | Promise<void>;

export interface WebSocketEndpointConfig {
    path: string;
    handler: WebSocketEndpointHandler;
}

export interface ClientConfig {
    root: string;
    fallbackRoot?: string;
    basePath: string;
    index?: string;
    /** When `true` (default), navigation requests for non-existent paths serve `index.html` (or SSR output) so client-side history-mode routing works on reload. Set to `false` to return strict 404s. */
    historyApiFallback?: boolean;
    ssr?: () => Child | string;
    watch?: string[];
    ignore?: string[];
    proxy?: ProxyConfig[];
    worker?: WorkerConfig[];
    api?: Router;
    ws?: WebSocketEndpointConfig[];
    smtp?: ElitSMTPServerConfig | ElitSMTPServerConfig[];
    mode?: 'dev' | 'preview';
}

export interface ProxyConfig {
    context: string;
    target: string;
    changeOrigin?: boolean;
    pathRewrite?: Record<string, string>;
    headers?: Record<string, string>;
    ws?: boolean;
}

export interface WorkerConfig {
    path: string;
    name?: string;
    type?: 'module' | 'classic';
}

/**
 * User-supplied TLS material for `dev.https` / `preview.https`.
 * `cert`/`key`/`ca` accept either inline PEM content or a file path.
 */
export interface HttpsCertConfig {
    cert: string;
    key: string;
    ca?: string;
    passphrase?: string;
}

export interface DevServerOptions {
    port?: number;
    host?: string;
    domain?: string;
    root?: string;
    fallbackRoot?: string;
    basePath?: string;
    index?: string;
    clients?: ClientConfig[];
    https?: boolean | HttpsCertConfig;
    open?: boolean;
    watch?: string[];
    ignore?: string[];
    /** Server-side HMR: restart dev server when server-source files change.
     *  - `true` (default): walk dependency graph from server entries discovered in elit.config.ts
     *  - `false`: disable server-side HMR entirely
     *  - `string[]`: explicit glob patterns to watch (skips dep graph discovery) */
    serverWatch?: boolean | string[];
    worker?: WorkerConfig[];
    logging?: boolean;
    /** Glob patterns for files that must never be served (e.g. ".env", ".env.*", "*.key"). Default blocks .env, .env.*, .git/**, and common secret files. */
    blockFiles?: string[];
    /** Import-specifier alias map applied to served source files (e.g. `{ '@': './src' }`). */
    resolve?: ResolveConfig;
    api?: Router;
    ws?: WebSocketEndpointConfig[];
    smtp?: ElitSMTPServerConfig | ElitSMTPServerConfig[];
    ssr?: () => Child | string;
    proxy?: ProxyConfig[];
    mode?: 'dev' | 'preview';
    env?: Record<string, string>;
    standalone?: boolean;
    outDir?: string;
    outFile?: string;
    /** When `true` (default), navigation requests (`GET` with `Accept: text/html`) for non-existent paths serve `index.html` (or SSR output) so client-side history-mode routing works on reload. Set to `false` to return strict 404s. */
    historyApiFallback?: boolean;
}

export interface DevServer {
    server: Server;
    wss: WebSocketServer;
    smtpServers: ElitSMTPServerHandle[];
    url: string;
    state: StateManager;
    close: () => Promise<void>;
}

export interface HMRMessage {
    type: 'update' | 'reload' | 'error' | 'connected';
    path?: string;
    timestamp?: number;
    error?: string;
}

export interface PreviewOptions {
    port?: number;
    host?: string;
    domain?: string;
    root?: string;
    basePath?: string;
    index?: string;
    clients?: ClientConfig[];
    https?: boolean | HttpsCertConfig;
    open?: boolean;
    logging?: boolean;
    /** Glob patterns for files that must never be served (e.g. ".env", ".env.*", "*.key"). Default blocks .env, .env.*, .git/**, and common secret files. */
    blockFiles?: string[];
    /** Import-specifier alias map applied to served source files (e.g. `{ '@': './src' }`). */
    resolve?: ResolveConfig;
    api?: Router;
    ws?: WebSocketEndpointConfig[];
    smtp?: ElitSMTPServerConfig | ElitSMTPServerConfig[];
    ssr?: () => Child | string;
    proxy?: ProxyConfig[];
    worker?: WorkerConfig[];
    env?: Record<string, string>;
    standalone?: boolean;
    outFile?: string;
}
