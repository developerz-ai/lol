# `.dz/`

The developerz.ai maintainer bot's configuration for this repo. The platform owns the layout.

| Path | What |
|---|---|
| `maintainer/maintainer.yml` | the policy: what the bot triages, closes, reviews and merges. [Reference](https://developerz.ai/docs/maintainer-yml) |
| `maintainer/reviewer.md` | this repo's layer of the reviewer prompt, read at the base branch tip. `CLAUDE.md` is the source of truth; this file is its review-time distillation (cap 12,000 chars) |
| `schedules/` | the weekly schedules' briefs (`schedules:` in `maintainer.yml`): improve, spec-drift, evals-dry, release-due; each states what it may change, its spend cap and what it reports |
