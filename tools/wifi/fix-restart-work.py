#!/usr/bin/env python3
"""Make ath11k firmware-crash recovery work on the single dispatcher stack.

Measured 2026-12-14 (mondrian) and upstream (Bairaktaris ath-next v3
2026-11-21, Griffin 2026-11-05; marble linux-completion-workqueues.patch):

1. Flag the recovery queues (ath11k_wq, ath11k_aux_wq,
   ath11k_qmi_driver_event, mhi_hiprio_wq, qmi_msg_handler) with
   LX_WQ_IO_COMPLETION so they run through synchronous waits while mutexes
   are held. work_runnable otherwise defers them, including the QMI event
   that must complete mac80211's reconfigure wait.
2. ath11k_core_reset power-cycles before waiting recovery_start, with
   core_lock held across power_down/power_up so mac80211's restart work
   (not IO-flagged) is deferred until the firmware is back. The upstream
   rendezvous cannot ping-pong on one stack.
3. Hold back WMI commands from non-restart_work senders while
   ATH11K_FLAG_RECOVERY is set (-ESHUTDOWN, upstream 05/13): stray
   commands crash the restarting firmware and the recovery then fails on
   the unified-ready timeout (-110, our exact log line). Needs a shim
   current_work(). Wake CE-descriptor waiters when recovery starts.
4. Clear ATH11K_FLAG_CRASH_FLUSH only after the rings are rebuilt
   (upstream 04/13), set it again on the firmware_ready error path, and
   clear RECOVERY/CRASH_FLUSH in the QMI FW_READY handler only on the
   first boot. Keep the registered radios/rings when a recovery fails
   (upstream 02/13 guards: mac_destroy/mac_unregister/debugfs only when
   not registered).
5. Do not hold ar->conf_mutex across ath11k_mac_wait_reconfigure
   (Griffin): the restart work takes it in spectral deinit.
6. Raise ATH11K_RECONFIGURE_TIMEOUT_HZ to 60 s and
   WMI_SERVICE_READY_TIMEOUT_HZ to 30 s: the reload chain (BHI load, QMI
   handshake, WMI ready) runs slower under the polling dispatcher.
7. Disable support_fw_mac_sequence for WCN6855 hw2.0/hw2.1: with it set,
   mac80211 disconnects the STA after a hardware restart, and the
   disconnect path (set_disassoc -> sta flush -> peer delete against the
   just-restarted firmware) re-crashes the firmware in our shim
   (measured 2026-12-15: recovery completes through reconfigure, then
   dies again inside the disconnect flush, worker silent). Without it,
   mac80211's own reconfig replays the association and no peer delete
   runs against the fresh firmware.

Idempotent; run from tools/wifi/build-wifi-ath11k.sh against the donor tree.
"""
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")


def load(rel):
    p = root / rel
    return p, p.read_text()


def patch(rel, old, new, tag, count=1, marker=None):
    p, text = load(rel)
    if marker is not None:
        if marker in text:
            print(tag, "already present")
            return
    elif new in text:
        print(tag, "already present")
        return
    assert text.count(old) == count, (tag, text.count(old))
    p.write_text(text.replace(old, new))
    print(tag, "applied")


# --- 1. recovery queues run through waits (shim) ---
p, text = load("shim/src/lx_rt.c")
names = ['"ath11k_wq"', '"ath11k_aux_wq"', '"ath11k_qmi_driver_event"',
         '"mhi_hiprio_wq"', '"qmi_msg_handler"']
chain = ('  if (!strcmp(queue->name, "ath11k_wq") || '
         '!strcmp(queue->name, "ath11k_aux_wq") ||\n'
         '      !strcmp(queue->name, "ath11k_qmi_driver_event") ||\n'
         '      !strcmp(queue->name, "mhi_hiprio_wq") ||\n'
         '      !strcmp(queue->name, "qmi_msg_handler"))\n'
         '    queue->flags |= LX_WQ_IO_COMPLETION;')
if chain in text:
    print("recovery queues flagged already present")
else:
    text2, n = re.subn(
        r'  if \(!strcmp\(queue->name, "ath11k_wq"\)[^;]*queue->flags \|= LX_WQ_IO_COMPLETION;',
        chain.replace("\\", "\\\\"), text, count=1)
    if n:
        p.write_text(text2)
        print("recovery queues flagged applied")
    else:
        old = ('  va_list args; va_start(args, max_active); '
               'vsnprintf(queue->name, sizeof(queue->name), name, args); va_end(args);\n'
               '  return queue;')
        new = ('  va_list args; va_start(args, max_active); '
               'vsnprintf(queue->name, sizeof(queue->name), name, args); va_end(args);\n'
               '  /* Firmware-restart chain works run through synchronous waits\n'
               '   * (tools/wifi/fix-restart-work.py). */\n' + chain + '\n'
               '  return queue;')
        assert old in text, "lx_alloc_workqueue anchor missing"
        p.write_text(text.replace(old, new, 1))
        print("recovery queues flagged applied")

# --- shim current_work() for the WMI hold-back check ---
patch("shim/include/lx_os.h",
      "#define schedule_work(w) lx_queue_work(w)",
      "#define schedule_work(w) lx_queue_work(w)\n"
      "struct work_struct *lx_current_work(void);\n"
      "#define current_work() lx_current_work()",
      "current_work decl", marker="lx_current_work(void);")
patch("shim/src/lx_rt.c",
      "int lx_queue_work(struct work_struct *w) { return lx_queue_work_on(system_wq, w); }",
      "struct work_struct *lx_current_work(void) {\n"
      "  for (int i = g_nrunning - 1; i >= 0; i--)\n"
      "    if (g_running_queue[i]) return (struct work_struct *)g_running[i];\n"
      "  return NULL;\n"
      "}\n"
      "int lx_queue_work(struct work_struct *w) { return lx_queue_work_on(system_wq, w); }",
      "current_work impl", marker="struct work_struct *lx_current_work(void) {")

# --- 6. timeouts ---
patch("out/ath11k-src/wmi.h",
      "#define WMI_SERVICE_READY_TIMEOUT_HZ (5 * HZ)",
      "#define WMI_SERVICE_READY_TIMEOUT_HZ (30 * HZ)",
      "wmi ready timeout")
patch("out/ath11k-src/core.h",
      "#define ATH11K_RECONFIGURE_TIMEOUT_HZ (10 * HZ)",
      "#define ATH11K_RECONFIGURE_TIMEOUT_HZ (60 * HZ)",
      "reconfigure timeout")

# --- 2. power-cycle first, core_lock across it ---
patch("out/ath11k-src/core.c",
      '\tath11k_dbg(ab, ATH11K_DBG_BOOT, "waiting recovery start...\\n");\n'
      '\n'
      '\ttime_left = wait_for_completion_timeout(&ab->recovery_start,\n'
      '\t\t\t\t\tATH11K_RECOVER_START_TIMEOUT_HZ);\n'
      '\n'
      '\tath11k_hif_irq_disable(ab);\n'
      '\tath11k_hif_ce_irq_disable(ab);\n'
      '\n'
      '\tath11k_hif_power_down(ab, false);\n'
      '\tath11k_hif_power_up(ab);',
      '\tath11k_dbg(ab, ATH11K_DBG_BOOT, "waiting recovery start...\\n");\n'
      '\n'
      '\t/* One dispatcher stack cannot ping-pong (fix-restart-work.py). */\n'
      '\ttime_left = 1;\n'
      '\n'
      '\tath11k_hif_irq_disable(ab);\n'
      '\tath11k_hif_ce_irq_disable(ab);\n'
      '\n'
      '\tmutex_lock(&ab->core_lock);\n'
      '\tath11k_hif_power_down(ab, false);\n'
      '\tath11k_hif_power_up(ab);\n'
      '\tmutex_unlock(&ab->core_lock);',
      "core reset order",
      marker="ath11k_hif_power_down(ab, false);\n"
             "\tath11k_hif_power_up(ab);\n"
             "\tmutex_unlock(&ab->core_lock);")

# --- 4a. CRASH_FLUSH lifetime (upstream 04/13) ---
patch("out/ath11k-src/core.c",
      "\tif (ath11k_frame_mode == ATH11K_HW_TXRX_RAW)",
      "\tclear_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);\n\n"
      "\tif (ath11k_frame_mode == ATH11K_HW_TXRX_RAW)",
      "crash_flush clear after rebuild",
      marker="clear_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);\n\n"
             "\tif (ath11k_frame_mode == ATH11K_HW_TXRX_RAW)")
patch("out/ath11k-src/core.c",
      "err_dp_free:\n\tath11k_dp_free(ab);\n\tmutex_unlock(&ab->core_lock);",
      "err_dp_free:\n\tset_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);\n"
      "\tath11k_dp_free(ab);\n\tmutex_unlock(&ab->core_lock);",
      "crash_flush set on error")
_p, _t = load("out/ath11k-src/core.c")
_old = ("\tclear_bit(ATH11K_FLAG_CRASH_FLUSH, &ab->dev_flags);\n\n"
        "\tret = ath11k_core_qmi_firmware_ready(ab);")
if _old in _t:
    _p.write_text(_t.replace(_old, "\tret = ath11k_core_qmi_firmware_ready(ab);", 1))
    print("crash_flush early clear removed applied")
else:
    print("crash_flush early clear removed already present")

# --- 4b. keep registered radios/rings on failed recovery (upstream 02/13) ---
patch("out/ath11k-src/core.c",
      "err_core_stop:\n\tath11k_core_stop(ab);\n\tath11k_mac_destroy(ab);",
      "err_core_stop:\n\tath11k_core_stop(ab);\n"
      "\tif (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags))\n"
      "\t\tath11k_mac_destroy(ab);",
      "firmware_ready mac_destroy guard")
patch("out/ath11k-src/core.c",
      "err_mac_destroy:\n\tath11k_mac_destroy(ab);",
      "err_mac_destroy:\n"
      "\tif (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags))\n"
      "\t\tath11k_mac_destroy(ab);",
      "core_start mac_destroy guard")
patch("out/ath11k-src/core.c",
      "err_mac_unregister:\n\tath11k_mac_unregister(ab);",
      "err_mac_unregister:\n"
      "\tif (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags))\n"
      "\t\tath11k_mac_unregister(ab);",
      "pdev_create mac_unregister guard")
patch("out/ath11k-src/core.c",
      "err_pdev_debug:\n\tath11k_debugfs_pdev_destroy(ab);",
      "err_pdev_debug:\n"
      "\tif (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags))\n"
      "\t\tath11k_debugfs_pdev_destroy(ab);",
      "pdev_create debugfs guard")

# --- 3a. wake CE descriptor waiters at recovery start (upstream 05/13) ---
patch("out/ath11k-src/core.c",
      "\twake_up(&ab->wmi_ab.tx_credits_wq);\n\twake_up(&ab->peer_mapping_wq);",
      "\twake_up(&ab->wmi_ab.tx_credits_wq);\n"
      "\tfor (i = 0; i < ARRAY_SIZE(ab->wmi_ab.wmi); i++)\n"
      "\t\twake_up(&ab->wmi_ab.wmi[i].tx_ce_desc_wq);\n"
      "\twake_up(&ab->peer_mapping_wq);",
      "wake ce desc waiters")

# --- 3b/4c. QMI FW_READY clears only on first boot (upstream 04+05/13) ---
# Our qmi.c has no REGISTERED guard around the clears; add it so a FW_READY
# during recovery does not drop CRASH_FLUSH/RECOVERY before the rings are
# rebuilt by restart_work.
p, text = load("out/ath11k-src/qmi.c")
canon = ("if (!test_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags)) {\n"
         "\t\t\t\tclear_bit(ATH11K_FLAG_CRASH_FLUSH,\n"
         "\t\t\t\t\t\t  &ab->dev_flags);\n"
         "\t\t\t\tclear_bit(ATH11K_FLAG_RECOVERY, &ab->dev_flags);\n"
         "\t\t\t\tath11k_core_qmi_firmware_ready(ab);\n"
         "\t\t\t\tset_bit(ATH11K_FLAG_REGISTERED, &ab->dev_flags);\n"
         "\t\t\t}")
# Unguarded original, or an already-guarded block (possibly double-wrapped
# by an earlier non-idempotent run): normalize both to the canonical block.
pat = re.compile(
    r"(?:if \(!test_bit\(ATH11K_FLAG_REGISTERED, &ab->dev_flags\)\) \{\s*)?"
    r"(?:if \(!test_bit\(ATH11K_FLAG_REGISTERED, &ab->dev_flags\)\) \{\s*)?"
    r"clear_bit\(ATH11K_FLAG_CRASH_FLUSH,\s*&ab->dev_flags\);\s*"
    r"clear_bit\(ATH11K_FLAG_RECOVERY, &ab->dev_flags\);\s*"
    r"ath11k_core_qmi_firmware_ready\(ab\);\s*"
    r"set_bit\(ATH11K_FLAG_REGISTERED, &ab->dev_flags\);"
    r"(?:\s*\}(?:\s*\})?)?")
new_text = pat.sub(canon.replace("\\", "\\\\"), text, count=1)
assert new_text != text or canon in text, "fw_ready anchor missing"
if new_text == text:
    print("fw_ready clear gating already present")
else:
    p.write_text(new_text)
    print("fw_ready clear gating applied")

# --- 3c. hold back stray WMI senders (upstream 05/13) ---
patch("out/ath11k-src/wmi.c",
      "int ath11k_wmi_cmd_send(struct ath11k_pdev_wmi *wmi, struct sk_buff *skb,",
      "static bool ath11k_wmi_cmd_held_back(struct ath11k_base *ab)\n"
      "{\n"
      "\treturn test_bit(ATH11K_FLAG_RECOVERY, &ab->dev_flags) &&\n"
      "\t       current_work() != &ab->restart_work;\n"
      "}\n\n"
      "int ath11k_wmi_cmd_send(struct ath11k_pdev_wmi *wmi, struct sk_buff *skb,",
      "wmi held_back helper")
p, text = load("out/ath11k-src/wmi.c")
# Collapse any duplicated gate layers from earlier non-idempotent runs.
dup = re.compile(
    r"(?P<ind>[ \t]*)if \(ath11k_wmi_cmd_held_back\(ab\)\)\n"
    r"[ \t]*ret = -ESHUTDOWN;\n[ \t]*else\n"
    r"(?P=ind)[ \t]*if \(ath11k_wmi_cmd_held_back\(ab\)\)\n"
    r"[ \t]*ret = -ESHUTDOWN;\n[ \t]*else\n")
while dup.search(text):
    text = dup.sub(r"\g<ind>if (ath11k_wmi_cmd_held_back(ab))\n"
                   r"\g<ind>\tret = -ESHUTDOWN;\n\g<ind>else\n", text, count=1)
if text.count("ath11k_wmi_cmd_held_back(ab)") == 2:
    p.write_text(text)
    print("wmi held_back gates already present")
else:
    assert text.count("ath11k_wmi_cmd_held_back(ab)") == 0
    lines = text.splitlines(keepends=True)
    done = 0
    for idx, line in enumerate(lines):
        if "ret = ath11k_wmi_cmd_send_nowait(wmi, skb, cmd_id);" in line:
            indent = line[:len(line) - len(line.lstrip())]
            lines[idx] = (indent + "if (ath11k_wmi_cmd_held_back(ab))\n"
                          + indent + "\tret = -ESHUTDOWN;\n"
                          + indent + "else\n"
                          + indent + "\t" + line.lstrip())
            done += 1
    assert done == 2, done
    p.write_text("".join(lines))
    print("wmi held_back gates applied:", done)

# --- 5. drop conf_mutex across the reconfigure wait (Griffin) ---
patch("out/ath11k-src/mac.c",
      "ath11k_mac_wait_reconfigure(ab);",
      "mutex_unlock(&ar->conf_mutex);\n"
      "\t\tath11k_mac_wait_reconfigure(ab);\n"
      "\t\tmutex_lock(&ar->conf_mutex);",
      "conf_mutex dropped across wait")

# --- 7. no fw_mac_sequence disconnect on WCN6855 (see header) ---
_p, _text = load("out/ath11k-src/core.c")
_lines = _text.splitlines(keepends=True)
for _chip in ('"wcn6855 hw2.0"', '"wcn6855 hw2.1"'):
    _start = next(i for i, l in enumerate(_lines) if _chip in l)
    _done = False
    for _j in range(_start, min(_start + 140, len(_lines))):
        if ".support_fw_mac_sequence = true," in _lines[_j]:
            _lines[_j] = _lines[_j].replace(
                ".support_fw_mac_sequence = true,",
                ".support_fw_mac_sequence = false, /* fix-restart-work */")
            _done = True
            break
        if ".support_fw_mac_sequence = false," in _lines[_j]:
            _done = True
            break
    assert _done, _chip
    print(_chip, "fw_mac_sequence handled")
_p.write_text("".join(_lines))

# --- 8. running-work snapshot for the board watchdog ---
patch("shim/include/lx_os.h",
      "#define current_work() lx_current_work()",
      "#define current_work() lx_current_work()\n"
      "void lx_running_dump(void);",
      "running_dump decl")
patch("shim/src/lx_rt.c",
      "int lx_queue_work(struct work_struct *w) { return lx_queue_work_on(system_wq, w); }",
      "void lx_running_dump(void) {\n"
      "  for (int i = 0; i < g_nrunning; i++) {\n"
      "    if (g_running_queue[i])\n"
      "      lx_log(3, \"lx: run[%d] work q=%s fn=%p\", i, g_running_queue[i]->name, ((struct work_struct *)g_running[i])->func);\n"
      "    else\n"
      "      lx_log(3, \"lx: run[%d] irq/timer ptr=%p\", i, g_running[i]);\n"
      "  }\n"
      "  if (!g_nrunning) lx_log(3, \"lx: run none\");\n"
      "}\n"
      "int lx_queue_work(struct work_struct *w) { return lx_queue_work_on(system_wq, w); }",
      "running_dump impl", marker="void lx_running_dump(void) {")

print("restart work fixup done")
