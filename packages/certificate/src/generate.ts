/**
 * Self-signed X.509 certificate generation, API-compatible with the
 * `selfsigned` package (v2.x): `generate(attrs, options[, callback])`.
 *
 * Implemented from scratch on top of `node:crypto` plus an in-repo ASN.1 DER
 * encoder — no third-party runtime dependencies.
 */

import { createPrivateKey, createPublicKey, generateKeyPairSync, randomBytes, sign, verify, X509Certificate } from 'node:crypto';

import { hashAlgorithmName, signatureAlgorithmOid } from './asn1-oids';
import {
    bitString,
    directoryStringTime,
    explicit,
    integerFromBytes,
    nullValue,
    oid,
    pemEncode,
    sequence,
} from './asn1-der';
import type { DerBytes } from './asn1-der';
import { encodeName } from './x509-name';
import { encodeExtension, subjectKeyIdentifierFromSpki } from './x509-extensions';
import { certificateToPkcs7Pem } from './pkcs7';
import type {
    CertificateAttribute,
    CertificateExtension,
    GenerateCallback,
    GenerateOptions,
    Pems,
} from './types';

/** Defaults selfsigned used when `attrs` is omitted or null. */
const DEFAULT_ATTRIBUTES: CertificateAttribute[] = [
    { name: 'commonName', value: 'example.org' },
    { name: 'countryName', value: 'US' },
    { shortName: 'ST', value: 'Virginia' },
    { name: 'localityName', value: 'Blacksburg' },
    { name: 'organizationName', value: 'Test' },
    { shortName: 'OU', value: 'Test' },
];

/** Default extensions selfsigned used when `options.extensions` is omitted. */
const DEFAULT_EXTENSIONS: CertificateExtension[] = [
    { name: 'basicConstraints', cA: true },
    {
        name: 'keyUsage',
        keyCertSign: true,
        digitalSignature: true,
        nonRepudiation: true,
        keyEncipherment: true,
        dataEncipherment: true,
    },
    {
        name: 'subjectAltName',
        altNames: [{ type: 6, value: 'http://example.org/webid#me' }],
    },
];

/**
 * Random serial from 9 bytes with the leading nibble forced below 8, exactly
 * like selfsigned's `toPositiveHex` trick (RFC 5280 requires positive serials).
 */
function generateSerialNumber(): DerBytes {
    for (;;) {
        const bytes = randomBytes(9);
        if (bytes.every((byte) => byte === 0)) continue;
        if (bytes[0] >= 0x80) {
            bytes[0] -= 0x80;
        }
        return bytes;
    }
}

interface KeyMaterial {
    privateKey: ReturnType<typeof createPrivateKey>;
    publicKey: ReturnType<typeof createPublicKey>;
    privatePem: string;
    publicPem: string;
    spkiDer: DerBytes;
    subjectSki: DerBytes;
}

function resolveKeyMaterial(options: { keySize?: number; keyPair?: GenerateOptions['keyPair'] }): KeyMaterial {
    let keyPair;
    if (options.keyPair) {
        keyPair = {
            privateKey: createPrivateKey(options.keyPair.privateKey),
            publicKey: createPublicKey(options.keyPair.publicKey),
        };
    } else {
        keyPair = generateKeyPairSync('rsa', {
            modulusLength: options.keySize ?? 1024,
        });
    }

    const privatePem = keyPair.privateKey.export({ type: 'pkcs1', format: 'pem' }).toString();
    const publicPem = keyPair.publicKey.export({ type: 'spki', format: 'pem' }).toString();
    const spkiDer = keyPair.publicKey.export({ type: 'spki', format: 'der' }) as Buffer;

    return {
        privateKey: keyPair.privateKey,
        publicKey: keyPair.publicKey,
        privatePem,
        publicPem,
        spkiDer,
        subjectSki: subjectKeyIdentifierFromSpki(spkiDer),
    };
}

interface CertificateValidity {
    notBefore: Date;
    notAfter: Date;
}

/** Build and sign one X.509 v3 certificate. */
function buildCertificate(
    subject: CertificateAttribute[],
    issuer: CertificateAttribute[],
    subjectKeys: KeyMaterial,
    signing: { privateKey: KeyMaterial['privateKey']; publicKey: KeyMaterial['publicKey'] },
    issuerSki: DerBytes,
    issuerSerial: DerBytes,
    validity: CertificateValidity,
    algorithm: string,
    extensions: CertificateExtension[],
): { certPem: string; certDer: DerBytes } {
    const hashName = hashAlgorithmName(algorithm);

    const parts: DerBytes[] = [
        explicit(0, integerFromBytes(new Uint8Array([2]))), // version v3
        integerFromBytes(issuerSerial),
        sequence(oid(signatureAlgorithmOid(algorithm)), nullValue()),
        encodeName(issuer),
        sequence(directoryStringTime(validity.notBefore), directoryStringTime(validity.notAfter)),
        encodeName(subject),
        subjectKeys.spkiDer,
    ];

    if (extensions.length > 0) {
        const extensionContext = {
            subjectSki: subjectKeys.subjectSki,
            issuerSki,
            issuerSerial,
        };
        parts.push(explicit(3, sequence(...extensions.map((ext) => encodeExtension(ext, extensionContext)))));
    }

    const tbsCertificate = sequence(...parts);
    const signature = new Uint8Array(sign(hashName, tbsCertificate, signing.privateKey));
    const certificate = sequence(
        tbsCertificate,
        sequence(oid(signatureAlgorithmOid(algorithm)), nullValue()),
        bitString(signature),
    );

    // Self-check equivalent to selfsigned's final forge chain verification:
    // the PEM must parse as X.509 and the signature must verify against the
    // signing key's public half.
    const certPem = pemEncode('CERTIFICATE', certificate);
    new X509Certificate(certPem);
    if (!verify(hashName, tbsCertificate, signing.publicKey, signature)) {
        throw new Error('Certificate could not be verified.');
    }

    return { certPem, certDer: certificate };
}

/**
 * The conventional X.509 "certificate fingerprint" (SHA-1 over the DER bytes,
 * colon-separated) — the exact value shape selfsigned's `pems.fingerprint`
 * exposed, matching what `openssl x509 -fingerprint` prints. It is
 * informational output only; nothing makes a security decision based on it.
 * The digest itself is computed by Node's crypto internals via
 * `X509Certificate.fingerprint` (uppercase) — lowercased here for the
 * selfsigned-compatible output shape.
 */
function toHexFingerprint(certificate: X509Certificate): string {
    return certificate.fingerprint.toLowerCase();
}

function generatePems(attrsInput: CertificateAttribute[] | null | undefined, options: GenerateOptions): Pems {
    const attrs = attrsInput ?? DEFAULT_ATTRIBUTES;
    const algorithm = options.algorithm ?? 'sha1';
    const keys = resolveKeyMaterial(options);

    const notBefore = options.notBeforeDate ?? new Date();
    const notAfter = new Date();
    notAfter.setDate(notAfter.getDate() + (options.days ?? 365));

    const { certPem, certDer } = buildCertificate(
        attrs, // subject
        attrs, // issuer (self-signed)
        keys,
        keys, // sign with the generated key
        keys.subjectSki,
        generateSerialNumber(),
        { notBefore, notAfter },
        algorithm,
        options.extensions ?? DEFAULT_EXTENSIONS,
    );

    const pems: Pems = {
        private: keys.privatePem,
        public: keys.publicPem,
        cert: certPem,
        fingerprint: toHexFingerprint(new X509Certificate(certPem)),
    };

    if (options.pkcs7) {
        pems.pkcs7 = certificateToPkcs7Pem(certDer);
    }

    if (options.clientCertificate) {
        const clientOptions = typeof options.clientCertificate === 'object' ? options.clientCertificate : {};
        const clientKeys = resolveKeyMaterial({
            keySize: options.clientCertificateKeySize ?? clientOptions.keySize ?? 1024,
        });

        // Clone attrs and swap the commonName, like selfsigned's client path.
        const clientCommonName = options.clientCertificateCN || clientOptions.cn || 'John Doe jdoe123';
        const clientAttrs = attrs.map((attr) =>
            attr.name === 'commonName' ? { ...attr, value: clientCommonName } : attr,
        );

        const clientNotBefore = new Date();
        const clientNotAfter = new Date();
        clientNotAfter.setFullYear(clientNotBefore.getFullYear() + 1);

        // selfsigned signs the client certificate with the parent key and
        // forge's default hash (sha1) — kept identical here.
        const { certPem: clientCertPem, certDer: clientCertDer } = buildCertificate(
            clientAttrs, // subject
            attrs, // issuer: the root certificate's subject
            clientKeys,
            keys, // signed by the root private key
            keys.subjectSki,
            generateSerialNumber(),
            { notBefore: clientNotBefore, notAfter: clientNotAfter },
            'sha1',
            [], // no extensions on the client certificate
        );

        pems.clientprivate = clientKeys.privatePem;
        pems.clientpublic = clientKeys.publicPem;
        pems.clientcert = clientCertPem;

        if (options.pkcs7) {
            pems.clientpkcs7 = certificateToPkcs7Pem(clientCertDer);
        }
    }

    return pems;
}

export function generate(attrs?: CertificateAttribute[] | null): Pems;
export function generate(attrs: CertificateAttribute[] | null | undefined, options?: GenerateOptions): Pems;
export function generate(
    attrs: CertificateAttribute[] | null | undefined,
    options: GenerateOptions | undefined,
    done: GenerateCallback,
): void;
export function generate(
    attrs?: CertificateAttribute[] | null | GenerateCallback,
    options?: GenerateOptions | GenerateCallback,
    done?: GenerateCallback,
): Pems | void {
    // selfsigned allowed the callback in any argument position.
    if (typeof attrs === 'function') {
        done = attrs;
        attrs = undefined;
    } else if (typeof options === 'function') {
        done = options;
        options = undefined;
    }

    if (done) {
        try {
            const pems = generatePems(attrs as CertificateAttribute[] | null | undefined, (options as GenerateOptions) ?? {});
            queueMicrotask(() => done!(null, pems));
        } catch (error) {
            queueMicrotask(() => done!(error instanceof Error ? error : new Error(String(error))));
        }
        return;
    }

    return generatePems(attrs as CertificateAttribute[] | null | undefined, (options as GenerateOptions) ?? {});
}
