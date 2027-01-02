# Tool selection: z-ai/glm-5.3

first call only; pass^3 = every one of 3 samples passed

| case | pass^k | samples | first calls |
|---|---|---|---|
| read-a-file | yes | 3/3 | read |
| find-a-symbol | yes | 3/3 | grep |
| list-files | yes | 3/3 | glob |
| run-tests | yes | 3/3 | bash |
| typo-fix-starts-by-looking | yes | 3/3 | grep |
| ci-status | yes | 3/3 | pr |
| ci-failure-why | yes | 3/3 | pr |
| review-comments | yes | 3/3 | pr |
| count-open-threads | yes | 3/3 | pr |
| can-it-merge | yes | 3/3 | pr |
| merge-when-green | yes | 3/3 | pr |
| answer-reviewer | no | 2/3 | pr |
| open-pr | yes | 3/3 | bash |
| web-lookup | yes | 3/3 | web |
| read-a-url | yes | 3/3 | web |
| fan-out | yes | 3/3 | task |
| agent-mail | yes | 3/3 | send |
| models-for-workers | yes | 3/3 | set_models |
| models-just-one | yes | 3/3 | set_models |
| models-from-now-on | yes | 3/3 | set_models |
| use-a-skill | yes | 3/3 | skill |
| track-steps | no | 2/3 | read, todo |
| done-when | yes | 3/3 | bash |
| mcp-what-is-connected | yes | 3/3 | mcp |

**pass^3: 22/24 cases** · first-call accuracy 70/72 · cost $0.0529
