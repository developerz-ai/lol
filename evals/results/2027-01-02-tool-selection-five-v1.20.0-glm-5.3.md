# Tool selection: z-ai/glm-5.3

first call only; pass^10 = every one of 10 samples passed

| case | pass^k | samples | first calls |
|---|---|---|---|
| read-a-file | yes | 10/10 | read |
| ci-failure-why | yes | 10/10 | pr |
| merge-when-green | yes | 10/10 | pr |
| answer-reviewer | no | 5/10 | pr |
| track-steps | no | 8/10 | bash, todo |

**pass^10: 3/5 cases** · first-call accuracy 43/50 · cost $0.0378
