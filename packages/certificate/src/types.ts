/**
 * Public types for @elitjs/certificate.
 *
 * The API mirrors the `selfsigned` package (v2.x): `generate(attrs, options)`
 * returning a `pems` object with `private`, `public`, `cert` and `fingerprint`.
 */

/** One RelativeDistinguishedName entry. Either `name` or `shortName` must be set. */
export interface CertificateAttribute {
    /** Full attribute name, e.g. `commonName`, `countryName`. */
    name?: string;
    /** Short attribute name, e.g. `CN`, `C`, `ST`, `O`, `OU`. */
    shortName?: string;
    value: string;
}

export interface AltName {
    /**
     * GeneralName tag:
     * 1 = rfc822Name (email), 2 = dNSName, 4 = directoryName,
     * 6 = uniformResourceIdentifier, 7 = iPAddress, 8 = registeredID.
     */
    type: 1 | 2 | 4 | 6 | 7 | 8;
    /**
     * Value for the given type: text for types 1/2/6, dotted OID for type 8,
     * IP address string (`1.2.3.4` or `::1`) for type 7, or an attribute array
     * for type 4.
     */
    value?: string | CertificateAttribute[];
    /** Alias for `value` on type 7 (iPAddress). */
    ip?: string;
    /** Alias for `value` on type 2 (dNSName). */
    dns?: string;
    /** Alias for `value` on type 1 (rfc822Name). */
    email?: string;
    /** Alias for `value` on type 6 (uniformResourceIdentifier). */
    uri?: string;
}

/**
 * X.509 extension descriptor using the same object shape as `selfsigned`
 * (via node-forge): `{ name: 'subjectAltName', altNames: [...] }` etc.
 */
export interface CertificateExtension {
    /** Extension name (see the encoders in x509-extensions.ts) or a dotted OID. */
    name: string;
    /** Overrides the default criticality. `basicConstraints` and `keyUsage` default to critical. */
    critical?: boolean;
    /** basicConstraints */
    cA?: boolean;
    pathLenConstraint?: number;
    /** subjectAltName */
    altNames?: AltName[];
    /** keyUsage flags */
    digitalSignature?: boolean;
    nonRepudiation?: boolean;
    /** Alias of `nonRepudiation`. */
    contentCommitment?: boolean;
    keyEncipherment?: boolean;
    dataEncipherment?: boolean;
    keyAgreement?: boolean;
    keyCertSign?: boolean;
    cRLSign?: boolean;
    encipherOnly?: boolean;
    decipherOnly?: boolean;
    /** extKeyUsage flags */
    serverAuth?: boolean;
    clientAuth?: boolean;
    codeSigning?: boolean;
    emailProtection?: boolean;
    timeStamping?: boolean;
    ocspSigning?: boolean;
    anyExtendedKeyUsage?: boolean;
    /** authorityKeyIdentifier */
    keyIdentifier?: boolean;
    authorityCertIssuer?: AltName[];
    authorityCertSerialNumber?: string;
    /** nsComment (IA5String value) */
    value?: string;
}

export interface KeyPairPems {
    /** PEM-encoded private key (`-----BEGIN RSA PRIVATE KEY-----`). */
    privateKey: string;
    /** PEM-encoded public key (`-----BEGIN PUBLIC KEY-----`). */
    publicKey: string;
}

export interface ClientCertificateOptions {
    /** RSA modulus length in bits for the client key (default 1024). */
    keySize?: number;
    /** Client certificate common name (default `John Doe jdoe123`). */
    cn?: string;
}

export interface GenerateOptions {
    /** The size for the RSA private key in bits (default 1024). */
    keySize?: number;
    /** How long till expiry of the signed certificate, in days (default 365). */
    days?: number;
    /** Date before which the certificate is not valid (default now). */
    notBeforeDate?: Date;
    /** Signature algorithm: `sha1` (default), `sha256`, `sha384` or `sha512`. */
    algorithm?: 'sha1' | 'sha256' | 'sha384' | 'sha512';
    /**
     * Additional X.509 extensions. When omitted, selfsigned's defaults are used
     * (basicConstraints cA, a broad keyUsage and a `http://example.org/webid#me`
     * subjectAltName URI).
     */
    extensions?: CertificateExtension[];
    /** Include a PKCS#7 (signed-data) wrapping of the certificate in the output. */
    pkcs7?: boolean;
    /** Also generate a client certificate signed by the generated certificate. */
    clientCertificate?: boolean | ClientCertificateOptions;
    /** RSA key size in bits for the client certificate (default 1024). */
    clientCertificateKeySize?: number;
    /** Common name of the client certificate (default `John Doe jdoe123`). */
    clientCertificateCN?: string;
    /** Reuse an existing RSA key pair (PEM strings) instead of generating one. */
    keyPair?: KeyPairPems;
}

export interface Pems {
    /** PEM private key. */
    private: string;
    /** PEM public key. */
    public: string;
    /** PEM certificate. */
    cert: string;
    /** SHA-1 certificate fingerprint, colon-separated lowercase hex. */
    fingerprint: string;
    /** PKCS#7 PEM, present when `options.pkcs7` is set. */
    pkcs7?: string;
    /** Present when `options.clientCertificate` is set. */
    clientprivate?: string;
    clientpublic?: string;
    clientcert?: string;
    clientpkcs7?: string;
}

export type GenerateCallback = (err: Error | null, pems?: Pems) => void;
