/**
 * Minimal ASN.1 DER encoder (and a tiny TLV reader) for X.509 certificate
 * construction. Written from scratch so the package has zero runtime
 * dependencies beyond Node's built-in `node:crypto`.
 */

export type DerBytes = Uint8Array;

const TAG_SEQUENCE = 0x30;
const TAG_SET = 0x31;
const TAG_INTEGER = 0x02;
const TAG_BIT_STRING = 0x03;
const TAG_OCTET_STRING = 0x04;
const TAG_NULL = 0x05;
const TAG_UTF8_STRING = 0x0c;
const TAG_PRINTABLE_STRING = 0x13;
const TAG_IA5_STRING = 0x16;
const TAG_UTC_TIME = 0x17;
const TAG_GENERALIZED_TIME = 0x18;
const TAG_BOOLEAN = 0x01;

export function concat(parts: DerBytes[]): DerBytes {
    let total = 0;
    for (const part of parts) total += part.length;
    const out = new Uint8Array(total);
    let offset = 0;
    for (const part of parts) {
        out.set(part, offset);
        offset += part.length;
    }
    return out;
}

function encodeLength(length: number): DerBytes {
    if (length < 0x80) {
        return new Uint8Array([length]);
    }
    const bytes: number[] = [];
    let value = length;
    while (value > 0) {
        bytes.unshift(value & 0xff);
        value >>>= 8;
    }
    return new Uint8Array([0x80 | bytes.length, ...bytes]);
}

/** Wrap already-encoded content in a TLV. */
function tlv(tag: number, content: DerBytes): DerBytes {
    return concat([new Uint8Array([tag]), encodeLength(content.length), content]);
}

export function sequence(...children: DerBytes[]): DerBytes {
    return tlv(TAG_SEQUENCE, concat(children));
}

/**
 * SET OF — DER requires elements sorted by encoded value. DN sets contain a
 * single element in this package, but sorting keeps the encoder standards-
 * correct anyway.
 */
export function setOf(...children: DerBytes[]): DerBytes {
    const encoded = children.map((child) => ({ bytes: child, key: Buffer.from(child) }));
    encoded.sort((a, b) => Buffer.compare(a.key, b.key));
    return tlv(TAG_SET, concat(encoded.map((entry) => entry.bytes)));
}

/** Unsigned big-endian integer from raw magnitude bytes (leading zeros trimmed). */
export function integerFromBytes(bytes: DerBytes): DerBytes {
    let start = 0;
    while (start < bytes.length - 1 && bytes[start] === 0) start++;
    const magnitude = bytes.slice(start);
    const needsPadding = magnitude.length === 0 || (magnitude[0] & 0x80) !== 0;
    const content = needsPadding ? concat([new Uint8Array([0]), magnitude]) : magnitude;
    return tlv(TAG_INTEGER, content.length === 0 ? new Uint8Array([0]) : content);
}

export function integerFromNumber(value: number): DerBytes {
    const bytes: number[] = [];
    let v = value;
    do {
        bytes.unshift(v & 0xff);
        v = Math.floor(v / 256);
    } while (v > 0);
    return integerFromBytes(new Uint8Array(bytes));
}

export function boolean(value: boolean): DerBytes {
    return tlv(TAG_BOOLEAN, new Uint8Array([value ? 0xff : 0x00]));
}

export function nullValue(): DerBytes {
    return tlv(TAG_NULL, new Uint8Array(0));
}

export function bitString(content: DerBytes, unusedBits = 0): DerBytes {
    return tlv(TAG_BIT_STRING, concat([new Uint8Array([unusedBits]), content]));
}

export function octetString(content: DerBytes): DerBytes {
    return tlv(TAG_OCTET_STRING, content);
}

function stringTlv(tag: number, text: string): DerBytes {
    return tlv(tag, Buffer.from(text, 'utf8'));
}

export function utf8String(text: string): DerBytes {
    return stringTlv(TAG_UTF8_STRING, text);
}

export function printableString(text: string): DerBytes {
    return stringTlv(TAG_PRINTABLE_STRING, text);
}

export function ia5String(text: string): DerBytes {
    return stringTlv(TAG_IA5_STRING, text);
}

function pad2(value: number): string {
    return value < 10 ? `0${value}` : String(value);
}

/**
 * UTCTime for 1950..2049, GeneralizedTime otherwise (RFC 5280). Both include
 * seconds and a trailing `Z`.
 */
export function directoryStringTime(date: Date): DerBytes {
    const year = date.getUTCFullYear();
    const body =
        `${pad2(year % 100)}${pad2(date.getUTCMonth() + 1)}${pad2(date.getUTCDate())}` +
        `${pad2(date.getUTCHours())}${pad2(date.getUTCMinutes())}${pad2(date.getUTCSeconds())}Z`;
    if (year >= 1950 && year < 2050) {
        return tlv(TAG_UTC_TIME, Buffer.from(body, 'ascii'));
    }
    return tlv(TAG_GENERALIZED_TIME, Buffer.from(`${year}${body}`, 'ascii'));
}

function encodeOidArc(value: number): DerBytes {
    const bytes: number[] = [value & 0x7f];
    value = Math.floor(value / 128);
    while (value > 0) {
        bytes.unshift((value & 0x7f) | 0x80);
        value = Math.floor(value / 128);
    }
    return new Uint8Array(bytes);
}

/** Encode a dotted OID string (e.g. `2.5.4.3`). */
export function oid(dotted: string): DerBytes {
    const arcs = dotted.split('.').map((part) => Number.parseInt(part, 10));
    if (arcs.length < 2 || arcs.some((arc) => !Number.isInteger(arc) || arc < 0)) {
        throw new Error(`Invalid OID: ${dotted}`);
    }
    const first = encodeOidArc(arcs[0] * 40 + arcs[1]);
    const rest = concat(arcs.slice(2).map(encodeOidArc));
    return tlv(0x06, concat([first, rest]));
}

/** Explicit context tag (constructed), e.g. `[0]` wrapping a version INTEGER. */
export function explicit(tagNumber: number, content: DerBytes): DerBytes {
    return tlv(0xa0 | tagNumber, content);
}

/**
 * Implicit context tag for a complete inner TLV — replaces the inner tag while
 * keeping its content, e.g. `[2] dNSName` around an IA5String TLV.
 */
export function implicit(tagNumber: number, innerTlv: DerBytes): DerBytes {
    return tlv(0x80 | tagNumber, readTlv(innerTlv).content);
}

/** Implicit context tag around raw content, e.g. `[7] iPAddress` OCTET STRING bytes. */
export function implicitRaw(tagNumber: number, content: DerBytes): DerBytes {
    return tlv(0x80 | tagNumber, content);
}

export interface Tlv {
    tag: number;
    /** Content bytes. */
    content: DerBytes;
    /** Offset of the next TLV in the buffer. */
    next: number;
}

/** Read one TLV starting at `offset`. Only used on buffers we built ourselves. */
export function readTlv(buffer: DerBytes, offset = 0): Tlv {
    const tag = buffer[offset];
    let cursor = offset + 1;
    const firstLength = buffer[cursor++];
    let length: number;
    if (firstLength < 0x80) {
        length = firstLength;
    } else {
        const lengthBytes = firstLength & 0x7f;
        length = 0;
        for (let i = 0; i < lengthBytes; i++) {
            length = length * 256 + buffer[cursor++];
        }
    }
    return {
        tag,
        content: buffer.slice(cursor, cursor + length),
        next: cursor + length,
    };
}

export function pemEncode(label: string, der: DerBytes): string {
    const base64 = Buffer.from(der).toString('base64');
    const lines = base64.match(/.{1,64}/g) ?? [];
    return `-----BEGIN ${label}-----\n${lines.join('\n')}\n-----END ${label}-----\n`;
}

/** Extract the DER payload from a single PEM block. */
export function pemDecode(pem: string): DerBytes {
    const match = pem.match(/-----BEGIN [^-]+-----\s+([A-Za-z0-9+/=\s]+?)-----END/);
    if (!match) {
        throw new Error('Unrecognized PEM format');
    }
    return new Uint8Array(Buffer.from(match[1].replace(/\s+/g, ''), 'base64'));
}
