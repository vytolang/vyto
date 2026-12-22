CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -g
SRC     := src/main.c src/util.c src/lex.c src/parse.c src/check.c src/emit.c src/peaudit.c
HDR     := src/util.h src/lex.h src/ast.h src/parse.h src/check.h src/emit.h src/peaudit.h

all: vytoc vytobind vytopack vytotest

vytoc: $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

# The test runner: runs a plan of independent cases in one pool (tests/run_tests.sh,
# and any Vyto project's suite; read its header).
vytotest: src/vytotest.c
	$(CC) $(CFLAGS) -o $@ src/vytotest.c

vytobind: src/vytobind.c src/util.c src/util.h
	$(CC) $(CFLAGS) -o $@ src/vytobind.c src/util.c

# The one payload binary written in Vyto rather than C, so this stage needs
# vytoc to exist first. It still adds no build dependency: fetching is `git`
# through a subprocess, not libcurl, so `ldd vytopack` is libc and libm and the
# prerequisites stay a C99 compiler, make and git.
#
# --modpath src makes src/ a package root, which is what lets vytopack.vt
# import its siblings as "vytopack/safety" rather than by bare stem — the tool
# is the first customer of the resolver it feeds.
vytopack: vytoc $(wildcard src/vytopack/*.vt)
	./vytoc build src/vytopack/vytopack.vt -o $@ --modpath src --release

.PHONY: all test test-clang test-charts test-mobile test-win test-wine test-desktop test-print test-pack test-dev test-skill clean clean-cache

test: vytoc vytobind vytotest
	./tests/run_tests.sh

# The host cases again, every one built by clang: a result that holds under gcc
# and not clang is a bug in the emitted C (see tests/run_tests.sh, --cc).
test-clang: vytoc vytobind vytotest
	./tests/run_tests.sh --cc clang

# Just the chart / mobile widget cases, which `make test` also runs: a quick
# loop while working on lib/vyto/ui/chart.vt or lib/vyto/mobile/android/ui.vt.
test-charts: vytoc
	./tests/run_tests_charts.sh

test-mobile: vytoc
	./tests/run_tests_mobile.sh

# Split out of `make test` only to keep that target's runtime down: this one
# shells out to git repeatedly. Needs git — already a prerequisite — but no
# network, since it clones a throwaway repo it creates in tests/tmp.
test-pack: vytoc
	./tests/run_tests_pack.sh

# Unit tests written against lib/vyto/dev/test: assertions on values rather
# than a stdout diff, so a refusal, a non-deterministic result or a property
# over generated input can actually be tested. Split out of `make test` for the
# same reason test-pack is. Run it after touching lib/vyto/dev/test or anything
# under tests/unit.
test-dev: vytoc
	./tests/run_tests_dev.sh

# Cross-build the Windows-portable slice for windows-x64 and stage it, with its
# goldens and a self-checking run.ps1, into tests/tmp/win-x64/. Runs nothing —
# copy the staging dir to a Windows machine to actually execute it.
# Needs: sudo apt-get install -y gcc-mingw-w64-x86-64
test-win: vytoc
	./tests/run_tests_win.sh

# Stage the Windows slice (test-win), then RUN it under Wine with the same
# manifest and goldens as run.ps1. A fast first check, not Windows 7: the Win7
# box stays the check of record. Needs: sudo apt-get install wine64
test-wine: test-win
	./tests/run_tests_wine.sh

# vyto/desktop against the real zenity/kdialog on Xvfb (xdotool answers each
# dialog). Needs Xvfb, xdotool and a dialog program; SKIPs without them.
test-desktop: vytoc
	./tests/run_tests_desktop.sh

# vyto/desktop/print against the real CUPS: a temporary raw queue (needs
# lpadmin, socat), and the winspool arm under Wine. SKIPs what is missing.
test-print: vytoc
	sh tests/run_tests_print.sh

# Build every complete program in the AI-agent skill (tools/skill/vyto/*.md),
# so the skill cannot drift from the language. Built, not run.
test-skill: vytoc
	sh tools/skill/check.sh

# Every .vyto-cache in the tree, including apps/* which `clean` does not cover
# and the shared object cache at the repo root (also a .vyto-cache, so the same
# find catches it). Run this before regenerating any golden — a stale cache
# validates the previous build, not the current one.
clean-cache:
	find . -name .vyto-cache -prune -exec rm -rf {} +
	rm -rf tests/tmp

clean: clean-cache
	rm -f vytoc vytobind vytopack vytotest
	rm -rf examples/greeter/native examples/greeter/greeter.vt
