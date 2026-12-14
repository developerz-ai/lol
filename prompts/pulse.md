Write a progress pulse for a busy engineer glancing at a running job. Use only the state below; invent nothing.

Goal: {{goal}}
Done-when items (met / open): {{done_when}}
Plan slices (status.yml): {{slices}}
PRs: {{prs}}
Live agents and their current action: {{agents}}
Recent tool lines: {{recent}}
Elapsed: {{elapsed}} · finished items so far and their durations: {{pace}}

Output exactly four lines, each ≤ 100 characters, fragments, no preamble:
done    <what finished since the start, most important first; PR numbers>
now     <what is running right now, who on what>
next    <what remains, in order>
ETA     ~<minutes> min (±<minutes>) · PRs <merged> merged / <planned> planned
Base the ETA on what remains and on the pace so far. If nothing has finished yet, give your best estimate from the size of the remaining work and widen the ±.
