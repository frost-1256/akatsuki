# SPDX-License-Identifier: MIT
"""Decode a raw EpiDiag/GpuWddmBlit REG_BINARY export (W-3c v1)."""
import argparse
import json
from pathlib import Path
import struct


def decode(data):
    if len(data) != 400 or struct.unpack_from("<II", data) != (1, 400):
        raise ValueError("expected a 400-byte GpuWddmBlit v1 record")
    jobs, good, failed, blits, flushes, peak, total = struct.unpack_from("<6IQ", data, 8)
    stage, fence, pos, target = struct.unpack_from("<4I", data, 384)

    def job(offset):
        op, flags, root, gen, dst, src, size, pattern, status, us, _ = struct.unpack_from(
            "<2I5Q4I", data, offset)
        if not op:
            return None
        return dict(op={1: "FILL", 2: "COPY"}.get(op, op), flags=flags,
                    root=hex(root), generation=gen, dst=hex(dst), src=hex(src),
                    size=size, pattern=hex(pattern), status=f"0x{status:08X}", gpu_us=us)

    rptr, wptr, shadow, remaining, _, done = struct.unpack_from("<6I", data, 224)
    return dict(after=dict(rptr=rptr, wptr=wptr, shadow=shadow, remaining=remaining, done=done),
                jobs=jobs, good=good, failed=failed, blits=blits, pre_flushes=flushes,
                max_us=peak, sum_us=total, last=job(40), first_bad=job(104),
                stage={0: "preflight", 1: "data", 2: "restoring", 3: "boot verified"}.get(stage, stage),
                fence_seen=fence, ring_pos=pos, ring_target=target)


def decode_worker(data):
    """WddmTrace v19 (epi_wddm.hxx), in DWORD units. Counts are cumulative."""
    if len(data) != 1456 or struct.unpack_from("<I", data)[0] != 19:
        raise ValueError("expected a 1456-byte WddmTrace v19 record")
    words = struct.unpack("<364I", data)
    result = {}
    for start, names in (
        (1, "mode start_status"),
        (83, "paging_buffers physical_fills physical_transfers offset_transfers discards maps unmaps other paging_errors"),
        (153, "pte_updates pte_entries pte_bad tlb_flushes"),
        (176, "run_fail_reason run_fail_kind run_fail_size run_fail_start run_fail_end"),
        (99, "submitted_fence done_fence"),
        (106, "resets"),
        (166, "engine_resets"),
        (157, "fills fill_kib transfers transfer_kib walk_fail map_fail"),
        (221, "w2_attempts w2_good w2_cache_cleans"),
        (258, "w2_disabled"),
        (181, "paging_va_records paging_va_hits paging_va_miss"),
        (259, "fence_jobs fence_good fence_fallback fence_disabled"),
        (314, "irq_fences duplicates unknown last_irq max_inflight drained"),
        (322, "jobs verified cpu redo disabled verify_fail verified_kib sum_us max_us cache_us"),
    ):
        for index, name in enumerate(names.split(), start):
            result[name] = words[index]
    return result


def decode_fault(data):
    """First failing paging record. Header fields are absent when the cursor is outside the range."""
    if len(data) != 48 or struct.unpack_from("<I", data)[0] != 1:
        raise ValueError("expected a 48-byte WddmFirstFault v1 record")
    sites = ("fill_alignment fill_va transfer_va buffer_bounds record_bounds pte_size "
             "op_size aperture_fill vidmem_fill physical_transfer unknown_op map_bounds "
             "unmap_bounds changed_header").split()
    fields = ("version site fence start end cursor built_kind built_bytes "
              "seen_kind seen_bytes pte_updates pte_entries").split()
    rec = dict(zip(fields, struct.unpack("<12I", data)))
    if rec["site"] < len(sites):
        rec["reason"] = sites[rec["site"]]
    return rec


def decode_samples(data):
    """v142 controlled 18-job handoff. Unissued slots are zero."""
    if len(data) != 18 * 32:
        raise ValueError("expected 18 GpuWddmSamples records")
    rows = []
    for index, row in enumerate(struct.iter_unpack("<8I", data), 1):
        op, size, status, us, packets, peak, gap, stage = row
        if not op:
            continue
        rows.append(dict(job=index, op={1: "FILL", 2: "COPY"}.get(op, op),
                         size=size, status=f"0x{status:08X}", gpu_us=us,
                         packets=packets, peak_us=peak, max_gap_us=gap, stage=stage))
    return rows


def decode_history(data):
    """Continuous owner trace. Counts include failed submissions."""
    if len(data) != 592:
        raise ValueError("expected 592 bytes of GpuWddmHistory")
    version, total, fills, copies = struct.unpack_from("<4I", data)
    if version != 1 or fills + copies != total:
        raise ValueError("unexpected GpuWddmHistory version or totals")
    slots = {row["job"]: row for row in decode_samples(data[16:])}
    recent = []
    for seq in range(max(1, total - 17), total + 1):
        slot = 1 + (seq - 1) % 18
        if slot not in slots:
            raise ValueError("missing history slot")
        recent.append(dict(slots[slot], job=seq))
    return dict(total=total, fills=fills, copies=copies, recent=recent)


def decode_session(data):
    """GMU_P1_TRACE counters, excluding CP and register snapshots."""
    if len(data) != 372:
        raise ValueError("expected 372 bytes of GpuSession")
    names = ("state cause reason checks stop_ms stop_timeout teardown keep_cx "
             "return_ms uptime_ms beat_max_us beat_total_us beats_submitted beats_done "
             "beats_after_return fail_beat fail_fence slot_bad slot_first_beat "
             "fence_backwards wraps last_fence")
    return dict(zip(names.split(), struct.unpack_from("<22I", data, 140)))


def decode_smmu_id(data):
    """v144 EpiDiag/GpuSmmuIdSnapshot v1 (32 bytes)."""
    if len(data) != 32 or struct.unpack_from("<II", data) != (1, 32):
        raise ValueError("expected a 32-byte GpuSmmuIdSnapshot v1 record")
    idr0, idr1, idr2, idr7, scr0, mask = struct.unpack_from("<6I", data, 8)
    names = ("IDR0", "IDR1", "IDR2", "IDR7", "sCR0")
    mismatches = [name for bit, name in enumerate(names) if mask & (1 << bit)]
    return dict(
        idr0=f"0x{idr0:08X}", idr1=f"0x{idr1:08X}", idr2=f"0x{idr2:08X}",
        idr7=f"0x{idr7:08X}", scr0=f"0x{scr0:08X}",
        mismatch_mask=f"0x{mask:02X}", mismatches=mismatches,
    )


def decode_scanout(data):
    """v146 EpiDiag/GpuWddmScanout v1 (64 bytes, GMU_W4A_TRACE)."""
    if len(data) != 64 or struct.unpack_from("<II", data) != (1, 64):
        raise ValueError("expected a 64-byte GpuWddmScanout v1 record")
    (state, iova, size, pa_lo, pa_hi, jobs, good, failed, blits,
     max_us, sum_us, last_status, last_offset) = struct.unpack_from("<10IQII", data, 8)
    return dict(
        state={0: "off", 1: "open", 2: "closed"}.get(state, state),
        vidmem_iova=hex(iova), vidmem_size=size,
        vidmem_pa=hex((pa_hi << 32) | pa_lo),
        jobs=jobs, good=good, failed=failed, blits=blits,
        max_us=max_us, sum_us=sum_us,
        last_status=f"0x{last_status:08X}", last_offset=hex(last_offset),
    )


def decode_scanout_worker(data):
    """v146 EpiDiag/WddmScanoutGpu v1 (32 bytes, EPI_W4A_WORKER_TRACE)."""
    if len(data) != 32 or struct.unpack_from("<II", data) != (1, 32):
        raise ValueError("expected a 32-byte WddmScanoutGpu v1 record")
    jobs, good, fallback, redo, verify_fail, disabled = struct.unpack_from("<6I", data, 8)
    return dict(
        jobs=jobs, good=good, cpu_fallback=fallback,
        redo=redo, verify_fail=verify_fail, disabled=disabled,
    )


def decode_mdp_flip(data):
    """v148 EpiDiag/WddmFlipMdp v1 (64 bytes, EPI_W4B_TRACE)."""
    if len(data) != 64 or struct.unpack_from("<II", data) != (1, 64):
        raise ValueError("expected a 64-byte WddmFlipMdp v1 record")
    (state, precond, boot_fb, pa_lo, pa_hi, flips, good, timeouts,
     restores, restore_ok, last_pa, max_us, sum_us) = struct.unpack_from("<12IQ", data, 8)
    states = {0: "off", 1: "open", 2: "closed", 3: "precond_fail"}
    return dict(
        state=states.get(state, str(state)),
        precond_mask=f"0x{precond:02X}",
        boot_fb_pa=f"0x{boot_fb:08X}",
        vidmem_pa=hex((pa_hi << 32) | pa_lo),
        flips=flips, good=good, timeouts=timeouts,
        restores=restores, restore_ok=restore_ok,
        last_pa=f"0x{last_pa:08X}", max_us=max_us, sum_us=sum_us,
        avg_us=(sum_us // good) if good else 0,
    )


def decode_apps_smmu(data):
    """v147 EpiDiag/AppsSmmuGr0 v1 (32 + 8*num_smr bytes)."""
    if len(data) < 32:
        raise ValueError("AppsSmmuGr0 too short")
    ver, total, scr0, idr0, idr1, idr2, sgfsr, num_smr = struct.unpack_from("<8I", data, 0)
    if ver != 1 or total != len(data) or total != 32 + num_smr * 8:
        raise ValueError("unexpected AppsSmmuGr0 v1 size")
    smrs = struct.unpack_from(f"<{num_smr}I", data, 32)
    s2crs = struct.unpack_from(f"<{num_smr}I", data, 32 + num_smr * 4)
    s2_types = {0: "translation", 1: "bypass", 2: "fault", 3: "reserved"}
    mdp_sids = (0x0900, 0x0902, 0x0D00, 0x0D02)
    valid = []
    mdp_matches = []
    for i, (smr, s2cr) in enumerate(zip(smrs, s2crs)):
        if (smr & 0x80000000) == 0:
            continue
        sid = smr & 0x7FFF
        mask = (smr >> 16) & 0x7FFF
        stype = s2_types[(s2cr >> 16) & 3]
        cb = s2cr & 0xFF
        entry = dict(idx=i, smr=f"0x{smr:08X}", sid=f"0x{sid:04X}", mask=f"0x{mask:04X}",
                     s2cr=f"0x{s2cr:08X}", type=stype, cb=cb)
        valid.append(entry)
        hit = [f"0x{s:04X}" for s in mdp_sids if ((s ^ sid) & ~mask) == 0]
        if hit:
            mdp_matches.append({**entry, "matched_mdp_sids": hit})
    return dict(
        scr0=f"0x{scr0:08X}", clientpd=scr0 & 1, usfcfg=(scr0 >> 10) & 1, ptm=(scr0 >> 12) & 1,
        idr0=f"0x{idr0:08X}", idr1=f"0x{idr1:08X}", idr2=f"0x{idr2:08X}", sgfsr=f"0x{sgfsr:08X}",
        num_smr=num_smr, num_cb=idr1 & 0xFF, valid_smr_count=len(valid),
        mdp_matches=mdp_matches,
    )


def decode_render(data):
    """EpiDiag/GpuWddmRender (GMU_W5_TRACE v1: 96 bytes, v2: 104 bytes)."""
    if len(data) < 8:
        raise ValueError("expected a 96-byte (v1) or 104-byte (v2) GpuWddmRender record")
    ver, size = struct.unpack_from("<II", data)
    if not ((ver == 1 and size == 96 and len(data) == 96) or (ver == 2 and size == 104 and len(data) == 104)):
        raise ValueError("expected a 96-byte (v1) or 104-byte (v2) GpuWddmRender record")
    (state, stage, jobs, good, failed, total_dw, max_us, _res0, sum_us,
     last_status, last_fence, va_lo, va_hi, last_dw,
     cp_prot, cp_hwf, cp_int, ib_rem, fsr, flt_lo, flt_hi) = struct.unpack_from("<8IQ12I", data, 8)
    states = {0: "off", 1: "open", 2: "closed"}
    res = dict(
        state=states.get(state, str(state)),
        stage=stage, jobs=jobs, good=good, failed=failed,
        total_dwords=total_dw, max_us=max_us, sum_us=sum_us,
        avg_us=(sum_us // good) if good else 0,
        last_status=f"0x{last_status:08X}", last_fence=last_fence,
        last_ib_va=hex((va_hi << 32) | va_lo), last_ib_dwords=last_dw,
        cp_protect=f"0x{cp_prot:08X}", cp_hw_fault=f"0x{cp_hwf:08X}",
        cp_int=f"0x{cp_int:08X}", ib_rem=ib_rem,
        fsr=f"0x{fsr:08X}", fault_addr=hex((flt_hi << 32) | flt_lo),
    )
    if ver >= 2:
        fsynr0, pid = struct.unpack_from("<2I", data, 96)
        res["fsynr0"] = f"0x{fsynr0:08X}"
        res["process_id"] = pid
    return res


def decode_render_worker(data):
    """EpiDiag/WddmRenderGpu (EPI_W5_WORKER_TRACE v1: 32 bytes, v2: 176 bytes, v3: 224 bytes)."""
    if len(data) < 8:
        raise ValueError("expected a WddmRenderGpu v1/v2/v3 record")
    ver, size = struct.unpack_from("<II", data)
    if not ((ver == 1 and size == 32 and len(data) == 32) or
            (ver == 2 and size == 176 and len(data) == 176) or
            (ver == 3 and size == 224 and len(data) == 224)):
        raise ValueError("expected a WddmRenderGpu v1/v2/v3 record")
    jobs, good, failed, skipped, map_fail, disabled = struct.unpack_from("<6I", data, 8)
    res = dict(jobs=jobs, good=good, failed=failed, skipped=skipped, map_fail=map_fail, disabled=disabled)
    if ver >= 2:
        not_open, last_drop, lat_max, lat_over50 = struct.unpack_from("<4I", data, 32)
        res.update(not_open=not_open, last_drop=f"0x{last_drop:08X}",
                   latency_max_us=lat_max, latency_over_50ms=lat_over50)
    if ver >= 3:
        (rec, rec_fail, rec_rl, flt_st, flt_pid, flt_ctx, flt_fence,
         flt_fsr, flt_syn, flt_prot, flt_lo, flt_hi) = struct.unpack_from("<12I", data, 176)
        res.update(
            recoveries=rec, recovery_fails=rec_fail, recovery_rate_limited=rec_rl,
            last_fault_status=f"0x{flt_st:08X}", last_fault_pid=flt_pid,
            last_fault_context_id=flt_ctx, last_fault_fence=flt_fence,
            last_fault_fsr=f"0x{flt_fsr:08X}", last_fault_fsynr0=f"0x{flt_syn:08X}",
            last_fault_cp_protect=f"0x{flt_prot:08X}",
            last_fault_addr=hex((flt_hi << 32) | flt_lo),
        )
    return res


def decode_detail(data, timing):
    if len(data) != 40:
        raise ValueError("expected 40 bytes of v140 detail")
    values = struct.unpack("<10I", data)
    if timing and values[0] != 1:
        raise ValueError("expected GpuWddmTiming v1")
    names = ("version job packets start_us last_us peak_us peak_packet polls pointers_and_fence_ready max_gap_us"
             if timing else
             "build_seq selected_runs other_runs newest_other_seq other_kind other_bytes jobs good redo cpu")
    return dict(zip(names.split(), values))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--fault", action="store_true", help="read WddmFirstFault v1")
    group.add_argument("--worker", action="store_true", help="read WddmTrace v19 instead")
    group.add_argument("--timing", action="store_true", help="read GpuWddmTiming")
    group.add_argument("--range", action="store_true", help="read WddmFirstRange")
    group.add_argument("--samples", action="store_true", help="read GpuWddmSamples")
    group.add_argument("--history", action="store_true", help="read GpuWddmHistory")
    group.add_argument("--session", action="store_true", help="read GpuSession")
    group.add_argument("--smmu-id", action="store_true", help="read GpuSmmuIdSnapshot")
    group.add_argument("--scanout", action="store_true", help="read GpuWddmScanout (W-4a owner)")
    group.add_argument("--scanout-worker", action="store_true", help="read WddmScanoutGpu (W-4a worker)")
    group.add_argument("--apps-smmu", action="store_true", help="read AppsSmmuGr0 (W-4b-0)")
    group.add_argument("--mdp-flip", action="store_true", help="read WddmFlipMdp (W-4b)")
    group.add_argument("--render", action="store_true", help="read GpuWddmRender (W-5a owner)")
    group.add_argument("--render-worker", action="store_true", help="read WddmRenderGpu (W-5a worker)")
    args = parser.parse_args()
    try:
        reader = decode_fault if args.fault else decode_worker if args.worker else decode
        if args.samples:
            reader = decode_samples
        if args.history:
            reader = decode_history
        if args.session:
            reader = decode_session
        if args.smmu_id:
            reader = decode_smmu_id
        if args.scanout:
            reader = decode_scanout
        if args.scanout_worker:
            reader = decode_scanout_worker
        if args.apps_smmu:
            reader = decode_apps_smmu
        if args.mdp_flip:
            reader = decode_mdp_flip
        if args.render:
            reader = decode_render
        if args.render_worker:
            reader = decode_render_worker
        data = args.record.read_bytes()
        result = decode_detail(data, args.timing) if args.timing or args.range else reader(data)
        print(json.dumps(result, indent=2))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
