/**
 * SMTP server helpers built on a from-scratch SMTP implementation on top of
 * `node:net`/`node:tls` — no third-party runtime dependencies.
 */

import { SMTPServer } from './smtp-server';

import { DEFAULT_SMTP_HOST, DEFAULT_SMTP_PORT } from './constants';
import { createSmtpServer, startSmtpServer } from './factory';

export { SMTPServer } from './smtp-server';
export { DEFAULT_SMTP_HOST, DEFAULT_SMTP_PORT } from './constants';
export { normalizeSmtpServerConfigs, resolveSmtpServerConfig } from './config';
export { createSmtpServer, startSmtpServer } from './factory';
export type {
  ElitSMTPServerConfig,
  ElitSMTPServerHandle,
  ElitSMTPServerInput,
  ResolvedElitSMTPServerConfig,
  SMTPServerAddress,
  SMTPServerAuthentication,
  SMTPServerAuthenticationResponse,
  SMTPServerDataStream,
  SMTPServerEnvelope,
  SMTPServerLogger,
  SMTPServerOptions,
  SMTPServerSession,
} from './types';

export default {
  SMTPServer,
  createSmtpServer,
  startSmtpServer,
  DEFAULT_SMTP_HOST,
  DEFAULT_SMTP_PORT,
};
