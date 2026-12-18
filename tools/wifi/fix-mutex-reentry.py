#!/usr/bin/env python3
"""Make the single-dispatcher mutex re-entrant instead of halting on re-lock.

Measured 2026-12-18: one daily boot halted the ath11k bundle just after
`wifi connect_done result=0` at `shim/src/lx_rt.c:118` (`lx_mutex_lock` on a
mutex already held, `module halted`), leaving en0 at 169.254.x; the next boot
joined cleanly. The shim runs every Linux callback on one executor (`lx_pump`)
and `lx_mutex_lock` did `BUG_ON(!mutex_trylock)`, so any nested wait or
same-callback re-lock that reaches a held mutex kills the module. There is no
second thread to block and let the holder finish, so count the recursion in
`struct mutex` (`depth`): `lx_mutex_lock` increments when the mutex is already
held, `lx_mutex_unlock` decrements and releases only at depth zero. The first
eight re-entries log `lx: mutex re-entered` to the ring; the driver work being
re-entered is the evidence to inspect if it hides a real ordering fault.

Idempotent; run from tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")


def patch(rel, old, new, tag, marker=None):
    p = root / rel
    text = p.read_text()
    if marker is not None and marker in text:
        print(tag, "already present")
        return
    assert text.count(old) == 1, (tag, text.count(old))
    p.write_text(text.replace(old, new, 1))
    print(tag, "applied")


patch("shim/include/lx.h",
      "struct mutex { int held; };",
      "struct mutex { int held; int depth; };  /* depth: re-entry on the single lx_pump executor */",
      "mutex struct",
      marker="int depth;")
patch("shim/include/lx.h",
      "#define mutex_init(m) ((m)->held = 0)",
      "#define mutex_init(m) ((m)->held = 0, (m)->depth = 0)",
      "mutex_init",
      marker="(m)->depth = 0)")

patch("shim/src/lx_rt.c",
      "bool lx_mutex_trylock(struct mutex *mutex) {\n"
      "  int expected = 0;\n"
      "  if (!__atomic_compare_exchange_n(&mutex->held, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return false;\n"
      "  __atomic_fetch_add(&mutexes_held, 1u, __ATOMIC_RELEASE); return true;\n"
      "}\n"
      "void lx_mutex_lock(struct mutex *mutex) {\n"
      "  /* Linux callbacks have one executor. Locked control work is deferred at\n"
      "   * dispatch; recursive acquisition signals an invalid callback/IO role. */\n"
      "  BUG_ON(!lx_mutex_trylock(mutex));\n"
      "}\n"
      "void lx_mutex_unlock(struct mutex *mutex) {\n"
      "  BUG_ON(!__atomic_load_n(&mutex->held, __ATOMIC_RELAXED));\n"
      "  __atomic_store_n(&mutex->held, 0, __ATOMIC_RELEASE);\n"
      "  BUG_ON(!__atomic_fetch_sub(&mutexes_held, 1u, __ATOMIC_ACQ_REL));\n"
      "}",
      "bool lx_mutex_trylock(struct mutex *mutex) {\n"
      "  int expected = 0;\n"
      "  if (!__atomic_compare_exchange_n(&mutex->held, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return false;\n"
      "  mutex->depth = 1;\n"
      "  __atomic_fetch_add(&mutexes_held, 1u, __ATOMIC_RELEASE); return true;\n"
      "}\n"
      "void lx_mutex_lock(struct mutex *mutex) {\n"
      "  if (lx_mutex_trylock(mutex)) return;\n"
      "  /* One executor (lx_pump): a held mutex belongs to an ancestor on this\n"
      "   * stack, so blocking cannot let it finish. Count the re-entry and keep\n"
      "   * the outer unlock releasing it; log the first few paths. */\n"
      "  static unsigned retold;\n"
      "  mutex->depth++;\n"
      "  if (retold++ < 8) lx_log(4, \"lx: mutex re-entered %p depth %d\", (void *)mutex, mutex->depth);\n"
      "}\n"
      "void lx_mutex_unlock(struct mutex *mutex) {\n"
      "  BUG_ON(!__atomic_load_n(&mutex->held, __ATOMIC_RELAXED) || mutex->depth <= 0);\n"
      "  if (--mutex->depth > 0) return;\n"
      "  __atomic_store_n(&mutex->held, 0, __ATOMIC_RELEASE);\n"
      "  BUG_ON(!__atomic_fetch_sub(&mutexes_held, 1u, __ATOMIC_ACQ_REL));\n"
      "}",
      "mutex re-entry",
      marker="lx: mutex re-entered")

print("mutex re-entry fixup done")
