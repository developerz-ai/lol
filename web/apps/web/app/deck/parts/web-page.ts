// An address that came over the wire, from a relay that somebody else may run or from a model.

/** Only a web page is opened: a `javascript:` link would run here, beside the other relays. */
export const webPage = (address: string): string | undefined => {
  const page = URL.canParse(address) ? new URL(address) : undefined;
  return page?.protocol === 'https:' || page?.protocol === 'http:' ? page.href : undefined;
};
