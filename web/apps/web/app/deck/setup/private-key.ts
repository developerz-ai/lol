/** Whether it can be a private key at all; whether it is a good one the relay finds out. */
export const looksPrivate = (text: string): boolean =>
  /-----BEGIN [A-Z ]*PRIVATE KEY-----[\s\S]+-----END [A-Z ]*PRIVATE KEY-----/.test(text) ||
  /^PuTTY-User-Key-File-/m.test(text.trimStart());
