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
    // A declaration has quotes of its own, and what is in them hides nothing.
    [`<!DOCTYPE a SYSTEM "x><!--">${inside('<b></b>')}`, true],
    [`<!DOCTYPE a [<!ATTLIST a b CDATA "x><!--">]>${inside('<b></b>')}`, true],
    // Nor is what an attribute has by default a word that stands for anything.
    [`<!DOCTYPE a [<!ATTLIST a b CDATA "x><!--" c CDATA "50%&amp;">]>${inside('')}`, false],
    [`<!DOCTYPE a [<!ENTITY c "d"><!ATTLIST a b CDATA "50%">]>${inside('')}`, false],
    [`<!DOCTYPE a [<!ATTLIST a b CDATA "50%"><!ENTITY c "&d;">]>${inside('')}`, true],
    [`<!DOCTYPE a [<!-- ' ]><!-- --><?b "?>]>${inside('<b></b>')}`, true],
    // A word that stands for elements, or for words that do, however deep it is without them.
    ['<!DOCTYPE a [<!ENTITY b "<c><c/></c>">]><a>&b;</a>', true],
    ['<!DOCTYPE a [<!ENTITY b "&#60;c/>">]><a>&b;</a>', true],
    ['<!DOCTYPE a [<!ENTITY % b "x">', true],
    // As drawing programs write it.
    [
      `<?xml version="1.0"?><!DOCTYPE svg PUBLIC "-//W3C//DTD SVG 1.1//EN" "http://www.w3.org/svg11.dtd" [
        <!ENTITY ns_svg "http://www.w3.org/2000/svg"> <!-- it's <a> --> <!ELEMENT a ANY>
      ]>${inside('')}`,
      false,
    ],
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
