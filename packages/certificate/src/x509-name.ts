/**
 * X.509 Name (RDNSequence) encoding for certificate subject/issuer fields.
 */

import type { CertificateAttribute } from './types';
import { DN_ATTRIBUTES, type AttrEncoding } from './asn1-oids';
import { ia5String, printableString, sequence, setOf, utf8String } from './asn1-der';
import { oid } from './asn1-der';
import type { DerBytes } from './asn1-der';

function encodeAttributeValue(encoding: AttrEncoding, value: string): DerBytes {
    switch (encoding) {
        case 'printable':
            return printableString(value);
        case 'ia5':
            return ia5String(value);
        default:
            return utf8String(value);
    }
}

/** Encode one RelativeDistinguishedName (SET OF AttributeTypeAndValue). */
export function encodeAttribute(attr: CertificateAttribute): DerBytes {
    const key = attr.name ?? attr.shortName;
    if (!key) {
        throw new Error('Certificate attribute requires either "name" or "shortName"');
    }
    if (attr.value === undefined) {
        throw new Error(`Certificate attribute "${key}" requires a "value"`);
    }
    const def = DN_ATTRIBUTES[key];
    if (!def) {
        throw new Error(`Unknown certificate attribute: ${key}`);
    }
    const typeAndValue = sequence(oid(def.oid), encodeAttributeValue(def.encoding, attr.value));
    return setOf(typeAndValue);
}

/** Encode a full RDNSequence (X.509 Name). */
export function encodeName(attrs: CertificateAttribute[]): DerBytes {
    return sequence(...attrs.map(encodeAttribute));
}
