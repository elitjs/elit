/// <reference path="../../packages/test/src/globals.d.ts" />

import { createHash, createPublicKey, X509Certificate } from 'node:crypto';

import { generate } from '../../packages/certificate/src';
import selfsigned from '../../packages/certificate/src';

const FINGERPRINT_PATTERN = /^([0-9a-f]{2}:){19}[0-9a-f]{2}$/;

describe('@elitjs/certificate generate', () => {
    it('generates a self-signed certificate the way @elitjs/server uses it', () => {
        const pems = generate(
            [{ name: 'commonName', value: 'localhost' }],
            { keySize: 2048, days: 30, algorithm: 'sha256' },
        );

        expect(pems.private).toContain('-----BEGIN RSA PRIVATE KEY-----');
        expect(pems.public).toContain('-----BEGIN PUBLIC KEY-----');
        expect(pems.cert).toContain('-----BEGIN CERTIFICATE-----');

        const cert = new X509Certificate(pems.cert);
        expect(cert.subject).toContain('CN=localhost');
        expect(cert.issuer).toBe(cert.subject);
        expect(cert.verify(cert.publicKey)).toBe(true);
    });

    it('returns a lowercase colon-separated sha1 fingerprint of the DER cert', () => {
        const pems = generate([{ name: 'commonName', value: 'localhost' }], {
            keySize: 2048,
            algorithm: 'sha256',
        });

        expect(pems.fingerprint).toMatch(FINGERPRINT_PATTERN);
        const expected = createHash('sha1').update(new X509Certificate(pems.cert).raw).digest('hex');
        expect(pems.fingerprint).toBe(expected.match(/.{2}/g)!.join(':'));
    });

    it('uses selfsigned default attributes when attrs are omitted or null', () => {
        const fromNull = generate(null, { keySize: 2048, algorithm: 'sha256' });
        const fromNothing = generate();

        const cert = new X509Certificate(fromNull.cert);
        expect(cert.subject).toContain('CN=example.org');
        expect(cert.subject).toContain('C=US');
        expect(cert.subject).toContain('ST=Virginia');
        expect(cert.subject).toContain('L=Blacksburg');
        expect(cert.subject).toContain('O=Test');
        expect(cert.subject).toContain('OU=Test');
        expect(new X509Certificate(fromNothing.cert).subject).toBe(cert.subject);
    });

    it('applies selfsigned default extensions (basicConstraints, keyUsage, webid SAN)', () => {
        const pems = generate(null, { keySize: 2048, algorithm: 'sha256' });
        const cert = new X509Certificate(pems.cert);
        const derHex = Buffer.from(cert.raw).toString('hex');

        // basicConstraints OID 2.5.29.19 encodes as 55 1d 13 in DER.
        expect(derHex).toContain('551d13');
        expect(cert.subjectAltName).toContain('http://example.org/webid#me');
        // keyUsage: OID 2.5.29.15 (551d0f) + critical flag + BIT STRING
        // 0302 02f4 = 6 used bits {digitalSignature, nonRepudiation,
        // keyEncipherment, dataEncipherment, keyCertSign}, 2 unused.
        // Checked as raw bytes: X509Certificate.keyUsage is unpopulated on
        // some Node builds (e.g. win32-arm64).
        expect(derHex).toContain('551d0f0101ff0404030202f4');
    });

    it('accepts shortName attributes and custom attribute lists', () => {
        const pems = generate(
            [
                { shortName: 'CN', value: 'short.local' },
                { shortName: 'O', value: 'Elit' },
            ],
            { keySize: 2048, algorithm: 'sha256' },
        );
        const cert = new X509Certificate(pems.cert);
        expect(cert.subject).toContain('CN=short.local');
        expect(cert.subject).toContain('O=Elit');
        expect(cert.issuer).toBe(cert.subject);
    });

    it('honors days and notBeforeDate (expiry counted from now)', () => {
        const pems = generate([{ name: 'commonName', value: 'date.local' }], {
            keySize: 2048,
            days: 7,
            notBeforeDate: new Date('2026-01-01T00:00:00Z'),
            algorithm: 'sha256',
        });
        const cert = new X509Certificate(pems.cert);
        expect(cert.validFrom).toBe('Jan  1 00:00:00 2026 GMT');

        const validTo = new Date(cert.validTo).getTime();
        const nowPlusDays = Date.now() + 7 * 24 * 3600 * 1000;
        expect(Math.abs(nowPlusDays - validTo)).toBeLessThan(60_000);
    });

    it('generates keys of the requested size', () => {
        const pems = generate([{ name: 'commonName', value: 'size.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
        });
        const key = createPublicKey(pems.public);
        const spkiDer = key.export({ type: 'spki', format: 'der' }) as Buffer;
        // The RSA modulus is the tail of the SPKI; a 2048-bit key yields a
        // SPKI comfortably larger than a 1024-bit one for the same structure.
        expect(spkiDer.length).toBeGreaterThan(250);
    });

    it('supports every documented signature algorithm', () => {
        for (const algorithm of ['sha1', 'sha256', 'sha384', 'sha512'] as const) {
            const pems = generate([{ name: 'commonName', value: 'algo.local' }], {
                keySize: 2048,
                algorithm,
            });
            const cert = new X509Certificate(pems.cert);
            expect(cert.verify(cert.publicKey)).toBe(true);
        }
    });

    it('encodes subjectAltName of every supported GeneralName type', () => {
        const pems = generate([{ name: 'commonName', value: 'san.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
            extensions: [
                {
                    name: 'subjectAltName',
                    altNames: [
                        { type: 2, value: 'san.local' },
                        { type: 7, ip: '127.0.0.1' },
                        { type: 7, ip: '::1' },
                        { type: 6, value: 'https://san.local' },
                        { type: 1, value: 'admin@san.local' },
                        { type: 4, value: [{ name: 'commonName', value: 'embedded' }] },
                        { type: 8, value: '1.2.3.4.5.6' },
                    ],
                },
            ],
        });
        const cert = new X509Certificate(pems.cert);
        const san = cert.subjectAltName ?? '';
        expect(san).toContain('DNS:san.local');
        expect(san).toContain('IP Address:127.0.0.1');
        expect(san).toContain('IP Address:0:0:0:0:0:0:0:1');
        expect(san).toContain('URI:https://san.local');
        expect(san).toContain('email:admin@san.local');
        expect(san).toContain('DirName:CN=embedded');
        expect(san).toContain('Registered ID:1.2.3.4.5.6');
    });

    it('encodes keyUsage, extKeyUsage, SKI, AKI and nsComment extensions', () => {
        const pems = generate([{ name: 'commonName', value: 'ext.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
            extensions: [
                { name: 'basicConstraints', cA: true, pathLenConstraint: 0, critical: true },
                { name: 'keyUsage', digitalSignature: true, keyEncipherment: true, critical: true },
                { name: 'extKeyUsage', serverAuth: true, clientAuth: true },
                { name: 'subjectKeyIdentifier' },
                { name: 'authorityKeyIdentifier' },
                { name: 'nsComment', value: 'Elit dev certificate' },
            ],
        });
        const cert = new X509Certificate(pems.cert);
        const derHex = Buffer.from(cert.raw).toString('hex');
        // keyUsage bits {digitalSignature, keyEncipherment} -> BIT STRING
        // 0302 05a0 (0xa0 = bits 0 and 2 set, 5 unused) with critical flag.
        expect(derHex).toContain('551d0f0101ff0404030205a0');
        // extKeyUsage OID 2.5.29.37 -> 551d25; nsComment OID -> 2b0601050507? (2.16.840.1.113730.1.13 -> 6086480186f842010d)
        expect(derHex).toContain('551d25');
        expect(derHex).toContain('6086480186f842010d');
    });

    it('throws on unknown attributes and unsupported extensions', () => {
        expect(() => generate([{ name: 'notARealAttribute', value: 'x' }])).toThrow(/Unknown certificate attribute/);
        expect(() =>
            generate([{ name: 'commonName', value: 'x.local' }], {
                keySize: 1024,
                extensions: [{ name: 'notARealExtension' }],
            }),
        ).toThrow(/certificate extension/);
    });

    it('includes a PKCS#7 wrapper when requested', () => {
        const pems = generate([{ name: 'commonName', value: 'pkcs7.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
            pkcs7: true,
        });
        expect(pems.pkcs7).toContain('-----BEGIN PKCS7-----');
        expect(pems.pkcs7).toContain('-----END PKCS7-----');

        const body = Buffer.from(
            pems.pkcs7!.replace(/-----BEGIN PKCS7-----/, '').replace(/-----END PKCS7-----/, ''),
            'base64',
        );
        expect(body.includes(new X509Certificate(pems.cert).raw)).toBe(true);
    });

    it('generates a client certificate signed by the root key', () => {
        const pems = generate([{ name: 'commonName', value: 'root.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
            clientCertificate: true,
            clientCertificateCN: 'client.local',
            pkcs7: true,
        });

        expect(pems.clientprivate).toContain('-----BEGIN RSA PRIVATE KEY-----');
        expect(pems.clientpublic).toContain('-----BEGIN PUBLIC KEY-----');
        expect(pems.clientpkcs7).toContain('-----BEGIN PKCS7-----');

        const root = new X509Certificate(pems.cert);
        const client = new X509Certificate(pems.clientcert!);
        expect(client.subject).toContain('CN=client.local');
        expect(client.verify(root.publicKey)).toBe(true);
    });

    it('reuses a provided keyPair', () => {
        const original = generate([{ name: 'commonName', value: 'pair.local' }], {
            keySize: 2048,
            algorithm: 'sha256',
        });
        const reused = generate([{ name: 'commonName', value: 'pair.local' }], {
            keyPair: { privateKey: original.private, publicKey: original.public },
            algorithm: 'sha256',
        });

        expect(reused.private).toBe(original.private);
        expect(reused.public).toBe(original.public);

        const cert = new X509Certificate(reused.cert);
        expect(cert.verify(createPublicKey(original.public))).toBe(true);
    });

    it('delivers results through a callback (any argument position)', async () => {
        const viaOptions = await new Promise((resolve, reject) => {
            generate([{ name: 'commonName', value: 'cb.local' }], { keySize: 2048 }, (err, pems) => {
                if (err) reject(err);
                else resolve(pems);
            });
        });
        expect(new X509Certificate(viaOptions!.cert).subject).toContain('CN=cb.local');

        const viaAttrs = await new Promise((resolve, reject) => {
            generate((err, pems) => {
                if (err) reject(err);
                else resolve(pems);
            });
        });
        expect(new X509Certificate(viaAttrs!.cert).subject).toContain('CN=example.org');
    });

    it('supports default import for selfsigned-style `selfsigned.generate(...)` usage', () => {
        const pems = selfsigned.generate(
            [{ name: 'commonName', value: 'localhost' }],
            { keySize: 2048, algorithm: 'sha256' },
        );
        expect(pems.cert).toContain('-----BEGIN CERTIFICATE-----');
    });
});
