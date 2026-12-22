/**
 * PKCS#7 (signed-data) wrapping of a certificate, matching the `pems.pkcs7`
 * output selfsigned produced via node-forge: a SignedData with no signers
 * that just carries the certificate.
 */

import { OID } from './asn1-oids';
import { explicit, integerFromNumber, oid, pemEncode, sequence, setOf } from './asn1-der';
import type { DerBytes } from './asn1-der';

const OID_SIGNED_DATA = '1.2.840.113549.1.7.2';
const OID_DATA = '1.2.840.113549.1.7.1';

/** Wrap a DER certificate in a PKCS#7 ContentInfo/SignedData and PEM-encode it. */
export function certificateToPkcs7Pem(certDer: DerBytes): string {
    const signedData = sequence(
        integerFromNumber(1),
        setOf(),
        sequence(oid(OID_DATA)),
        explicit(0, certDer),
        setOf(),
    );
    const contentInfo = sequence(oid(OID_SIGNED_DATA), explicit(0, signedData));
    return pemEncode('PKCS7', contentInfo);
}
