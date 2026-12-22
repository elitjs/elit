/**
 * @elitjs/certificate — self-signed X.509 certificate generation.
 *
 * Drop-in replacement for the `selfsigned` package:
 *
 * ```js
 * import selfsigned from '@elitjs/certificate';
 * const pems = selfsigned.generate(
 *   [{ name: 'commonName', value: 'localhost' }],
 *   { keySize: 2048, days: 30, algorithm: 'sha256' },
 * );
 * // pems.private, pems.public, pems.cert, pems.fingerprint
 * ```
 */

import { generate } from './generate';

export { generate };
export default { generate };

export type {
    AltName,
    CertificateAttribute,
    CertificateExtension,
    ClientCertificateOptions,
    GenerateCallback,
    GenerateOptions,
    KeyPairPems,
    Pems,
} from './types';
