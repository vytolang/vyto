#!/bin/sh
# vyto/db drags in only the drivers it names
#
# A case of tests/run_tests.sh; runs alone too: sh tests/suite/db.sh
. "$(dirname "$0")/_prelude.sh"

# --- vyto/db does not drag a driver in ---
# THE architectural invariant of the package: native sources compile per package
# DIRECTORY for every module in the import closure, so a vyto/db that imported
# its drivers would build 9.5 MB of SQLite into a program that only wanted to
# render a query string. Asserting on the compiled object list rather than on
# "did it build" is the whole point — the contagious version builds fine.
rm -rf tests/tmp/dbcontagion
mkdir -p tests/tmp/dbcontagion
cp tests/fixtures/db_nodriver.vt tests/tmp/dbcontagion/
if ./vytoc build tests/tmp/dbcontagion/db_nodriver.vt \
        -o tests/tmp/dbcontagion/nodriver >/dev/null 2>&1; then
    # Also reject a socket object and an OpenSSL one. vyto/db/pgsql is pure
    # Vyto but reaches the network through vyto/net/socket and TLS through
    # vyto/crypto/openssl, both of which carry native shims — so the driver is
    # still contagious, just with a different payload than SQLite. The ossl
    # entry is what stops vyto/db itself from ever importing vyto/db/wire/tls,
    # which would put libssl on the link line of a program that renders a query
    # string and nothing else.
    if find tests/tmp/dbcontagion/.vyto-cache \
            \( -iname '*sqlite*' -o -iname '*socket*' -o -iname '*ossl*' \) 2>/dev/null | grep -q .; then
        echo "FAIL db_no_driver_contagion (importing vyto/db compiled a driver's native code)"
        find tests/tmp/dbcontagion/.vyto-cache \
             \( -iname '*sqlite*' -o -iname '*socket*' -o -iname '*ossl*' \) | head
        fail=1
    else
        echo "PASS db_no_driver_contagion"
    fi
else
    echo "FAIL db_no_driver_contagion (fixture does not build)"
    fail=1
fi

# --- and the mirror: naming ONE driver must not compile the other ---
# The drivers are separate package directories so that a program using Postgres
# does not build the SQLite amalgamation, and vice versa. That only holds while
# neither driver imports the other and vyto/db imports none.
#
# VYTO_OBJ_CACHE is set explicitly, as in validator_no_regex below: native
# objects are content-addressed and shared machine-wide (src/main.c:167-175), so
# a check that reads only the local .vyto-cache can be satisfied by a hit in the
# shared one and pass without proving anything.
rm -rf tests/tmp/pgonly
mkdir -p tests/tmp/pgonly
cat > tests/tmp/pgonly/pgonly.vt <<'VTEOF'
import { Db, select } from "vyto/db";
import { pgsql } from "vyto/db/pgsql";
fn main() {
    let db = new Db(pgsql("postgres://nobody@127.0.0.1:1/none"));
    print(db.isOpen());
}
VTEOF
#
# Two places have to be checked, because the compiler splits its output:
# per-module C and objects land in the local .vyto-cache under readable names,
# while native shim objects land in the object cache under content-addressed
# hashes. A name search finds the first and a content search finds the second;
# either alone passes while the other leaks.
if VYTO_OBJ_CACHE=tests/tmp/pgonly/obj ./vytoc build tests/tmp/pgonly/pgonly.vt \
        -o tests/tmp/pgonly/pgonly >/dev/null 2>&1; then
    leaked=""
    if find tests/tmp/pgonly/.vyto-cache -iname '*sqlite*' 2>/dev/null | grep -q .; then
        leaked="module objects"
    fi
    if grep -rl sqlite3_ tests/tmp/pgonly/obj >/dev/null 2>&1; then
        leaked="$leaked native objects"
    fi
    if [ -n "$leaked" ]; then
        echo "FAIL pgsql_no_sqlite (the Postgres driver compiled SQLite: $leaked)"
        find tests/tmp/pgonly/.vyto-cache -iname '*sqlite*' 2>/dev/null | head
        fail=1
    else
        echo "PASS pgsql_no_sqlite"
    fi
else
    echo "FAIL pgsql_no_sqlite (fixture does not build)"
    fail=1
fi

# --- and the same for the MySQL driver ---
rm -rf tests/tmp/myonly
mkdir -p tests/tmp/myonly
cat > tests/tmp/myonly/myonly.vt <<'VTEOF'
import { Db, select } from "vyto/db";
import { mysql } from "vyto/db/mysql";
fn main() {
    let db = new Db(mysql("mysql://nobody@127.0.0.1:1/none"));
    print(db.isOpen());
}
VTEOF
if VYTO_OBJ_CACHE=tests/tmp/myonly/obj ./vytoc build tests/tmp/myonly/myonly.vt \
        -o tests/tmp/myonly/myonly >/dev/null 2>&1; then
    leaked=""
    if find tests/tmp/myonly/.vyto-cache \( -iname '*sqlite*' -o -iname '*pgsql*' \) \
            2>/dev/null | grep -q .; then
        leaked="module objects"
    fi
    if grep -rl sqlite3_ tests/tmp/myonly/obj >/dev/null 2>&1; then
        leaked="$leaked native objects"
    fi
    if [ -n "$leaked" ]; then
        echo "FAIL mysql_no_other_driver (the MySQL driver compiled another one: $leaked)"
        fail=1
    else
        echo "PASS mysql_no_other_driver"
    fi
else
    echo "FAIL mysql_no_other_driver (fixture does not build)"
    fail=1
fi

exit $fail
