/**
 * X.509 extension encoders accepting the node-forge style extension objects
 * that selfsigned passes through, e.g.
 * `{ name: 'subjectAltName', altNames: [{ type: 2, value: 'localhost' }] }`.
 */

import { createHash } from 'node:crypto';
import { isIPv4, isIPv6 } from 'node:net';

import { EXTENDED_KEY_USAGE_OIDS, extensionOid } from './asn1-oids';
import {
    bitString,
    boolean,
    explicit,
    ia5String,
    implicit,
    implicitRaw,
    integerFromBytes,
    integerFromNumber,
    octetString,
    oid,
    readTlv,
    sequence,
} from './asn1-der';
import type { DerBytes } from './asn1-der';
import { encodeName } from './x509-name';
import type { AltName, CertificateAttribute, CertificateExtension } from './types';

/** Extract the key identifier (RFC 5280 method 1): SHA-1 over the SPKI bit-string content. */
export function subjectKeyIdentifierFromSpki(spki: DerBytes): DerBytes {
    const outer = readTlv(spki);
    if (outer.tag !== 0x30) throw new Error('Malformed SubjectPublicKeyInfo');
    const algorithm = readTlv(outer.content);
    const publicKey = readTlv(outer.content.subarray(algorithm.next));
    if (publicKey.tag !== 0x03) throw new Error('Malformed SubjectPublicKeyInfo');
    // Skip the unused-bits octet of the BIT STRING.
    return new Uint8Array(createHash('sha1').update(publicKey.content.subarray(1)).digest());
}

function ipv4ToBytes(ip: string): DerBytes {
    const parts = ip.split('.').map((part) => Number.parseInt(part, 10));
    if (parts.length !== 4 || parts.some((part) => !Number.isInteger(part) || part < 0 || part > 255)) {
        throw new Error(`Invalid IPv4 address: ${ip}`);
    }
    return new Uint8Array(parts);
}

function ipv6ToBytes(ip: string): DerBytes {
    // Split off an embedded IPv4 tail (e.g. `::ffff:127.0.0.1`).
    let head = ip;
    let tail: DerBytes = new Uint8Array(0);
    const v4Match = ip.match(/^(.*):((?:\d{1,3}\.){3}\d{1,3})$/);
    if (v4Match) {
        head = v4Match[1];
        tail = ipv4ToBytes(v4Match[2]);
    }

    const halves = head.split('::');
    if (halves.length > 2) {
        throw new Error(`Invalid IPv6 address: ${ip}`);
    }
    const left = halves[0] ? halves[0].split(':') : [];
    const right = halves.length === 2 && halves[1] ? halves[1].split(':') : [];
    const totalGroups = left.length + right.length + tail.length / 2;
    const missing = 8 - totalGroups;
    if (missing < 0 || (halves.length === 1 && missing !== 0)) {
        throw new Error(`Invalid IPv6 address: ${ip}`);
    }

    const groups: DerBytes[] = [];
    const readGroup = (text: string): DerBytes => {
        if (!/^[0-9a-fA-F]{1,4}$/.test(text)) {
            throw new Error(`Invalid IPv6 address: ${ip}`);
        }
        const value = Number.parseInt(text, 16);
        return new Uint8Array([(value >> 8) & 0xff, value & 0xff]);
    };
    for (const part of left) groups.push(readGroup(part));
    for (let i = 0; i < missing; i++) groups.push(new Uint8Array(2));
    for (const part of right) groups.push(readGroup(part));
    groups.push(tail);
    return concatBytes(groups);
}

function concatBytes(parts: DerBytes[]): DerBytes {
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

function encodeIpAltName(ip: string): DerBytes {
    if (isIPv4(ip)) return implicitRaw(7, ipv4ToBytes(ip));
    if (isIPv6(ip)) return implicitRaw(7, ipv6ToBytes(ip));
    throw new Error(`Invalid IP address in subjectAltName: ${ip}`);
}

function encodeGeneralName(altName: AltName): DerBytes {
    const type = altName.type;
    if (altName.ip !== undefined) {
        return encodeIpAltName(altName.ip);
    }
    const value = altName.value ?? altName.dns ?? altName.email ?? altName.uri;
    if (value === undefined) {
        throw new Error(`subjectAltName entry is missing a value: ${JSON.stringify(altName)}`);
    }
    switch (type) {
        case 1: // rfc822Name
            return implicit(1, ia5String(String(value)));
        case 2: // dNSName
            return implicit(2, ia5String(String(value)));
        case 4: // directoryName — [4] EXPLICIT Name
            return explicit(4, encodeName(value as CertificateAttribute[]));
        case 6: // uniformResourceIdentifier
            return implicit(6, ia5String(String(value)));
        case 7: // iPAddress
            return encodeIpAltName(String(value));
        case 8: // registeredID
            return implicit(8, oid(String(value)));
        default:
            throw new Error(`Unsupported subjectAltName type: ${type}`);
    }
}

function encodeBasicConstraints(ext: CertificateExtension): DerBytes {
    const parts: DerBytes[] = [];
    if (ext.cA !== undefined && ext.cA !== false) {
        parts.push(boolean(true));
    }
    if (ext.pathLenConstraint !== undefined) {
        parts.push(integerFromNumber(ext.pathLenConstraint));
    }
    return sequence(...parts);
}

const KEY_USAGE_BITS: Array<[keyof CertificateExtension, number]> = [
    ['digitalSignature', 0],
    ['nonRepudiation', 1],
    ['keyEncipherment', 2],
    ['dataEncipherment', 3],
    ['keyAgreement', 4],
    ['keyCertSign', 5],
    ['cRLSign', 6],
    ['encipherOnly', 7],
    ['decipherOnly', 8],
];

function encodeKeyUsage(ext: CertificateExtension): DerBytes {
    const bits = new Set<number>();
    for (const [key, bit] of KEY_USAGE_BITS) {
        if (ext[key] === true) bits.add(bit);
    }
    if (ext.contentCommitment === true) bits.add(1); // alias of nonRepudiation
    if (bits.size === 0) {
        throw new Error('keyUsage extension requires at least one usage flag');
    }
    const highest = Math.max(...bits);
    const byteCount = Math.floor(highest / 8) + 1;
    const bytes = new Uint8Array(byteCount);
    for (const bit of bits) {
        bytes[byteCount - 1 - Math.floor(bit / 8)] |= 0x80 >> (bit % 8);
    }
    const unusedBits = byteCount * 8 - (highest + 1);
    return bitString(bytes, unusedBits);
}

function encodeExtKeyUsage(ext: CertificateExtension): DerBytes {
    const oids: DerBytes[] = [];
    const seen = new Set<string>();
    for (const [key, value] of Object.entries(ext)) {
        if (value !== true) continue;
        const known = EXTENDED_KEY_USAGE_OIDS[key];
        if (known) {
            if (!seen.has(known)) {
                seen.add(known);
                oids.push(oid(known));
            }
            continue;
        }
        // Allow dotted OIDs as custom EKU keys.
        if (key !== 'name' && key !== 'critical' && /^\d+(\.\d+)+$/.test(key)) {
            if (!seen.has(key)) {
                seen.add(key);
                oids.push(oid(key));
            }
        }
    }
    if (oids.length === 0) {
        throw new Error('extKeyUsage extension requires at least one usage');
    }
    return sequence(...oids);
}

function encodeSubjectAltName(ext: CertificateExtension): DerBytes {
    const altNames = ext.altNames ?? [];
    if (altNames.length === 0) {
        throw new Error('subjectAltName extension requires altNames');
    }
    return sequence(...altNames.map(encodeGeneralName));
}

function encodeAuthorityKeyIdentifier(ext: CertificateExtension, issuerSki: DerBytes, issuerSerial: DerBytes): DerBytes {
    const parts: DerBytes[] = [];
    if (ext.keyIdentifier !== false) {
        parts.push(implicitRaw(0, issuerSki));
    }
    if (ext.authorityCertIssuer) {
        parts.push(explicit(1, sequence(...ext.authorityCertIssuer.map(encodeGeneralName))));
    }
    if (ext.authorityCertSerialNumber) {
        const hex = ext.authorityCertSerialNumber.replace(/[^0-9a-fA-F]/g, '');
        parts.push(implicit(2, integerFromBytes(hexToBytes(hex))));
    } else {
        parts.push(implicit(2, integerFromBytes(issuerSerial)));
    }
    return sequence(...parts);
}

function hexToBytes(hex: string): DerBytes {
    const normalized = hex.length % 2 === 0 ? hex : `0${hex}`;
    const bytes = new Uint8Array(normalized.length / 2);
    for (let i = 0; i < bytes.length; i++) {
        bytes[i] = Number.parseInt(normalized.slice(i * 2, i * 2 + 2), 16);
    }
    return bytes;
}

function encodeExtensionValue(ext: CertificateExtension, ctx: ExtensionContext): DerBytes {
    switch (ext.name) {
        case 'basicConstraints':
            return encodeBasicConstraints(ext);
        case 'keyUsage':
            return encodeKeyUsage(ext);
        case 'extKeyUsage':
            return encodeExtKeyUsage(ext);
        case 'subjectAltName':
            return encodeSubjectAltName(ext);
        case 'subjectKeyIdentifier':
            return octetString(ctx.subjectSki);
        case 'authorityKeyIdentifier':
            return encodeAuthorityKeyIdentifier(ext, ctx.issuerSki, ctx.issuerSerial);
        case 'nsComment':
            if (ext.value === undefined) {
                throw new Error('nsComment extension requires a value');
            }
            return ia5String(ext.value);
        default: {
            // Support raw dotted-OID extensions carrying a plain string value.
            if (/^\d+(\.\d+)+$/.test(ext.name) && ext.value !== undefined) {
                return ia5String(ext.value);
            }
            throw new Error(`Unsupported certificate extension: ${ext.name}`);
        }
    }
}

export interface ExtensionContext {
    /** SubjectPublicKeyInfo key identifier of the certificate being built. */
    subjectSki: DerBytes;
    /** Key identifier of the issuer (same as subject for self-signed certs). */
    issuerSki: DerBytes;
    /** Serial number magnitude of the issuer. */
    issuerSerial: DerBytes;
}

/** Extensions that default to critical when `critical` is unspecified. */
const DEFAULT_CRITICAL = new Set(['basicConstraints', 'keyUsage']);

/** Encode one Extension (SEQUENCE { extnID, critical?, extnValue }). */
export function encodeExtension(ext: CertificateExtension, ctx: ExtensionContext): DerBytes {
    const value = octetString(encodeExtensionValue(ext, ctx));
    const critical = ext.critical ?? DEFAULT_CRITICAL.has(ext.name);
    const parts: DerBytes[] = [oid(extensionOid(ext.name))];
    if (critical) {
        parts.push(boolean(true));
    }
    parts.push(value);
    return sequence(...parts);
}
