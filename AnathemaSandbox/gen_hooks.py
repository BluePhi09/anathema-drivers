#!/usr/bin/env python3
"""Writes hooks.h: the MAC hook slots AnathemaSandbox fills with logging stubs, from public xnu's mac_policy.h.

usage: gen_hooks.py XNU/security/mac_policy.h > hooks.h

The slot of a hook is its index in struct mac_policy_ops. Public xnu-12377 has the same layout as 27.3's kernel where
our kexts were checked (slot 117 mpo_policy_syscall, 122 mpo_proc_notify_exec_complete). Each hook also gets an
argument descriptor for the log line, one letter per register argument: v vnode (logged as its path), p proc (pid),
i integer, s kernel string, . not logged.
"""
import re
import sys

# The hooks the real 27.3 Sandbox fills (sec-cleanroom spec/05 Q4), by their public xnu-12377 names. Every stub returns
# 0, which is what the kernel computes when no policy has the hook (checks: allow; label and notify hooks: nothing;
# cred_check_label_update_execve: no transition), so the stubs change no answer.
# Not filled, on purpose:
#  - priv_grant: 0 there GRANTS a privilege (would loosen); our stub cannot know which privilege the real one grants.
#  - policy_initbsd, policy_syscall, proc_notify_exit and cred_label_associate_fork (ours: a fork child inherits the
#    sandbox, which the real one gets from the shared credential label): the real handlers in sandbox.c.
#  - vnode_check_lookup: the real Sandbox leaves it empty (spec/05 Q7); with any policy holding it, 27.3's kernel runs
#    mac_vnode_check_lookup from cache_lookup_path on a NULL directory label and panics (seen in QEMU, CR2 0xe8).
#  - seven spec/05 names with no slot in public xnu-12377's mac_policy_ops (newer or private hooks):
#    proc_check_coalition_info, proc_check_migroutine_invoke, proc_check_syscall_mach, vnode_notify_begin_rename_swap,
#    vnode_notify_end_rename_swap, vnode_notify_dead_access, iokit_check_send_isp_command.
HOOKS = """
cred_check_label_update cred_check_label_update_execve cred_label_associate cred_label_destroy cred_label_update
cred_label_update_execve proc_check_debug proc_check_expose_task_with_flavor proc_check_fork proc_check_get_cs_info
proc_check_get_task_special_port proc_check_get_task_with_flavor proc_check_iopolicysys proc_check_ledger
proc_check_map_anon proc_check_memorystatus_control proc_check_proc_info proc_check_sched proc_check_setaudit
proc_check_setauid proc_check_set_cs_info proc_check_set_host_exception_port proc_check_set_host_special_port
proc_check_set_task_exception_port proc_check_set_task_special_port proc_check_signal proc_check_suspend_resume
proc_check_syscall_mac proc_check_syscall_unix proc_notify_exec_complete vnode_check_access
vnode_check_chroot vnode_check_clone vnode_check_copyfile vnode_check_create vnode_check_deleteextattr
vnode_check_exchangedata vnode_check_exec vnode_check_fsgetpath vnode_check_getattrlist vnode_check_getextattr
vnode_check_ioctl vnode_check_link vnode_check_listextattr vnode_check_lookup_preflight vnode_check_open
vnode_check_rename vnode_check_revoke vnode_check_searchfs vnode_check_setacl vnode_check_setattrlist
vnode_check_setextattr vnode_check_setflags vnode_check_setmode vnode_check_setowner vnode_check_setutimes
vnode_check_stat vnode_check_swap vnode_check_trigger_resolve vnode_check_truncate vnode_check_uipc_bind
vnode_check_uipc_connect vnode_check_unlink vnode_label_copy vnode_label_recycle vnode_notify_create
vnode_notify_deleteextattr vnode_notify_link vnode_notify_rename vnode_notify_setextattr vnode_notify_setflags
vnode_notify_swap vnode_notify_unlink file_check_fcntl file_check_lock file_check_mmap file_check_set
mount_check_fsctl mount_check_mount mount_check_mount_late mount_check_quotactl mount_check_remount
mount_check_snapshot_create mount_check_snapshot_delete mount_check_snapshot_mount mount_check_snapshot_revert
mount_check_stat mount_check_umount mount_label_associate mount_label_destroy mount_label_init mount_notify_mount
iokit_check_filter_properties iokit_check_get_property iokit_check_hid_control iokit_check_open
iokit_check_open_service iokit_check_set_properties posixsem_check_create posixsem_check_open posixsem_check_post
posixsem_check_unlink posixsem_check_wait posixshm_check_create posixshm_check_open posixshm_check_unlink
sysvmsq_check_enqueue sysvmsq_check_msgrcv sysvmsq_check_msgrmid sysvmsq_check_msqctl sysvmsq_check_msqget
sysvmsq_check_msqrcv sysvmsq_check_msqsnd sysvsem_check_semctl sysvsem_check_semget sysvsem_check_semop
sysvshm_check_shmat sysvshm_check_shmctl sysvshm_check_shmdt sysvshm_check_shmget socket_check_bind
socket_check_connect socket_check_create socket_check_getsockopt socket_check_ioctl socket_check_listen
socket_check_receive socket_check_send socket_check_setsockopt skywalk_flow_check_connect skywalk_flow_check_listen
necp_check_client_action necp_check_open system_check_acct system_check_audit system_check_auditctl
system_check_auditon system_check_host_priv system_check_info system_check_kas_info system_check_nfsd
system_check_reboot system_check_settime system_check_swapoff system_check_swapon system_check_sysctlbyname
kext_check_load kext_check_query kext_check_unload graft_check_graft graft_check_ungraft pty_notify_close
pty_notify_grant priv_check thread_userret policy_init
""".split()

NEVER = {"proc_notify_exit", "cred_label_associate_fork", "priv_grant", "vnode_check_lookup", "policy_initbsd", "policy_syscall"}


def main():
    text = open(sys.argv[1]).read()
    body = re.search(r"^struct mac_policy_ops \{(.*?)^\};", text, re.S | re.M).group(1)
    slots = re.findall(r"^\s*mpo_([a-z0-9_]+)_t\s+\*?mpo_[a-z0-9_]+;", body, re.M)
    assert slots[117] == "policy_syscall" and slots[122] == "proc_notify_exec_complete", "not the 27.3 layout"
    assert slots[9] == "cred_label_associate_fork" and slots[243] == "proc_notify_exit", "sandbox.c's slots"
    out = ["/* generated by gen_hooks.py from public xnu security/mac_policy.h: H(slot, name, argument letters) */"]
    for name in HOOKS:
        assert name not in NEVER, name
        slot = slots.index(name)
        m = re.search(r"typedef (\w+) mpo_%s_t\((.*?)\);" % name, text, re.S)
        assert m and m.group(1) in ("int", "void"), name
        params = [re.sub(r"/\*.*?\*/", "", p).strip() for p in m.group(2).split(",")][:6]
        desc = ""
        for p in params:
            if re.search(r"\bstruct vnode \*|\bvnode_t\b", p):
                desc += "v"
            elif re.search(r"\bstruct proc \*|\bproc_t\b", p):
                desc += "p"
            elif re.search(r"\bconst char \*\w+$", p):
                desc += "s"
            elif re.match(r"(unsigned |u_)?(int|long|uint32_t|int32_t|uint64_t|int64_t|size_t|u_int|mach_task_flavor_t|task_flavor_t|mode_t|u_long)\b\s*\w*$", p):
                desc += "i"
            else:
                desc += "."
        out.append(f'H({slot}, {name}, "{desc}")')
    print("\n".join(out))


main()
