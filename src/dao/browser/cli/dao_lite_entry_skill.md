---
name: dao-lite
description: Use when the user explicitly requests dao-lite, or when no Dao skill is specified and the task involves searches, research, or background browser automation, including signed-in sites and JavaScript-heavy pages. If the user specifies dao-browser or dao-home, use that skill.
---

# Dao Lite

When the user explicitly requests `dao-browser`, `dao-lite`, or `dao-home`, use that skill.
When none is specified, choose `dao-home` for Home project creation or editing,
then choose `dao-browser` for the user's existing
Dao tabs or windows and `dao-lite` for searches, research, and background web
tasks.

Prefer one Dao Lite task (Agent Space) per user goal, including complex work.
Open multiple tabs in that space for related websites and subtasks, and reuse
the same active `space_id` across CLI calls and phases. Create separate spaces
for independent goals, required sign-in isolation, or an explicit user request;
task complexity alone is not a reason to split the work into more spaces.

Before using Dao Lite in a task, run:

    dao-browser skill --lite

Follow the guide printed by the installed Dao. Read it again after Dao updates.
Keep the user's explicit skill choice when following the guide, even if an
older guide suggests another mode.

When piping a script to `dao-browser run` in PowerShell, set
`$OutputEncoding = [System.Text.UTF8Encoding]::new($false)` in the same shell
invocation as each pipeline. Windows PowerShell 5.1 otherwise replaces
non-ASCII text in task names, summaries, and script arguments with `?`.
You can also pass a UTF-8 script file to `dao-browser run FILE`.
