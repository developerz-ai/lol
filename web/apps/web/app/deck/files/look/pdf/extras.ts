// What a few PDFs need beside pdf.js itself: a decoder for pictures of scanners, or the two fonts of
// signs that no system has. Each is fetched when a file asks for it.

type Packed = () => Promise<{ readonly default: string }>;

const PACKED: Readonly<Record<string, Packed>> = {
  'openjpeg.wasm': () => import('pdfjs-dist/wasm/openjpeg.wasm', { with: { type: 'base64' } }),
  'jbig2.wasm': () => import('pdfjs-dist/wasm/jbig2.wasm', { with: { type: 'base64' } }),
  'FoxitSymbol.pfb': () =>
    import('pdfjs-dist/standard_fonts/FoxitSymbol.pfb', { with: { type: 'base64' } }),
  'FoxitDingbats.pfb': () =>
    import('pdfjs-dist/standard_fonts/FoxitDingbats.pfb', { with: { type: 'base64' } }),
};

/** One that is not here is refused, and pdf.js goes on without. */
export const extraOf = async (name: string, all = PACKED): Promise<Uint8Array> => {
  const packed = Object.hasOwn(all, name) ? all[name] : undefined;
  if (packed === undefined) return Promise.reject(new RangeError(name));
  return Uint8Array.from(atob((await packed()).default), (sign) => sign.charCodeAt(0));
};

/** As pdf.js asks for them. */
export class Extras {
  fetch({ filename }: { readonly filename: string }): Promise<Uint8Array> {
    return extraOf(filename);
  }
}
