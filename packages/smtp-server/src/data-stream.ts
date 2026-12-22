/**
 * The message stream handed to `onData`: a PassThrough that counts the bytes
 * pushed into it (after dot-unstuffing) and flags oversized messages.
 */

import { PassThrough } from 'node:stream';

import type { SMTPServerDataStream as SMTPServerDataStreamType } from './types';

export class SMTPServerDataStream extends PassThrough implements SMTPServerDataStreamType {
    byteLength = 0;
    sizeExceeded = false;

    /** Track the byte count for everything written into the stream. */
    override write(chunk: any, ...rest: any[]): boolean {
        if (chunk) {
            const length = typeof chunk === 'string' ? Buffer.byteLength(chunk) : chunk.length;
            this.byteLength += length;
        }
        return super.write(chunk, ...rest);
    }

    override end(...args: any[]): this {
        if (args.length > 0 && args[0]) {
            const chunk = args[0];
            const length = typeof chunk === 'string' ? Buffer.byteLength(chunk) : chunk.length;
            this.byteLength += length;
        }
        return super.end(...args);
    }
}
