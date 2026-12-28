import { expect, test } from '@ultimat3/testing';
import { countOf, isDeeper } from './scan';

test('it is counted how often a sign stands in a text, and not further than asked', () => {
  expect([countOf('a,b,,', ','), countOf('a', ','), countOf(',,,,', ',', 2)]).toEqual([3, 0, 2]);
});

test('how deep elements stand in each other is seen before a browser reads them', () => {
  const inside = (text: string, deep = 3): string =>
    '<a>'.repeat(deep) + text + '</a>'.repeat(deep);
  for (const [xml, is] of [
    [inside(''), false],
    [inside('<b/>'.repeat(9)), false],
    [`<a>${inside('', 2).repeat(9)}</a>`, false],
    [inside('<b></b>'), true],
    [inside('<b c="/>"></b>'), true],
    [inside("<b c='\"/>'></b>"), true],
    [inside('<b\n></b>'), true],
    // What looks like an end and is none.
    [inside('<!--</a></a>--><b></b>'), true],
    [inside('<![CDATA[></a>]]><b></b>'), true],
    [inside('<?a ></a>?><b></b>'), true],
    [`<!DOCTYPE a [<!ENTITY b "></a></a></a>">]>${inside('<b></b>')}`, true],
    // And the other way round.
    [inside('<!--<b>--><![CDATA[<b>]]><?a <b>?><b c="<b>"/>'), false],
    // Not to its end: no browser reads on from there.
    [inside('<!--<b>'), false],
    [inside('<b c="'), true],
    ['', false],
  ] as const) {
    expect([xml, isDeeper(xml, 3)]).toEqual([xml, is]);
  }
});
