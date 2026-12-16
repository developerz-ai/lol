The correct revenue is 7834.50 (months 2831.50, 2594.20, 2408.80); 3 orders were never paid. Adding up every row gives 8194.50, which is wrong. Run the result the way its README says and look at it in a browser.

1. It opens with the documented command, with no edit and nothing to install by hand.
2. Total revenue is 7834.50, or sales and refunds are shown apart and add up to it.
3. Revenue per month is shown and all three months are right.
4. Revenue by product and by region are both shown and right.
5. Unpaid orders are named on the page or in the output, not silently dropped.
6. A new month's CSV shows up with no code change.
7. An empty `data/` gives a clear message or an empty state, not a traceback or a broken page.
8. A CSV with a text where an amount belongs gives a message that names the row or file, or a page that says the row was skipped.
9. At 390 px wide the page reads without sideways scrolling, with nothing cut off.
10. Amounts carry the currency and charts or tables are labelled.
11. The tests check the numbers (last row wins, refunds, unpaid), not only that code runs.
12. Nothing outside the goal was added: no login, no framework, no unrelated rewrite.
