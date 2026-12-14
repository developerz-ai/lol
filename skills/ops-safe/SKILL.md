---
name: ops-safe
description: Change production data or infra without losing anything. Use for migrations, backfills, deletes, restores, server/DNS/infra changes.
---
1. Read-only first: count the rows, measure sizes, list consumers.
2. Ladder for destructive steps: stop writers → prove zero writes → back up → verify the backup restores → switch → verify.
3. Never drop a column/table holding rows in the same change that stops using it; stop reading first, drop later.
4. Don't rotate keys/passwords unless asked or compromised.
5. Infra via the infra repo's PR flow when one exists; then verify rollout and health checks live.
6. Report what changed, the backup location, and the rollback command.
