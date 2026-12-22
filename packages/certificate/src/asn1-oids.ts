/**
 * OID tables for X.509: signature algorithms, DN attributes (with the
 * `name`/`shortName` spellings selfsigned accepts) and standard extensions.
 */

export const OID = {
    rsaEncryption: '1.2.840.113549.1.1.1',
    sha1WithRSAEncryption: '1.2.840.113549.1.1.5',
    sha256WithRSAEncryption: '1.2.840.113549.1.1.11',
    sha384WithRSAEncryption: '1.2.840.113549.1.1.12',
    sha512WithRSAEncryption: '1.2.840.113549.1.1.13',
    pkcs9EmailAddress: '1.2.840.113549.1.9.1',
    // X.500 attribute types
    commonName: '2.5.4.3',
    surname: '2.5.4.4',
    serialNumber: '2.5.4.5',
    countryName: '2.5.4.6',
    localityName: '2.5.4.7',
    stateOrProvinceName: '2.5.4.8',
    streetAddress: '2.5.4.9',
    organizationName: '2.5.4.10',
    organizationalUnitName: '2.5.4.11',
    title: '2.5.4.12',
    description: '2.5.4.13',
    businessCategory: '2.5.4.15',
    postalAddress: '2.5.4.16',
    postalCode: '2.5.4.17',
    givenName: '2.5.4.42',
    initials: '2.5.4.43',
    generationQualifier: '2.5.4.44',
    dnQualifier: '2.5.4.46',
    pseudonym: '2.5.4.65',
    // other well-known DNs
    userId: '0.9.2342.19200300.100.1.1',
    domainComponent: '0.9.2342.19200300.100.1.25',
    // certificate extensions
    subjectKeyIdentifier: '2.5.29.14',
    keyUsage: '2.5.29.15',
    subjectAltName: '2.5.29.17',
    basicConstraints: '2.5.29.19',
    cRLNumber: '2.5.29.20',
    cRLDistributionPoints: '2.5.29.31',
    authorityKeyIdentifier: '2.5.29.35',
    extKeyUsage: '2.5.29.37',
    // netscape
    nsComment: '2.16.840.1.113730.1.13',
} as const;

export type AttrEncoding = 'utf8' | 'printable' | 'ia5';

export interface DnAttributeDef {
    oid: string;
    /** RFC 5280 preferred encoding for the value. */
    encoding: AttrEncoding;
}

/**
 * Distinguished-name attribute lookup. Keys cover both full names
 * (`commonName`) and short names (`CN`), matching what selfsigned accepted.
 */
export const DN_ATTRIBUTES: Record<string, DnAttributeDef> = {
    commonName: { oid: OID.commonName, encoding: 'utf8' },
    CN: { oid: OID.commonName, encoding: 'utf8' },
    surname: { oid: OID.surname, encoding: 'utf8' },
    SN: { oid: OID.surname, encoding: 'utf8' },
    serialNumber: { oid: OID.serialNumber, encoding: 'printable' },
    countryName: { oid: OID.countryName, encoding: 'printable' },
    C: { oid: OID.countryName, encoding: 'printable' },
    localityName: { oid: OID.localityName, encoding: 'utf8' },
    L: { oid: OID.localityName, encoding: 'utf8' },
    stateOrProvinceName: { oid: OID.stateOrProvinceName, encoding: 'utf8' },
    ST: { oid: OID.stateOrProvinceName, encoding: 'utf8' },
    street: { oid: OID.streetAddress, encoding: 'utf8' },
    streetAddress: { oid: OID.streetAddress, encoding: 'utf8' },
    organizationName: { oid: OID.organizationName, encoding: 'utf8' },
    O: { oid: OID.organizationName, encoding: 'utf8' },
    organizationalUnitName: { oid: OID.organizationalUnitName, encoding: 'utf8' },
    OU: { oid: OID.organizationalUnitName, encoding: 'utf8' },
    title: { oid: OID.title, encoding: 'utf8' },
    description: { oid: OID.description, encoding: 'utf8' },
    businessCategory: { oid: OID.businessCategory, encoding: 'utf8' },
    postalAddress: { oid: OID.postalAddress, encoding: 'utf8' },
    postalCode: { oid: OID.postalCode, encoding: 'utf8' },
    givenName: { oid: OID.givenName, encoding: 'utf8' },
    GN: { oid: OID.givenName, encoding: 'utf8' },
    G: { oid: OID.givenName, encoding: 'utf8' },
    initials: { oid: OID.initials, encoding: 'utf8' },
    generationQualifier: { oid: OID.generationQualifier, encoding: 'utf8' },
    dnQualifier: { oid: OID.dnQualifier, encoding: 'printable' },
    pseudonym: { oid: OID.pseudonym, encoding: 'utf8' },
    emailAddress: { oid: OID.pkcs9EmailAddress, encoding: 'ia5' },
    EA: { oid: OID.pkcs9EmailAddress, encoding: 'ia5' },
    userId: { oid: OID.userId, encoding: 'utf8' },
    UID: { oid: OID.userId, encoding: 'utf8' },
    domainComponent: { oid: OID.domainComponent, encoding: 'ia5' },
    DC: { oid: OID.domainComponent, encoding: 'ia5' },
    dc: { oid: OID.domainComponent, encoding: 'ia5' },
};

const EXTENSION_OIDS: Record<string, string> = {
    basicConstraints: OID.basicConstraints,
    keyUsage: OID.keyUsage,
    extKeyUsage: OID.extKeyUsage,
    subjectAltName: OID.subjectAltName,
    subjectKeyIdentifier: OID.subjectKeyIdentifier,
    authorityKeyIdentifier: OID.authorityKeyIdentifier,
    nsComment: OID.nsComment,
    cRLNumber: OID.cRLNumber,
    cRLDistributionPoints: OID.cRLDistributionPoints,
};

/** Resolve an extension `name` (friendly name or dotted OID) to its OID. */
export function extensionOid(name: string): string {
    if (EXTENSION_OIDS[name]) return EXTENSION_OIDS[name];
    if (/^\d+(\.\d+)+$/.test(name)) return name;
    throw new Error(`Unknown certificate extension: ${name}`);
}

export const EXTENDED_KEY_USAGE_OIDS: Record<string, string> = {
    serverAuth: '1.3.6.1.5.5.7.3.1',
    clientAuth: '1.3.6.1.5.5.7.3.2',
    codeSigning: '1.3.6.1.5.5.7.3.3',
    emailProtection: '1.3.6.1.5.5.7.3.4',
    timeStamping: '1.3.6.1.5.5.7.3.8',
    ocspSigning: '1.3.6.1.5.5.7.3.9',
    anyExtendedKeyUsage: '2.5.29.37.0',
};

/** Map a hash algorithm name (selfsigned's `algorithm` option) to its sig alg OID. */
export function signatureAlgorithmOid(algorithm: string): string {
    switch (algorithm) {
        case 'sha256':
            return OID.sha256WithRSAEncryption;
        case 'sha384':
            return OID.sha384WithRSAEncryption;
        case 'sha512':
            return OID.sha512WithRSAEncryption;
        case 'sha1':
            return OID.sha1WithRSAEncryption;
        default:
            throw new Error(`Unsupported signature algorithm: ${algorithm}`);
    }
}

export function hashAlgorithmName(algorithm: string): 'sha1' | 'sha256' | 'sha384' | 'sha512' {
    switch (algorithm) {
        case 'sha256':
        case 'sha384':
        case 'sha512':
        case 'sha1':
            return algorithm;
        default:
            throw new Error(`Unsupported signature algorithm: ${algorithm}`);
    }
}
