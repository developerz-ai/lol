// How pdf.js gets the parts of a file it wants: the first page of a large one needs little of it.
import type { PDFDataRangeTransport } from 'pdfjs-dist';
import type { Source } from '../source';

/** Fills in what pdf.js asks for, until it is aborted. */
export const partsOf = (
  transport: PDFDataRangeTransport,
  source: Pick<Source, 'read'>,
  fail: (error: unknown) => void,
): PDFDataRangeTransport => {
  transport.requestDataRange = (begin, end) => {
    source
      .read(begin, end - begin)
      .then((bytes) => transport.onDataRange(begin, bytes))
      .catch(fail);
  };
  return transport;
};
