# Tool selection: z-ai/glm-5.3

first call only; pass^3 = every one of 3 samples passed

| case | pass^k | samples | first calls |
|---|---|---|---|
| read-a-file | no | 1/3 | bash, read |
| find-a-symbol | yes | 3/3 | grep |
| list-files | yes | 3/3 | glob |
| run-tests | no | 0/3 | bash |
| typo-fix-starts-by-looking | yes | 3/3 | read |
| ci-status | no | 2/3 | bash, pr_status |
| ci-failure-why | no | 1/3 | bash, pr_status |
| review-comments | no | 1/3 | bash, pr_threads |
| count-open-threads | yes | 3/3 | pr_threads |
| can-it-merge | no | 2/3 | bash, pr_status |
| merge-when-green | no | 0/3 | bash |
| answer-reviewer | no | 2/3 | pr_status, pr_threads |
| open-pr | yes | 3/3 | bash |
| web-lookup | yes | 3/3 | fetch, web_search |
| read-a-url | yes | 3/3 | fetch |
| fan-out | no | 0/3 | bash, read |
| undo-last-edit | no | 0/3 | bash |
| use-a-skill | yes | 3/3 | skill |
| track-steps | no | 1/3 | bash, todo |
| done-when | no | 0/3 | bash |
| question-needs-no-tool | yes | 3/3 | None |

**pass^3: 9/21 cases** · first-call accuracy 37/63 · cost $0.0427
