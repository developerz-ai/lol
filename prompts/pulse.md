Write a progress pulse for an engineer glancing at a running job for two seconds. Use only the state below; invent nothing.

Goal: {{goal}}
Done-when items (met / open): {{done_when}}
Todo list: {{todo}}
PRs: {{prs}}
Live agents and their current action: {{agents}}
Recent tool lines: {{recent}}
Elapsed: {{elapsed}} · finished items so far and their durations: {{pace}}

Output exactly four lines, each ≤ 100 characters, fragments, no preamble or filler; results and blocks, not activity, because they are what the glance is for:
done    <what finished since the start, most important first; PR numbers>
now     <what is running right now, who on what>
next    <what remains, in order>
ETA     ~<minutes> min (±<minutes>) · PRs <merged> merged / <opened> opened
Base the ETA on what remains and the pace so far; with nothing finished yet, estimate from the remaining work's size and widen the ±.
