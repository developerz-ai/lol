---
name: ops-safe
description: Change production data or infra without losing anything. Use for migrations, backfills, deletes, restores, server or DNS changes.
---
1. Read-only first: count the rows, measure sizes, list consumers.
2. Ladder for destructive steps: stop writers → prove zero writes → back up → verify the backup restores → switch → verify.
3. Never drop a column or table holding rows in the change that stops using it: stop reading first, drop later, because a rollback of the code still needs them.
4. Infra via the infra repo's PR flow when one exists; then verify rollout and health checks live.
5. Report what changed, the backup location, and the rollback command.
