# Tool selection: z-ai/glm-5.3

first call only; pass^3 = every one of 3 samples passed

| case | pass^k | samples | first calls |
|---|---|---|---|
| mcp-look-before-calling | yes | 3/3 | mcp |
| question-needs-no-tool | yes | 3/3 | None |
| rename-across-files | no | 0/3 | bash, grep |
| page-a-big-diff | no | 0/3 | bash |
| find-a-definition | no | 0/3 | grep |
| uses-before-a-rename | no | 1/3 | grep |

**pass^3: 2/6 cases** · first-call accuracy 7/18 · cost $0.0119
