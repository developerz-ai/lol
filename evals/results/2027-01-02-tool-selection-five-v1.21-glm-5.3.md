# Tool selection: z-ai/glm-5.3

first call only; pass^10 = every one of 10 samples passed

| case | pass^k | samples | first calls |
|---|---|---|---|
| read-a-file | yes | 10/10 | read |
| ci-failure-why | yes | 10/10 | pr |
| merge-when-green | no | 9/10 | bash, pr |
| answer-reviewer | no | 7/10 | pr |
| track-steps | no | 9/10 | bash, todo |

**pass^10: 2/5 cases** · first-call accuracy 45/50 · cost $0.0383
