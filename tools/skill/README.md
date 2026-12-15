# The `vyto` agent skill

`vyto/` is a Claude Code skill that teaches an AI agent to write Vyto: syntax,
the stdlib map, idioms to copy, the traps, and compiler errors with their
fixes. CLAUDE.md covers working *on* the compiler; this covers writing *in*
the language, so it is meant to be used from app repos too.

Install it for every project on this machine:

```sh
ln -s "$PWD/tools/skill/vyto" ~/.claude/skills/vyto
```

Every ```` ```vyto ```` block that contains `fn main(` is a complete program,
and `make test-skill` builds all of them. Keep it green: when an API the skill
shows changes, fix the skill in the same commit. Fragments without `main` are
not checked, so keep them few and short.
